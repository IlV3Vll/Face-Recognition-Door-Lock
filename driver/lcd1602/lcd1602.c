#include <linux/cdev.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/printk.h>
#include <linux/types.h>
#include <linux/uaccess.h>
#include <asm/errno.h>
#include <asm/io.h>

#define DEVICE_NAME    "lcd"
#define GPIO_BASE_ADDR 0xfe200000

/* 74HC595 핀 매핑 (BCM 기준, 모두 GPFSEL2)
 * DS    (Pin 14) : GPIO 25 (GPFSEL2, bit 15..17)
 * SH_CP (Pin 11) : GPIO 26 (GPFSEL2, bit 18..20)
 * ST_CP (Pin 12) : GPIO 27 (GPFSEL2, bit 21..23)
 *
 * 74HC595 출력 -> LCD1602 매핑
 * Q0 (bit 0) -> RS
 * Q1 (bit 1) -> E
 * Q4 (bit 4) -> D4
 * Q5 (bit 5) -> D5
 * Q6 (bit 6) -> D6
 * Q7 (bit 7) -> D7
 */
#define SR_DS   25
#define SR_SHCP 26
#define SR_STCP 27

#define LCD_BIT_RS (1U << 0)
#define LCD_BIT_E  (1U << 1)

static struct class *cls;
static int major;
static DEFINE_MUTEX(lcd_lock); /* LCD 전송 시퀀스 보호 */

static volatile uint32_t *gpfsel2; /* GPIO 20~29 (DS:25, SH_CP:26, ST_CP:27) */
static volatile uint32_t *gpset0;  /* 비트 하나 당 핀 하나 */
static volatile uint32_t *gpclr0;

/* prototypes */
static int lcd_open(struct inode *, struct file *);
static int lcd_release(struct inode *, struct file *);
static ssize_t lcd_write(struct file *, const char __user *, size_t, loff_t *);
static long lcd_ioctl(struct file *, unsigned int, unsigned long);

static struct file_operations lcd_fops = {
    .open           = lcd_open,
    .release        = lcd_release,
    .write          = lcd_write,
    .unlocked_ioctl = lcd_ioctl,
};

#define LCD_MAGIC 0xBD
#define LCD_CLEAR _IO(LCD_MAGIC, 0)

static inline void __write_1bit(uint8_t b, int gpio_pin)
{
    if (b & 0x1)
        *gpset0 = (1U << gpio_pin);
    else
        *gpclr0 = (1U << gpio_pin);
}

/* 74HC595로 1바이트(Q7 -> Q0, MSB First) 전송 후 래치 출력 */
static void shift_out(uint8_t byte)
{
    int i;

    __write_1bit(0, SR_STCP);

    for (i = 7; i >= 0; i--) {
        __write_1bit(0, SR_SHCP);
        __write_1bit((byte >> i) & 0x1, SR_DS);
        udelay(1);
        __write_1bit(1, SR_SHCP);
        udelay(1);
    }
    __write_1bit(0, SR_SHCP);

    /* ST_CP 상승 엣지에서 Q0~Q7 동시 반영 */
    __write_1bit(1, SR_STCP);
    udelay(1);
    __write_1bit(0, SR_STCP);
}

static void __write_low_4bits(uint8_t data, uint8_t rs)
{
    uint8_t out = ((data & 0x0F) << 4) | (rs ? LCD_BIT_RS : 0);

    /* RS 및 D4~D7 선행 세팅 (E = 0) */
    shift_out(out);
    udelay(1);

    /* Enable High */
    shift_out(out | LCD_BIT_E);
    udelay(2);

    /* Enable Low (하강 엣지에서 LCD 래치) */
    shift_out(out);
    udelay(100);
}

static void send_cmd(uint8_t cmd)
{
    __write_low_4bits(cmd >> 4, 0);
    __write_low_4bits(cmd, 0);
}

static void send_data(uint8_t data)
{
    __write_low_4bits(data >> 4, 1);
    __write_low_4bits(data, 1);
}

/* 4비트 동기 및 동작 모드 복구.
 * 노이즈로 E 펄스가 하나라도 빠지거나 더 들어가면 이후 모든 바이트가
 * 4비트씩 밀리므로, LCD가 어떤 상태에 있더라도 정상 모드로 되돌린다.
 * 화면 내용(DDRAM)은 지우지 않는다. */
static void __lcd_resync(void)
{
    /* 8비트 모드로 동기화 (상위 4비트만 3회 전송) */
    __write_low_4bits(0x3, 0);
    msleep(5);

    __write_low_4bits(0x3, 0);
    udelay(150);

    __write_low_4bits(0x3, 0);
    udelay(150);

    /* 4비트 모드로 전환 (상위 4비트 0x2 전송) */
    __write_low_4bits(0x2, 0);
    udelay(150);

    send_cmd(0x28); /* 4비트, 2줄, 5x8 폰트 */
    send_cmd(0x0F); /* 디스플레이 ON, 커서 ON, 깜빡임 ON */
    send_cmd(0x06); /* 쓰기 시 커서 우측 이동, 화면 쉬프트 없음 */

    send_cmd(0x02); /* 홈 이동 (잘못 밀린 화면 쉬프트도 원위치) */
    msleep(2);
}

static void __lcd_init(void)
{
    msleep(50);
    __lcd_resync();

    send_cmd(0x01); /* 화면 지우기 */
    msleep(2);
}

static int lcd_open(struct inode *inodep, struct file *filep)
{
    pr_info("Device driver %s is opened.\n", DEVICE_NAME);
    return 0;
}

static int lcd_release(struct inode *inodep, struct file *filep)
{
    pr_info("Device driver %s is closed.\n", DEVICE_NAME);
    return 0;
}

static ssize_t lcd_write(struct file *filep,
                         const char __user *buff,
                         size_t len,
                         loff_t *off)
{
    size_t len_to_copy;
    int i, res;
    uint8_t ksbuf[32];

    for (i = 0; i < (int)sizeof(ksbuf); i++) {
        ksbuf[i] = ' ';
    }

    len_to_copy = min(sizeof(ksbuf), len);
    res = copy_from_user(ksbuf, buff, len_to_copy);
    if (res > 0) {
        return -EFAULT;
    }

    mutex_lock(&lcd_lock);

    /* 이전 전송이 깨졌더라도 이번 화면은 정상 출력되도록 매번 복구 */
    __lcd_resync();

    /* Cursor to pos 0x00 (1행) */
    send_cmd(0x80);
    msleep(1);

    for (i = 0; i < 16; i++) {
        send_data(ksbuf[i]);
    }

    /* Cursor to pos 0x40 (2행) */
    send_cmd(0xC0);
    msleep(1);

    for (i = 16; i < 32; i++) {
        send_data(ksbuf[i]);
    }

    mutex_unlock(&lcd_lock);

    return (ssize_t)len;
}

static long lcd_ioctl(struct file *filep, unsigned int cmd, unsigned long data)
{
    switch (cmd) {
    case LCD_CLEAR:
        mutex_lock(&lcd_lock);
        __lcd_resync();
        send_cmd(0x01);
        msleep(2);
        mutex_unlock(&lcd_lock);
        break;
    default:
        return -ENOTTY;
    }

    return 0;
}

static int __init lcd_init(void)
{
    major = register_chrdev(0, DEVICE_NAME, &lcd_fops);
    if (major < 0) {
        pr_info("Registering lcd device failed with %d\n", major);
        return major;
    }
    pr_info("This device was assigned major number %d.\n", major);

    cls = class_create(DEVICE_NAME);
    if (IS_ERR(cls)) {
        unregister_chrdev(major, DEVICE_NAME);
        return PTR_ERR(cls);
    }

    device_create(cls, NULL, MKDEV(major, 0), NULL, DEVICE_NAME);
    pr_info("Device created on /dev/%s\n", DEVICE_NAME);

    /* GPIO 레지스터 주소 매핑 */
    gpfsel2 = (uint32_t *)ioremap(GPIO_BASE_ADDR + 0x08, 4);
    gpset0  = (uint32_t *)ioremap(GPIO_BASE_ADDR + 0x1c, 4);
    gpclr0  = (uint32_t *)ioremap(GPIO_BASE_ADDR + 0x28, 4);

    if (!gpfsel2 || !gpset0 || !gpclr0) {
        if (gpfsel2) iounmap(gpfsel2);
        if (gpset0)  iounmap(gpset0);
        if (gpclr0)  iounmap(gpclr0);
        device_destroy(cls, MKDEV(major, 0));
        class_destroy(cls);
        unregister_chrdev(major, DEVICE_NAME);
        return -ENOMEM;
    }

    /* 출력 모드(001) 설정 */
    *gpfsel2 = (*gpfsel2 & ~(0x7U << 15)) | (0x1U << 15); /* GPIO 25 (DS)    : 5*3 = 15 */
    *gpfsel2 = (*gpfsel2 & ~(0x7U << 18)) | (0x1U << 18); /* GPIO 26 (SH_CP) : 6*3 = 18 */
    *gpfsel2 = (*gpfsel2 & ~(0x7U << 21)) | (0x1U << 21); /* GPIO 27 (ST_CP) : 7*3 = 21 */

    /* 시프트 레지스터 제어 핀 및 출력 초기화 */
    *gpclr0 = (1U << SR_DS) | (1U << SR_SHCP) | (1U << SR_STCP);
    shift_out(0x00);

    __lcd_init();

    return 0;
}

static void __exit lcd_exit(void)
{
    shift_out(0x00);

    device_destroy(cls, MKDEV(major, 0));
    class_destroy(cls);
    unregister_chrdev(major, DEVICE_NAME);

    iounmap(gpfsel2);
    iounmap(gpset0);
    iounmap(gpclr0);
}

module_init(lcd_init);
module_exit(lcd_exit);

MODULE_LICENSE("GPL");
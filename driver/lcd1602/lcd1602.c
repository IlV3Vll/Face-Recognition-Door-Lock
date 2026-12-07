#include <linux/cdev.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/printk.h>
#include <linux/types.h>
#include <linux/uaccess.h>
#include <asm/errno.h>
#include <asm/io.h>

#define DEVICE_NAME    "lcd"
#define GPIO_BASE_ADDR 0xfe200000

/* 새 핀 매핑 (BCM 기준)
 * RS : GPIO 22 (GPFSEL2, bit 6..8)
 * E  : GPIO 23 (GPFSEL2, bit 9..11)
 * D4 : GPIO 24 (GPFSEL2, bit 12..14)
 * D5 : GPIO 25 (GPFSEL2, bit 15..17)
 * D6 : GPIO 27 (GPFSEL2, bit 21..23)
 * D7 : GPIO 4  (GPFSEL0, bit 12..14)
 */
#define LCD_RS 22
#define LCD_E  23
#define LCD_D4 24
#define LCD_D5 25
#define LCD_D6 27
#define LCD_D7 4

static struct class *cls;
static int major;

static volatile uint32_t *gpfsel0; /* GPIO 0~9  (D7: GPIO 4) */
static volatile uint32_t *gpfsel2; /* GPIO 20~29 (RS:22, E:23, D4:24, D5:25, D6:27) */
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

static void __write_low_4bits(uint8_t data)
{
    /* E(23): Enable pin High */
    __write_1bit(1, LCD_E);
    udelay(1);

    /* D4(24) ~ D7(4) */
    __write_1bit(0x1 & data, LCD_D4);
    __write_1bit(0x1 & (data >> 1), LCD_D5);
    __write_1bit(0x1 & (data >> 2), LCD_D6);
    __write_1bit(0x1 & (data >> 3), LCD_D7);

    udelay(1);

    /* E(23): Enable Clear */
    __write_1bit(0, LCD_E);
    udelay(1);

    udelay(100);
}

static void send_cmd(uint8_t cmd)
{
    /* RS(22): Register select 0 (instruction) */
    __write_1bit(0, LCD_RS);

    __write_low_4bits(cmd >> 4);
    __write_low_4bits(cmd);
}

static void send_data(uint8_t data)
{
    /* RS(22): Register select 1 (data) */
    __write_1bit(1, LCD_RS);

    __write_low_4bits(data >> 4);
    __write_low_4bits(data);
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

    return (ssize_t)len;
}

static long lcd_ioctl(struct file *filep, unsigned int cmd, unsigned long data)
{
    switch (cmd) {
    case LCD_CLEAR:
        send_cmd(0x01);
        msleep(2);
        break;
    default:
        return -ENOTTY;
    }

    return 0;
}

static void __lcd_init(void)
{
    msleep(15);

    /* 1-1. 8비트 통신 모드로 강제 전환 */
    send_cmd(0x30);
    msleep(5);

    /* 1-2. 4비트 통신 모드로 전환 */
    send_cmd(0x02);
    msleep(1);

    /* 1-3. 4비트, 2줄, 5x8 픽셀 설정 */
    send_cmd(0x28);
    msleep(1);

    /* 2. 디스플레이 ON, 커서 ON, 깜빡임 ON */
    send_cmd(0x0F);

    /* 3. 커서 쉬프트 설정 (오른쪽 이동) */
    send_cmd(0x14);

    /* 4. Entry mode (쓰기 시 커서 우측 이동) */
    send_cmd(0x06);

    /* clear display */
    send_cmd(0x01);
    msleep(2);

    /* return home */
    send_cmd(0x02);
    msleep(2);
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
    gpfsel0 = (uint32_t *)ioremap(GPIO_BASE_ADDR + 0x00, 4);
    gpfsel2 = (uint32_t *)ioremap(GPIO_BASE_ADDR + 0x08, 4);
    gpset0  = (uint32_t *)ioremap(GPIO_BASE_ADDR + 0x1c, 4);
    gpclr0  = (uint32_t *)ioremap(GPIO_BASE_ADDR + 0x28, 4);

    if (!gpfsel0 || !gpfsel2 || !gpset0 || !gpclr0) {
        if (gpfsel0) iounmap(gpfsel0);
        if (gpfsel2) iounmap(gpfsel2);
        if (gpset0)  iounmap(gpset0);
        if (gpclr0)  iounmap(gpclr0);
        device_destroy(cls, MKDEV(major, 0));
        class_destroy(cls);
        unregister_chrdev(major, DEVICE_NAME);
        return -ENOMEM;
    }

    /* 출력 모드(001) 설정 */
    *gpfsel0 = (*gpfsel0 & ~(0x7U << 12)) | (0x1U << 12); /* GPIO 4  (D7): 4*3 = 12 */

    *gpfsel2 = (*gpfsel2 & ~(0x7U << 6))  | (0x1U << 6);  /* GPIO 22 (RS): 2*3 = 6  */
    *gpfsel2 = (*gpfsel2 & ~(0x7U << 9))  | (0x1U << 9);  /* GPIO 23 (E) : 3*3 = 9  */
    *gpfsel2 = (*gpfsel2 & ~(0x7U << 12)) | (0x1U << 12); /* GPIO 24 (D4): 4*3 = 12 */
    *gpfsel2 = (*gpfsel2 & ~(0x7U << 15)) | (0x1U << 15); /* GPIO 25 (D5): 5*3 = 15 */
    *gpfsel2 = (*gpfsel2 & ~(0x7U << 21)) | (0x1U << 21); /* GPIO 27 (D6): 7*3 = 21 */

    /* 모든 LCD 핀 Low 초기화 */
    *gpclr0 = (1U << LCD_RS) | (1U << LCD_E)  |
              (1U << LCD_D4) | (1U << LCD_D5) |
              (1U << LCD_D6) | (1U << LCD_D7);

    __lcd_init();

    return 0;
}

static void __exit lcd_exit(void)
{
    device_destroy(cls, MKDEV(major, 0));
    class_destroy(cls);
    unregister_chrdev(major, DEVICE_NAME);

    iounmap(gpfsel0);
    iounmap(gpfsel2);
    iounmap(gpset0);
    iounmap(gpclr0);
}

module_init(lcd_init);
module_exit(lcd_exit);

MODULE_LICENSE("GPL");
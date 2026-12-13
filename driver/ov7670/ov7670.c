// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/version.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/io.h>
#include <linux/irqflags.h>
#include <linux/uaccess.h>
#include <linux/jiffies.h>
#include <linux/mm.h>
#include <linux/mutex.h>
#include <linux/delay.h>

#define DEVICE_NAME         "ov7670"

/* ================= BCM2711 (Raspberry Pi 4) 레지스터 ================= */

/* GPIO 레지스터 */
#define BCM2711_GPIO_BASE   0xFE200000
#define GPIO_MEM_SIZE       0xB4
#define GPFSEL0_OFFSET      0x00        /* 기능 선택 (000: Input, 001: Output, 100: ALT0) */
#define GPSET0_OFFSET       0x1C        /* Output High */
#define GPCLR0_OFFSET       0x28        /* Output Low */
#define GPLEV0_OFFSET       0x34        /* Input 레벨 읽기 */

/* Clock Manager 레지스터 (GPCLK0 -> XCLK) */
#define BCM2711_CM_BASE     0xFE101000
#define CM_MEM_SIZE         0x100
#define CM_GP0CTL_OFFSET    0x70
#define CM_GP0DIV_OFFSET    0x74

#define CM_PASSWD           (0x5AU << 24)
#define CM_CTL_SRC_OSC      (1U << 0)   /* 54MHz 크리스탈 오실레이터 */
#define CM_CTL_ENAB         (1U << 4)   /* 클럭 출력 활성화 */
#define CM_CTL_BUSY         (1U << 7)   /* 클럭 동작 상태 플래그 */

/* ================= 핀 배선 설정 (BCM GPIO 번호) ================= */

#define PIN_SIOD            2           /* SCCB Data  (SDA) */
#define PIN_SIOC            3           /* SCCB Clock (SCL) */
#define PIN_XCLK            4           /* GPCLK0 (ALT0) -> 13.5MHz */
#define PIN_D0_SHIFT        5           /* D0~D7: BCM GPIO 5 ~ 12 연속 연결 */
#define PIN_VSYNC           15
#define PIN_HREF            14
#define PIN_PCLK            13

#define XCLK_DIVI           4           /* 54MHz / 4 = 13.5MHz */

#define MASK_VSYNC          (1U << PIN_VSYNC)
#define MASK_HREF           (1U << PIN_HREF)
#define MASK_PCLK           (1U << PIN_PCLK)

/* ================= OV7670 및 프레임 설정 ================= */

#define OV7670_ADDR_WRITE   0x42        /* 7-bit 0x21 << 1 */

/* QVGA RGB565: 320 x 240 x 2 bytes = 153,600 bytes */
#define IMG_WIDTH           320
#define IMG_HEIGHT          240
#define BYTES_PER_PIXEL     2
#define LINE_BYTES          (IMG_WIDTH * BYTES_PER_PIXEL)
#define FRAME_SIZE          (LINE_BYTES * IMG_HEIGHT)

static void __iomem *gpio_base;
static void __iomem *cm_base;
static u8 *frame_buf;
static DEFINE_MUTEX(ov7670_lock);
static bool colorbar;
module_param(colorbar, bool, 0444);

static dev_t ov7670_dev_num;
static struct cdev ov7670_cdev;
static struct class *ov7670_class;
static struct device *ov7670_device;

static const u8 color_regs[][2] = {
    /* 화이트밸런스 */
    {0x43,0x0a},{0x44,0xf0},{0x45,0x34},{0x46,0x58},{0x47,0x28},{0x48,0x3a},
    {0x59,0x88},{0x5a,0x88},{0x5b,0x44},{0x5c,0x67},{0x5d,0x49},{0x5e,0x0e},
    {0x6a,0x40},{0x01,0x40},{0x02,0x60},
    /* 블랙 레벨 (데이터시트상 reserved) */
    {0xb0,0x84},{0xb1,0x0c},{0xb2,0x0e},{0xb3,0x82},{0xb8,0x0a},
    /* 감마 */
    {0x7a,0x20},{0x7b,0x10},{0x7c,0x1e},{0x7d,0x35},{0x7e,0x5a},{0x7f,0x69},
    {0x80,0x76},{0x81,0x80},{0x82,0x88},{0x83,0x8f},{0x84,0x96},{0x85,0xa3},
    {0x86,0xaf},{0x87,0xc4},{0x88,0xd7},{0x89,0xe8},
};

/* ================= GPIO 제어 헬퍼 ================= */

static void gpio_set_input(int pin)
{
    void __iomem *fsel = gpio_base + GPFSEL0_OFFSET + ((pin / 10) * 4);
    int shift = (pin % 10) * 3;
    u32 val = readl(fsel);

    val &= ~(0x7U << shift);
    writel(val, fsel);
}

static void gpio_set_output(int pin)
{
    void __iomem *fsel = gpio_base + GPFSEL0_OFFSET + ((pin / 10) * 4);
    int shift = (pin % 10) * 3;
    u32 val = readl(fsel);

    val &= ~(0x7U << shift);
    val |= (0x1U << shift);
    writel(val, fsel);
}

static void gpio_set_alt0(int pin)
{
    void __iomem *fsel = gpio_base + GPFSEL0_OFFSET + ((pin / 10) * 4);
    int shift = (pin % 10) * 3;
    u32 val = readl(fsel);

    val &= ~(0x7U << shift);
    val |= (0x4U << shift); /* 100 = ALT0 */
    writel(val, fsel);
}

static inline void gpio_write(int pin, int level)
{
    if (level)
        writel(1U << pin, gpio_base + GPSET0_OFFSET);
    else
        writel(1U << pin, gpio_base + GPCLR0_OFFSET);
}

/* ================= XCLK (GPCLK0) 제어 ================= */

static void ov7670_xclk_stop(void)
{
    void __iomem *ctl = cm_base + CM_GP0CTL_OFFSET;
    int timeout = 1000;

    /* ENAB 해제 (패스워드 필수) */
    writel(CM_PASSWD | CM_CTL_SRC_OSC, ctl);

    /* 클럭 정지(BUSY == 0) 대기 */
    while ((readl(ctl) & CM_CTL_BUSY) && timeout--)
        udelay(1);

    gpio_set_input(PIN_XCLK);
}

static void ov7670_xclk_start(void)
{
    void __iomem *ctl = cm_base + CM_GP0CTL_OFFSET;
    void __iomem *div = cm_base + CM_GP0DIV_OFFSET;

    /* 글리치 방지를 위해 먼저 안전 정지 */
    ov7670_xclk_stop();

    /* GPIO 4 -> GPCLK0(ALT0) */
    gpio_set_alt0(PIN_XCLK);

    /* 분주비 설정 (54MHz / 4 = 13.5MHz) */
    writel(CM_PASSWD | (XCLK_DIVI << 12), div);

    /* 오실레이터 소스 선택 + ENAB 활성화 */
    writel(CM_PASSWD | CM_CTL_SRC_OSC | CM_CTL_ENAB, ctl);

    msleep(10);
}

/* ================= SCCB (2-Wire) Bit-Banging ================= */

static inline void sccb_delay(void)
{
    udelay(5); /* ~100kHz */
}

static void sccb_start(void)
{
    gpio_set_output(PIN_SIOD);
    gpio_write(PIN_SIOD, 1);
    gpio_write(PIN_SIOC, 1);
    sccb_delay();

    gpio_write(PIN_SIOD, 0);
    sccb_delay();
    gpio_write(PIN_SIOC, 0);
    sccb_delay();
}

static void sccb_stop(void)
{
    gpio_set_output(PIN_SIOD);
    gpio_write(PIN_SIOD, 0);
    sccb_delay();

    gpio_write(PIN_SIOC, 1);
    sccb_delay();
    gpio_write(PIN_SIOD, 1);
    sccb_delay();
}

static void sccb_write_byte(u8 data)
{
    int i;

    gpio_set_output(PIN_SIOD);
    for (i = 7; i >= 0; i--) {
        gpio_write(PIN_SIOD, (data >> i) & 1);
        sccb_delay();
        gpio_write(PIN_SIOC, 1);
        sccb_delay();
        gpio_write(PIN_SIOC, 0);
        sccb_delay();
    }

    /* 9번째 비트: Don't-Care Bit (Tri-state 전환) */
    gpio_set_input(PIN_SIOD);
    sccb_delay();
    gpio_write(PIN_SIOC, 1);
    sccb_delay();
    gpio_write(PIN_SIOC, 0);
    sccb_delay();
}

static void sccb_write_reg(u8 reg, u8 val)
{
    sccb_start();
    sccb_write_byte(OV7670_ADDR_WRITE);
    sccb_write_byte(reg);
    sccb_write_byte(val);
    sccb_stop();
    udelay(10);
}

static void ov7670_sensor_init(void)
{
    gpio_set_output(PIN_SIOC);
    gpio_set_output(PIN_SIOD);
    gpio_write(PIN_SIOC, 1);
    gpio_write(PIN_SIOD, 1);
    msleep(10);

    /* 1. 소프트웨어 리셋 */
    sccb_write_reg(0x12, 0x80); /* COM7: Reset all registers */
    msleep(20);

    /* 2. 클럭 분주 (13.5MHz / 32 ≈ 0.42MHz PCLK) */
    sccb_write_reg(0x6B, 0x0A); /* DBLV: PLL bypass */
    sccb_write_reg(0x11, 0x07); /* CLKRC: /32 */

    /* 3. 출력 포맷: RGB565 */
    sccb_write_reg(0x12, 0x04); /* COM7: RGB */
    sccb_write_reg(0x40, 0xD0); /* COM15: Full range (00-FF), RGB565 */
    sccb_write_reg(0x3A, 0x04); /* TSLB */
    sccb_write_reg(0x3D, 0xC0); /* COM13: Gamma enable, UV auto adjust */

    /* 4. 해상도 스케일링: QVGA (320x240) */
    sccb_write_reg(0x0C, 0x04); /* COM3: Enable scaling (DCW) */
    sccb_write_reg(0x3E, 0x19); /* COM14: DCW & scaling PCLK enable, div by 2 */
    sccb_write_reg(0x70, 0x3A); /* SCALING_XSC */
    sccb_write_reg(0x71, colorbar ? 0xB5 : 0x35); /* SCALING_YSC */
    sccb_write_reg(0x72, 0x11); /* SCALING_DCWCTR: 2x downsample */
    sccb_write_reg(0x73, 0xF1); /* SCALING_PCLK_DIV: div by 2 */
    sccb_write_reg(0xA2, 0x02); /* SCALING_PCLK_DELAY */

    /* 5. QVGA 수평/수직 윈도우 설정 (왼쪽 검은 띠 제거) */
    sccb_write_reg(0x17, 0x16); /* HSTART: 수평 시작 위치 */
    sccb_write_reg(0x18, 0x04); /* HSTOP:  수평 종료 위치 */
    sccb_write_reg(0x32, 0x24); /* HREF:   HSTART/HSTOP 하위 비트 */
    sccb_write_reg(0x19, 0x02); /* VSTART: 수직 시작 위치 */
    sccb_write_reg(0x1A, 0x7A); /* VSTOP:  수직 종료 위치 */
    sccb_write_reg(0x03, 0x0A); /* VREF:   VSTART/VSTOP 하위 비트 */

    /* 6. RGB565 컬러 매트릭스 (보라빛·저채도 보정) */
    sccb_write_reg(0x4F, 0xB3); /* MTX1 */
    sccb_write_reg(0x50, 0xB3); /* MTX2 */
    sccb_write_reg(0x51, 0x00); /* MTX3 */
    sccb_write_reg(0x52, 0x3D); /* MTX4 */
    sccb_write_reg(0x53, 0xA7); /* MTX5 */
    sccb_write_reg(0x54, 0xE4); /* MTX6 */
    sccb_write_reg(0x58, 0x9E); /* MTXS: Matrix sign & auto contrast */

    for (int i = 0; i < ARRAY_SIZE(color_regs); i++)
        sccb_write_reg(color_regs[i][0], color_regs[i][1]);

    /* 7. 자동 화이트밸런스(AWB) & 자동 노출/게인(AEC/AGC) */
    sccb_write_reg(0x13, 0xC7); 
    sccb_write_reg(0x41, 0x38); /* COM16: AWB gain, Edge enhancement, De-noise */
    sccb_write_reg(0x6C, 0x0A); /* AWBCTR3 */
    sccb_write_reg(0x6D, 0x55); /* AWBCTR2 */
    sccb_write_reg(0x6E, 0x11); /* AWBCTR1 */
    sccb_write_reg(0x6F, 0x9F); /* AWBCTR0 */

    msleep(100);
}

/* ================= 프레임 캡처 및 파일 오퍼레이션 ================= */

static int ov7670_get_img_frame(u8 *buf)
{
    void __iomem *gplev0 = gpio_base + GPLEV0_OFFSET;
    unsigned long flags;
    unsigned long timeout;
    int row, col, first_row_cols = 0;
    u32 val;

    /* 1. 프레임 시작 대기 (VSYNC High -> Low 엣지) */
    timeout = jiffies + msecs_to_jiffies(3000);
    while (!(readl(gplev0) & MASK_VSYNC)) {
        if (time_after(jiffies, timeout))
            return -ETIMEDOUT;
        cpu_relax();
    }
    while (readl(gplev0) & MASK_VSYNC) {
        if (time_after(jiffies, timeout))
            return -ETIMEDOUT;
        cpu_relax();
    }

    /* [추가] 프레임 읽는 동안 다른 프로세스로 스케줄링(선점) 방지 */
    preempt_disable();

    /* 2. 라인(Row) 단위 캡처 */
    for (row = 0; row < IMG_HEIGHT; row++) {
        u8 *line_ptr = buf + (row * LINE_BYTES);

        /* HREF High 대기 (타임아웃 500ms로 여유 있게) */
        timeout = jiffies + msecs_to_jiffies(500);
        while (!((val = readl(gplev0)) & MASK_HREF)) {
            if ((val & MASK_VSYNC) || time_after(jiffies, timeout)) {
                preempt_enable();
                pr_err("ov7670: broken frame at row %d\n", row);
                return -EIO;
            }
            cpu_relax();
        }

        local_irq_save(flags);

        for (col = 0; col < LINE_BYTES; col++) {
            while (!((val = readl(gplev0)) & MASK_PCLK)) {
                if (!(val & MASK_HREF))
                    goto line_done;
            }

            line_ptr[col] = (u8)((val >> PIN_D0_SHIFT) & 0xFF);

            while ((val = readl(gplev0)) & MASK_PCLK) {
                if (!(val & MASK_HREF))
                    break;
            }
        }

line_done:
        local_irq_restore(flags);

        if (row == 0)
            first_row_cols = col;

        while (readl(gplev0) & MASK_HREF)
            cpu_relax();
    }

    /* [추가] 프레임 캡처 완료 후 선점 복구 */
    preempt_enable();
    return 0;
}

static ssize_t ov7670_read(struct file *filp, char __user *user_buf,
                           size_t count, loff_t *ppos)
{
    int ret;

    if (count < FRAME_SIZE)
        return -EINVAL;

    if (mutex_lock_interruptible(&ov7670_lock))
        return -ERESTARTSYS;

    ret = -EIO;
    for (int i = 0; i < 3 && ret == -EIO; i++)
        ret = ov7670_get_img_frame(frame_buf);
    if (ret < 0) {
        mutex_unlock(&ov7670_lock);
        return ret;
    }

    if (copy_to_user(user_buf, frame_buf, FRAME_SIZE)) {
        mutex_unlock(&ov7670_lock);
        return -EFAULT;
    }

    mutex_unlock(&ov7670_lock);
    return FRAME_SIZE;
}

static const struct file_operations ov7670_fops = {
    .owner = THIS_MODULE,
    .read  = ov7670_read,
};

/* ================= 모듈 초기화 및 해제 ================= */

static int __init ov7670_init(void)
{
    int ret, i;

    /* 1. GPIO & Clock Manager 레지스터 매핑 */
    gpio_base = ioremap(BCM2711_GPIO_BASE, GPIO_MEM_SIZE);
    if (!gpio_base) {
        pr_err("%s: gpio ioremap failed\n", DEVICE_NAME);
        return -ENOMEM;
    }

    cm_base = ioremap(BCM2711_CM_BASE, CM_MEM_SIZE);
    if (!cm_base) {
        pr_err("%s: cm ioremap failed\n", DEVICE_NAME);
        ret = -ENOMEM;
        goto err_iounmap_gpio;
    }

    /* 2. 프레임 버퍼 할당 (153,600 bytes) */
    frame_buf = kvmalloc(FRAME_SIZE, GFP_KERNEL);
    if (!frame_buf) {
        ret = -ENOMEM;
        goto err_iounmap_cm;
    }

    /* 3. 입력 핀 초기화 -> XCLK 공급 -> SCCB 초기화 */
    gpio_set_input(PIN_VSYNC);
    gpio_set_input(PIN_HREF);
    gpio_set_input(PIN_PCLK);
    for (i = 0; i < 8; i++)
        gpio_set_input(PIN_D0_SHIFT + i);

    ov7670_xclk_start();
    ov7670_sensor_init();

    /* 4. Major 번호 동적 할당 및 cdev 등록 */
    ret = alloc_chrdev_region(&ov7670_dev_num, 0, 1, DEVICE_NAME);
    if (ret < 0) {
        pr_err("%s: alloc_chrdev_region failed (%d)\n", DEVICE_NAME, ret);
        goto err_stop_xclk;
    }

    cdev_init(&ov7670_cdev, &ov7670_fops);
    ov7670_cdev.owner = THIS_MODULE;
    ret = cdev_add(&ov7670_cdev, ov7670_dev_num, 1);
    if (ret < 0) {
        pr_err("%s: cdev_add failed (%d)\n", DEVICE_NAME, ret);
        goto err_unreg_chrdev;
    }

    /* 5. 디바이스 클래스 및 /dev/ov7670 생성 */
    ov7670_class = class_create(DEVICE_NAME);

    if (IS_ERR(ov7670_class)) {
        ret = PTR_ERR(ov7670_class);
        goto err_cdev_del;
    }

    ov7670_device = device_create(ov7670_class, NULL, ov7670_dev_num, NULL, DEVICE_NAME);
    if (IS_ERR(ov7670_device)) {
        ret = PTR_ERR(ov7670_device);
        goto err_class_destroy;
    }

    pr_info("%s: loaded (Major=%d, Minor=%d, frame=%d bytes)\n",
            DEVICE_NAME, MAJOR(ov7670_dev_num), MINOR(ov7670_dev_num), FRAME_SIZE);
    return 0;

err_class_destroy:
    class_destroy(ov7670_class);
err_cdev_del:
    cdev_del(&ov7670_cdev);
err_unreg_chrdev:
    unregister_chrdev_region(ov7670_dev_num, 1);
err_stop_xclk:
    ov7670_xclk_stop();
    kvfree(frame_buf);
err_iounmap_cm:
    iounmap(cm_base);
err_iounmap_gpio:
    iounmap(gpio_base);
    return ret;
}

static void __exit ov7670_exit(void)
{
    device_destroy(ov7670_class, ov7670_dev_num);
    class_destroy(ov7670_class);
    cdev_del(&ov7670_cdev);
    unregister_chrdev_region(ov7670_dev_num, 1);
    ov7670_xclk_stop();
    kvfree(frame_buf);
    iounmap(cm_base);
    iounmap(gpio_base);
    pr_info("%s: unloaded\n", DEVICE_NAME);
}

module_init(ov7670_init);
module_exit(ov7670_exit);

MODULE_LICENSE("GPL");
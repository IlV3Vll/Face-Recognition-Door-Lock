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

#define DRIVER_NAME         "ov7670"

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

static const u8 color_regs[][2] = ***REMOVED***
    /* 화이트밸런스 */
    ***REMOVED***0x43,0x0a***REMOVED***,***REMOVED***0x44,0xf0***REMOVED***,***REMOVED***0x45,0x34***REMOVED***,***REMOVED***0x46,0x58***REMOVED***,***REMOVED***0x47,0x28***REMOVED***,***REMOVED***0x48,0x3a***REMOVED***,
    ***REMOVED***0x59,0x88***REMOVED***,***REMOVED***0x5a,0x88***REMOVED***,***REMOVED***0x5b,0x44***REMOVED***,***REMOVED***0x5c,0x67***REMOVED***,***REMOVED***0x5d,0x49***REMOVED***,***REMOVED***0x5e,0x0e***REMOVED***,
    ***REMOVED***0x6a,0x40***REMOVED***,***REMOVED***0x01,0x40***REMOVED***,***REMOVED***0x02,0x60***REMOVED***,
    /* 블랙 레벨 (데이터시트상 reserved) */
    ***REMOVED***0xb0,0x84***REMOVED***,***REMOVED***0xb1,0x0c***REMOVED***,***REMOVED***0xb2,0x0e***REMOVED***,***REMOVED***0xb3,0x82***REMOVED***,***REMOVED***0xb8,0x0a***REMOVED***,
    /* 감마 */
    ***REMOVED***0x7a,0x20***REMOVED***,***REMOVED***0x7b,0x10***REMOVED***,***REMOVED***0x7c,0x1e***REMOVED***,***REMOVED***0x7d,0x35***REMOVED***,***REMOVED***0x7e,0x5a***REMOVED***,***REMOVED***0x7f,0x69***REMOVED***,
    ***REMOVED***0x80,0x76***REMOVED***,***REMOVED***0x81,0x80***REMOVED***,***REMOVED***0x82,0x88***REMOVED***,***REMOVED***0x83,0x8f***REMOVED***,***REMOVED***0x84,0x96***REMOVED***,***REMOVED***0x85,0xa3***REMOVED***,
    ***REMOVED***0x86,0xaf***REMOVED***,***REMOVED***0x87,0xc4***REMOVED***,***REMOVED***0x88,0xd7***REMOVED***,***REMOVED***0x89,0xe8***REMOVED***,
***REMOVED***;

/* ================= GPIO 제어 헬퍼 ================= */

static void gpio_set_input(int pin)
***REMOVED***
    void __iomem *fsel = gpio_base + GPFSEL0_OFFSET + ((pin / 10) * 4);
    int shift = (pin % 10) * 3;
    u32 val = readl(fsel);

    val &= ~(0x7U << shift);
    writel(val, fsel);
***REMOVED***

static void gpio_set_output(int pin)
***REMOVED***
    void __iomem *fsel = gpio_base + GPFSEL0_OFFSET + ((pin / 10) * 4);
    int shift = (pin % 10) * 3;
    u32 val = readl(fsel);

    val &= ~(0x7U << shift);
    val |= (0x1U << shift);
    writel(val, fsel);
***REMOVED***

static void gpio_set_alt0(int pin)
***REMOVED***
    void __iomem *fsel = gpio_base + GPFSEL0_OFFSET + ((pin / 10) * 4);
    int shift = (pin % 10) * 3;
    u32 val = readl(fsel);

    val &= ~(0x7U << shift);
    val |= (0x4U << shift); /* 100 = ALT0 */
    writel(val, fsel);
***REMOVED***

static inline void gpio_write(int pin, int level)
***REMOVED***
    if (level)
        writel(1U << pin, gpio_base + GPSET0_OFFSET);
    else
        writel(1U << pin, gpio_base + GPCLR0_OFFSET);
***REMOVED***

/* ================= XCLK (GPCLK0) 제어 ================= */

static void ov7670_xclk_stop(void)
***REMOVED***
    void __iomem *ctl = cm_base + CM_GP0CTL_OFFSET;
    int timeout = 1000;

    /* ENAB 해제 (패스워드 필수) */
    writel(CM_PASSWD | CM_CTL_SRC_OSC, ctl);

    /* 클럭 정지(BUSY == 0) 대기 */
    while ((readl(ctl) & CM_CTL_BUSY) && timeout--)
        udelay(1);

    gpio_set_input(PIN_XCLK);
***REMOVED***

static void ov7670_xclk_start(void)
***REMOVED***
    void __iomem *ctl = cm_base + CM_GP0CTL_OFFSET;
    void __iomem *div = cm_base + CM_GP0DIV_OFFSET;

    /* 글리치 방지를 위해 먼저 안전 정지 */
***REMOVED***

    /* GPIO 4 -> GPCLK0(ALT0) */
    gpio_set_alt0(PIN_XCLK);

    /* 분주비 설정 (54MHz / 4 = 13.5MHz) */
    writel(CM_PASSWD | (XCLK_DIVI << 12), div);

    /* 오실레이터 소스 선택 + ENAB 활성화 */
    writel(CM_PASSWD | CM_CTL_SRC_OSC | CM_CTL_ENAB, ctl);

    msleep(10);
***REMOVED***

/* ================= SCCB (2-Wire) Bit-Banging ================= */

static inline void sccb_delay(void)
***REMOVED***
    udelay(5); /* ~100kHz */
***REMOVED***

static void sccb_start(void)
***REMOVED***
    gpio_set_output(PIN_SIOD);
    gpio_write(PIN_SIOD, 1);
    gpio_write(PIN_SIOC, 1);
    sccb_delay();

    gpio_write(PIN_SIOD, 0);
    sccb_delay();
    gpio_write(PIN_SIOC, 0);
    sccb_delay();
***REMOVED***

static void sccb_stop(void)
***REMOVED***
    gpio_set_output(PIN_SIOD);
    gpio_write(PIN_SIOD, 0);
    sccb_delay();

    gpio_write(PIN_SIOC, 1);
    sccb_delay();
    gpio_write(PIN_SIOD, 1);
    sccb_delay();
***REMOVED***

static void sccb_write_byte(u8 data)
***REMOVED***
    int i;

    gpio_set_output(PIN_SIOD);
    for (i = 7; i >= 0; i--) ***REMOVED***
        gpio_write(PIN_SIOD, (data >> i) & 1);
        sccb_delay();
        gpio_write(PIN_SIOC, 1);
        sccb_delay();
        gpio_write(PIN_SIOC, 0);
        sccb_delay();
***REMOVED***

    /* 9번째 비트: Don't-Care Bit (Tri-state 전환) */
    gpio_set_input(PIN_SIOD);
    sccb_delay();
    gpio_write(PIN_SIOC, 1);
    sccb_delay();
    gpio_write(PIN_SIOC, 0);
    sccb_delay();
***REMOVED***

static void sccb_write_reg(u8 reg, u8 val)
***REMOVED***
    sccb_start();
    sccb_write_byte(OV7670_ADDR_WRITE);
    sccb_write_byte(reg);
    sccb_write_byte(val);
    sccb_stop();
    udelay(10);
***REMOVED***

static void ov7670_sensor_init(void)
***REMOVED***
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
***REMOVED***

/* ================= 프레임 캡처 및 파일 오퍼레이션 ================= */

***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***

***REMOVED***
***REMOVED***
    while (!(readl(gplev0) & MASK_VSYNC)) ***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***
    while (readl(gplev0) & MASK_VSYNC) ***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***

***REMOVED***
***REMOVED***

***REMOVED***
    for (row = 0; row < IMG_HEIGHT; row++) ***REMOVED***
***REMOVED***

***REMOVED***
***REMOVED***
        while (!((val = readl(gplev0)) & MASK_HREF)) ***REMOVED***
            if ((val & MASK_VSYNC) || time_after(jiffies, timeout)) ***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***
        ***REMOVED***
    ***REMOVED***
    ***REMOVED***

***REMOVED***

        for (col = 0; col < LINE_BYTES; col++) ***REMOVED***
            while (!((val = readl(gplev0)) & MASK_PCLK)) ***REMOVED***
***REMOVED***
***REMOVED***
        ***REMOVED***

***REMOVED***

            while ((val = readl(gplev0)) & MASK_PCLK) ***REMOVED***
***REMOVED***
***REMOVED***
        ***REMOVED***
    ***REMOVED***

***REMOVED***
***REMOVED***

***REMOVED***
***REMOVED***

***REMOVED***
    ***REMOVED***
***REMOVED***

***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***

***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***

***REMOVED***
***REMOVED***

***REMOVED***
***REMOVED***

***REMOVED***
***REMOVED***
***REMOVED***
    if (ret < 0) ***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***

    if (copy_to_user(user_buf, frame_buf, FRAME_SIZE)) ***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***

***REMOVED***
***REMOVED***
***REMOVED***

static const struct file_operations ov7670_fops = ***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***;

***REMOVED***

***REMOVED***
***REMOVED***
***REMOVED***

***REMOVED***
***REMOVED***
    if (!gpio_base) ***REMOVED***
        pr_err("%s: gpio ioremap failed\n", DRIVER_NAME);
***REMOVED***
***REMOVED***

***REMOVED***
    if (!cm_base) ***REMOVED***
        pr_err("%s: cm ioremap failed\n", DRIVER_NAME);
***REMOVED***
***REMOVED***
***REMOVED***

***REMOVED***
***REMOVED***
    if (!frame_buf) ***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***

***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***

***REMOVED***
***REMOVED***

***REMOVED***
    ret = alloc_chrdev_region(&ov7670_dev_num, 0, 1, DRIVER_NAME);
    if (ret < 0) ***REMOVED***
        pr_err("%s: alloc_chrdev_region failed (%d)\n", DRIVER_NAME, ret);
***REMOVED***
***REMOVED***

***REMOVED***
***REMOVED***
***REMOVED***
    if (ret < 0) ***REMOVED***
        pr_err("%s: cdev_add failed (%d)\n", DRIVER_NAME, ret);
***REMOVED***
***REMOVED***

***REMOVED***
***REMOVED***

    if (IS_ERR(ov7670_class)) ***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***

    ov7670_device = device_create(ov7670_class, NULL, ov7670_dev_num, NULL, DRIVER_NAME);
    if (IS_ERR(ov7670_device)) ***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***

***REMOVED***
            DRIVER_NAME, MAJOR(ov7670_dev_num), MINOR(ov7670_dev_num), FRAME_SIZE);
***REMOVED***

***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***

***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***
***REMOVED***
    pr_info("%s: unloaded\n", DRIVER_NAME);
***REMOVED***

***REMOVED***
***REMOVED***

***REMOVED***
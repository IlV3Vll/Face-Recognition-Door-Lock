// SPDX-License-Identifier: GPL-2.0
/*
 * 4x4 Button Matrix Device Driver (Raspberry Pi 4 / BCM2711)
 *
 *   R1..R4 (가로, 빨강) : GPIO 16, 17, 19, 20 -> 출력 (평소 LOW)
 *   C1..C4 (세로, 파랑) : GPIO 21, 22, 23, 24 -> 입력 + 풀업 + 하강엣지 인터럽트
 *
 *   S1  S2  S3  S4    <- R1
 *   S5  S6  S7  S8    <- R2
 *   S9  S10 S11 S12   <- R3
 *   S13 S14 S15 S16   <- R4
 *   C1  C2  C3  C4
 *
 * 동작
 *   1) 평소에는 모든 행을 LOW 로 두고, 열은 풀업으로 HIGH 상태.
 *   2) 키를 누르면 해당 열이 LOW 로 떨어짐 -> 하강엣지 인터럽트.
 *   3) 인터럽트 핸들러는 열 인터럽트 4개를 끄고 디바운스 후 work 실행.
 *   4) work 에서 행을 하나씩 LOW 로 내리며 열을 읽어 눌린 키를 찾음(스캔).
 *   5) 키 번호(1~16)를 FIFO 에 넣고 세마포어 up -> read() 가 깨어남.
 *   6) 키가 떨어질 때까지 주기적으로 다시 스캔한 뒤 인터럽트를 다시 켬.
 *
 * 사용:  cat /dev/4x4-buttons   (누를 때마다 "S1".."S16" 한 줄씩 출력)
 */

#include <linux/cdev.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/printk.h>
#include <linux/types.h>
#include <linux/uaccess.h>
#include <linux/version.h>
#include <linux/kfifo.h>
#include <linux/workqueue.h>
#include <linux/spinlock.h>
#include <linux/atomic.h>

#include <asm/errno.h>
#include <asm/io.h>

#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_irq.h>

#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/irqdomain.h>
#include <linux/semaphore.h>

#define DEVICE_NAME     "4x4-buttons"

#define GPIO_BASE_ADDR  0xFE200000
#define GPIO_REG_SIZE   0xF4

/* BCM2711 GPIO 레지스터 오프셋 */
#define GPFSEL0         0x00    /* 기능 선택 (핀 10개당 레지스터 1개, 핀당 3bit) */
#define GPSET0          0x1C    /* 출력 HIGH */
#define GPCLR0          0x28    /* 출력 LOW  */
#define GPLEV0          0x34    /* 핀 레벨 읽기 */
#define GPEDS0          0x40    /* 이벤트 검출 상태 (1 쓰면 클리어) */
#define GPIO_PUP_PDN0   0xE4    /* 풀업/풀다운 (핀 16개당 레지스터 1개, 핀당 2bit) */

#define FUNC_INPUT      0x0
#define FUNC_OUTPUT     0x1
#define PULL_NONE       0x0
#define PULL_UP         0x1

#define GPIO_INTC_NAME  "brcm,bcm2711-gpio"

#define ROWS 4
#define COLS 4

#define DEBOUNCE_MS     20      /* 눌림 디바운스 시간 */
#define RELEASE_POLL_MS 20      /* 떼었는지 확인하는 주기 */
#define KEY_FIFO_SIZE   16      /* 2의 거듭제곱 */

static const int row_pins[ROWS] = {16, 17, 19, 20}; /* R1..R4 */
static const int col_pins[COLS] = {21, 22, 23, 24}; /* C1..C4 */

static int major;
static struct class *cls;
static struct device *dev;

static void __iomem *gpio_base;
static DEFINE_SPINLOCK(gpio_reg_lock);

static int col_virq[COLS] = {-1, -1, -1, -1};

/* 눌린 키 번호 저장소 + 개수 카운트용 세마포어 */
static DEFINE_KFIFO(key_fifo, unsigned char, KEY_FIFO_SIZE);
static DEFINE_SPINLOCK(fifo_lock);
static struct semaphore my_semaphore;

/* 스캔 상태 */
enum scan_state {
    STATE_DEBOUNCE,         /* 인터럽트 직후, 진짜 눌림인지 확인 */
    STATE_WAIT_RELEASE,     /* 키를 뗄 때까지 대기 */
};
static enum scan_state state;
static atomic_t scan_busy = ATOMIC_INIT(0);
static struct delayed_work scan_work;

/* ------------------------------------------------------------------ */
/* GPIO 레지스터 헬퍼                                                  */
/* ------------------------------------------------------------------ */

static void gpio_set_func(int pin, u32 func)
{
    void __iomem *reg = gpio_base + GPFSEL0 + (pin / 10) * 4;
    int shift = (pin % 10) * 3;
    unsigned long flags;
    u32 val;

    spin_lock_irqsave(&gpio_reg_lock, flags);
    val = readl(reg);
    val &= ~(0x7 << shift);
    val |= (func & 0x7) << shift;
    writel(val, reg);
    spin_unlock_irqrestore(&gpio_reg_lock, flags);
}

static void gpio_set_pull(int pin, u32 pull)
{
    void __iomem *reg = gpio_base + GPIO_PUP_PDN0 + (pin / 16) * 4;
    int shift = (pin % 16) * 2;
    unsigned long flags;
    u32 val;

    spin_lock_irqsave(&gpio_reg_lock, flags);
    val = readl(reg);
    val &= ~(0x3 << shift);
    val |= (pull & 0x3) << shift;
    writel(val, reg);
    spin_unlock_irqrestore(&gpio_reg_lock, flags);
}

static inline void gpio_out_low(int pin)
{
    writel(BIT(pin), gpio_base + GPCLR0);   /* 사용하는 핀은 모두 0~31 */
}

static inline u32 gpio_read_all(void)
{
    return readl(gpio_base + GPLEV0);
}

/* 대기 상태: 모든 행을 출력 LOW 로 */
static void rows_idle(void)
{
    int r;

    for (r = 0; r < ROWS; r++) {
        gpio_out_low(row_pins[r]);
        gpio_set_func(row_pins[r], FUNC_OUTPUT);
    }
}

static void gpio_matrix_setup(void)
{
    int i;

    /* 행: 풀업 + 출력 LOW */
    for (i = 0; i < ROWS; i++)
        gpio_set_pull(row_pins[i], PULL_UP);
    rows_idle();

    /* 열: 입력 + 풀업 */
    for (i = 0; i < COLS; i++) {
        gpio_set_func(col_pins[i], FUNC_INPUT);
        gpio_set_pull(col_pins[i], PULL_UP);
    }
    udelay(10);
}

/* ------------------------------------------------------------------ */
/* 매트릭스 스캔                                                       */
/* ------------------------------------------------------------------ */

/*
 * 눌린 키 번호(1~16)를 반환, 없으면 0.
 * 스캔 중이 아닌 행은 입력(Hi-Z)으로 둬서, 같은 열의 키 두 개를
 * 동시에 눌러도 출력끼리 단락되지 않게 한다.
 */
static int scan_matrix(void)
{
    int r, c, key = 0;
    u32 lev;

    for (r = 0; r < ROWS; r++)
        gpio_set_func(row_pins[r], FUNC_INPUT);

    for (r = 0; r < ROWS && !key; r++) {
        gpio_out_low(row_pins[r]);
        gpio_set_func(row_pins[r], FUNC_OUTPUT);
        udelay(10);                         /* 신호 안정화 */

        lev = gpio_read_all();
        for (c = 0; c < COLS; c++) {
            if (!(lev & BIT(col_pins[c]))) {   /* LOW = 눌림 */
                key = r * COLS + c + 1;
                break;
            }
        }

        gpio_set_func(row_pins[r], FUNC_INPUT);
    }

    rows_idle();
    return key;
}

static void col_irqs_enable(void)
{
    u32 mask = 0;
    int c;

    /* 스캔 중 생긴 이벤트 플래그 정리 */
    for (c = 0; c < COLS; c++)
        mask |= BIT(col_pins[c]);
    writel(mask, gpio_base + GPEDS0);

    atomic_set(&scan_busy, 0);

    for (c = 0; c < COLS; c++)
        enable_irq(col_virq[c]);
}

static void scan_work_fn(struct work_struct *work)
{
    int key = scan_matrix();

    switch (state) {
    case STATE_DEBOUNCE:
        if (key) {
            unsigned char k = key;

            pr_info("S%d pressed (R%d, C%d)\n",
                    key, (key - 1) / COLS + 1, (key - 1) % COLS + 1);

            if (kfifo_in_spinlocked(&key_fifo, &k, 1, &fifo_lock))
                up(&my_semaphore);
            else
                pr_warn("key buffer full, S%d dropped\n", key);

            state = STATE_WAIT_RELEASE;
            schedule_delayed_work(&scan_work,
                                  msecs_to_jiffies(RELEASE_POLL_MS));
        } else {
            /* 노이즈 또는 뗄 때 생긴 채터링 */
            col_irqs_enable();
        }
        break;

    case STATE_WAIT_RELEASE:
        if (key)
            schedule_delayed_work(&scan_work,
                                  msecs_to_jiffies(RELEASE_POLL_MS));
        else
            col_irqs_enable();
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 파일 오퍼레이션                                                     */
/* ------------------------------------------------------------------ */

static int button_matrix_open(struct inode *, struct file *);
static int button_matrix_release(struct inode *, struct file *);
static ssize_t button_matrix_read(struct file *, char __user *, size_t, loff_t *);

static struct file_operations button_matrix_fops = {
    .owner = THIS_MODULE,
    .read = button_matrix_read,
    .open = button_matrix_open,
    .release = button_matrix_release,
};

static int button_matrix_open(struct inode *inode, struct file *file)
{
    pr_info("Device driver %s is opened.\n", DEVICE_NAME);
    return 0;
}

static int button_matrix_release(struct inode *inode, struct file *file)
{
    pr_info("Device driver %s is closed.\n", DEVICE_NAME);
    return 0;
}

/* 키가 눌릴 때까지 블록, 눌리면 "S번호\n" 반환 (예: "S7\n", "S16\n") */
static ssize_t button_matrix_read(struct file *filep,
                                  char __user *buff,
                                  size_t len,
                                  loff_t *off)
{
    char data[8];
    unsigned char key;
    int data_len;

    if (len < 4)                    /* 최대 "S16\n" = 4바이트 */
        return -EINVAL;

    if (down_interruptible(&my_semaphore))
        return -ERESTARTSYS;

    if (!kfifo_out_spinlocked(&key_fifo, &key, 1, &fifo_lock))
        return -EAGAIN;

    data_len = scnprintf(data, sizeof(data), "S%u\n", key);

    if (copy_to_user(buff, data, data_len))
        return -EFAULT;

    return data_len;
}

/* ------------------------------------------------------------------ */
/* 인터럽트                                                            */
/* ------------------------------------------------------------------ */

static irqreturn_t button_matrix_irq_handler(int irq, void *dev_id)
{
    int c;

    /* 이미 스캔 진행 중이면 무시 */
    if (atomic_xchg(&scan_busy, 1))
        return IRQ_HANDLED;

    /* 스캔하면서 행을 바꾸면 열에 엣지가 생기므로 열 인터럽트 모두 끔 */
    for (c = 0; c < COLS; c++)
        disable_irq_nosync(col_virq[c]);

    state = STATE_DEBOUNCE;
    schedule_delayed_work(&scan_work, msecs_to_jiffies(DEBOUNCE_MS));

    return IRQ_HANDLED;
}

/* GPIO 핀 하나에 대한 인터럽트 등록, 성공 시 virq 반환 */
static int register_handler(int gpio,
                            irqreturn_t (*handler)(int, void *),
                            const char *handler_name)
{
    int ret;
    int virq;
    struct device_node *intc_node;

    struct irq_fwspec gpio_fwspec = {
        .param_count = 2,
        .param = {
            gpio,
            IRQ_TYPE_EDGE_FALLING
        },
    };

    intc_node = of_find_compatible_node(NULL, NULL, GPIO_INTC_NAME);
    if (!intc_node) {
        pr_err("Failed to find %s node\n", GPIO_INTC_NAME);
        return -ENODEV;
    }

    gpio_fwspec.fwnode = of_node_to_fwnode(intc_node);
    virq = irq_create_fwspec_mapping(&gpio_fwspec);
    of_node_put(intc_node);

    if (!virq) {
        pr_err("Failed to create IRQ mapping for GPIO %d\n", gpio);
        return -EINVAL;
    }

    pr_info("GPIO %d virq mapped to: %d\n", gpio, virq);

    /* disable_irq 시 하드웨어에서 바로 막아서 스캔 중 엣지가 쌓이지 않게 */
    irq_set_status_flags(virq, IRQ_DISABLE_UNLAZY);

    ret = request_irq(virq, handler, 0, handler_name, dev);
    if (ret) {
        pr_err("Error %d registering virq %d\n", ret, virq);
        irq_dispose_mapping(virq);
        return ret;
    }

    return virq;
}

static void unregister_handler(int virq)
{
    if (virq > 0) {
        free_irq(virq, dev);
        irq_dispose_mapping(virq);
    }
}

/* ------------------------------------------------------------------ */
/* 모듈 init / exit                                                    */
/* ------------------------------------------------------------------ */

static int __init button_matrix_init(void)
{
    int ret;
    int c;

    sema_init(&my_semaphore, 0);
    INIT_DELAYED_WORK(&scan_work, scan_work_fn);

    major = register_chrdev(0, DEVICE_NAME, &button_matrix_fops);
    if (major < 0) {
        pr_err("Registering button_matrix device failed: %d\n", major);
        return major;
    }
    pr_info("This device was assigned major number %d.\n", major);

    cls = class_create(DEVICE_NAME);        /* 6.4 미만 커널: class_create(THIS_MODULE, DEVICE_NAME) */
    if (IS_ERR(cls)) {
        ret = PTR_ERR(cls);
        goto err_chrdev;
    }

    dev = device_create(cls, NULL, MKDEV(major, 0), NULL, DEVICE_NAME);
    if (IS_ERR(dev)) {
        ret = PTR_ERR(dev);
        goto err_class;
    }
    pr_info("Device created on /dev/%s\n", DEVICE_NAME);

    gpio_base = ioremap(GPIO_BASE_ADDR, GPIO_REG_SIZE);
    if (!gpio_base) {
        pr_err("Failed to map GPIO registers\n");
        ret = -ENOMEM;
        goto err_device;
    }

    gpio_matrix_setup();

    /* 열 4개에 인터럽트 등록 */
    for (c = 0; c < COLS; c++) {
        ret = register_handler(col_pins[c],
                               button_matrix_irq_handler,
                               "button_matrix_irq");
        if (ret < 0) {
            pr_err("Module cannot be initialized\n");
            goto err_irq;
        }
        col_virq[c] = ret;
    }

    pr_info("Button_matrix module initialized successfully\n");
    return 0;

err_irq:
    while (--c >= 0) {
        unregister_handler(col_virq[c]);
        col_virq[c] = -1;
    }
    cancel_delayed_work_sync(&scan_work);
    iounmap(gpio_base);
err_device:
    device_destroy(cls, MKDEV(major, 0));
err_class:
    class_destroy(cls);
err_chrdev:
    unregister_chrdev(major, DEVICE_NAME);
    return ret;
}

static void __exit button_matrix_exit(void)
{
    int c;

    /* 인터럽트 정지 -> 남은 work 취소 -> 해제 */
    for (c = 0; c < COLS; c++)
        if (col_virq[c] > 0)
            disable_irq(col_virq[c]);

    cancel_delayed_work_sync(&scan_work);

    for (c = 0; c < COLS; c++)
        unregister_handler(col_virq[c]);

    /* 행 핀을 입력으로 되돌림 */
    for (c = 0; c < ROWS; c++)
        gpio_set_func(row_pins[c], FUNC_INPUT);

    if (gpio_base)
        iounmap(gpio_base);

    device_destroy(cls, MKDEV(major, 0));
    class_destroy(cls);
    unregister_chrdev(major, DEVICE_NAME);

    pr_info("Button_matrix module removed\n");
}

module_init(button_matrix_init);
module_exit(button_matrix_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Raspberry Pi");
MODULE_DESCRIPTION("GPIO 4x4 Button Matrix Interrupt Device Driver");
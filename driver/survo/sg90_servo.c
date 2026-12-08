// SPDX-License-Identifier: GPL-2.0
/*
 * sg90_servo.c - SG90 서보모터 드라이버 (hrtimer 로 PWM 만들기)
 *
 * 서보는 20ms 마다 펄스를 하나씩 받는다.
 * 펄스가 HIGH 인 시간(0.5ms ~ 2.4ms)으로 각도(0 ~ 180도)가 정해진다.
 *
 *    |<- high_ns ->|<-------- 20ms - high_ns -------->|
 *    ┌─────────────┐                                  ┌───
 *    │             │                                  │
 * ───┘             └──────────────────────────────────┘
 *
 * hrtimer 가 두 번 울리면 한 주기가 끝난다.
 *   첫 번째: 핀 HIGH, high_ns 뒤에 다시 울리도록 예약
 *   두 번째: 핀 LOW,  (20ms - high_ns) 뒤에 다시 울리도록 예약
 *
 * 사용법
 *   echo 90 > /dev/sg90_servo      각도 이동 (write)
 *   ioctl(fd, SG90_IOC_LOCK)       잠금 (0도)
 *   ioctl(fd, SG90_IOC_UNLOCK)     열림 (90도)
 */
#include <linux/module.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/gpio.h>
#include <linux/hrtimer.h>
#include <linux/uaccess.h>

#define DEVICE_NAME   "sg90_servo"
#define SERVO_GPIO    529        /* GPIO17 (물리 핀 11). 라즈베리파이 4, 커널 6.6+ 는 512 + 17 */

#define PERIOD_NS     20000000   /* 한 주기 20ms (50Hz) */
#define MIN_NS        500000     /* 0도   펄스 0.5ms */
#define MAX_NS        2400000    /* 180도 펄스 2.4ms */

#define LOCK_ANGLE    0
#define UNLOCK_ANGLE  90

/* ioctl 명령 (유저 앱과 똑같아야 함) */
#define SG90_IOC_MAGIC   'S'
#define SG90_IOC_LOCK    _IO(SG90_IOC_MAGIC, 1)
#define SG90_IOC_UNLOCK  _IO(SG90_IOC_MAGIC, 2)

static dev_t dev_num;
static struct cdev servo_cdev;
static struct class *servo_class;
static struct hrtimer pwm_timer;

static bool pin_high;            /* 지금 핀이 HIGH 인가 */
static unsigned int high_ns;     /* HIGH 유지 시간 = 각도 */

/* 각도(0~180) → HIGH 시간(ns) 으로 바꿔서 저장 */
static void servo_set_angle(int angle)
{
	if (angle < 0)
		angle = 0;
	if (angle > 180)
		angle = 180;

	/* 타이머 콜백이 동시에 읽으므로 WRITE_ONCE 로 한 번에 쓴다 */
	WRITE_ONCE(high_ns, MIN_NS + (MAX_NS - MIN_NS) * angle / 180);
}

/* hrtimer 가 울릴 때마다 호출: 핀을 뒤집고 다음 시각을 예약 */
static enum hrtimer_restart pwm_timer_cb(struct hrtimer *timer)
{
	unsigned int high = READ_ONCE(high_ns);
	unsigned int next_ns;

	if (!pin_high) {
		gpio_set_value(SERVO_GPIO, 1);   /* 펄스 시작 */
		next_ns = high;
	} else {
		gpio_set_value(SERVO_GPIO, 0);   /* 펄스 끝 */
		next_ns = PERIOD_NS - high;
	}
	pin_high = !pin_high;

	hrtimer_forward_now(timer, ns_to_ktime(next_ns));
	return HRTIMER_RESTART;                  /* 계속 반복 */
}

/* echo 90 > /dev/sg90_servo */
static ssize_t servo_write(struct file *file, const char __user *buf,
			   size_t count, loff_t *ppos)
{
	char kbuf[8] = {0};
	int angle;

	if (count >= sizeof(kbuf))
		return -EINVAL;
	if (copy_from_user(kbuf, buf, count))
		return -EFAULT;
	if (kstrtoint(kbuf, 10, &angle))         /* "90\n" → 90 */
		return -EINVAL;

	servo_set_angle(angle);
	return count;
}

static long servo_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	switch (cmd) {
	case SG90_IOC_LOCK:
		servo_set_angle(LOCK_ANGLE);
		return 0;
	case SG90_IOC_UNLOCK:
		servo_set_angle(UNLOCK_ANGLE);
		return 0;
	default:
		return -ENOTTY;
	}
}

static const struct file_operations servo_fops = {
	.owner          = THIS_MODULE,
	.write          = servo_write,
	.unlocked_ioctl = servo_ioctl,
};

static int __init servo_init(void)
{
	int ret;

	/* 1) GPIO 준비 */
	ret = gpio_request(SERVO_GPIO, "sg90");
	if (ret) {
		pr_err("%s: GPIO %d request failed (%d)\n", DEVICE_NAME, SERVO_GPIO, ret);
		return ret;
	}
	gpio_direction_output(SERVO_GPIO, 0);

	/* 2) /dev/sg90_servo 만들기 */
	ret = alloc_chrdev_region(&dev_num, 0, 1, DEVICE_NAME);
	if (ret)
		goto err_gpio;

	cdev_init(&servo_cdev, &servo_fops);
	ret = cdev_add(&servo_cdev, dev_num, 1);
	if (ret)
		goto err_region;

	servo_class = class_create(DEVICE_NAME);
	if (IS_ERR(servo_class)) {
		ret = PTR_ERR(servo_class);
		goto err_cdev;
	}
	device_create(servo_class, NULL, dev_num, NULL, DEVICE_NAME);

	/* 3) 90도에서 PWM 시작 */
	servo_set_angle(UNLOCK_ANGLE);
	hrtimer_setup(&pwm_timer, pwm_timer_cb, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	hrtimer_start(&pwm_timer, ms_to_ktime(1), HRTIMER_MODE_REL);

	pr_info("%s: loaded (GPIO %d)\n", DEVICE_NAME, SERVO_GPIO);
	return 0;

err_cdev:
	cdev_del(&servo_cdev);
err_region:
	unregister_chrdev_region(dev_num, 1);
err_gpio:
	gpio_free(SERVO_GPIO);
	return ret;
}

static void __exit servo_exit(void)
{
	hrtimer_cancel(&pwm_timer);              /* PWM 멈추기 */
	gpio_set_value(SERVO_GPIO, 0);

	device_destroy(servo_class, dev_num);
	class_destroy(servo_class);
	cdev_del(&servo_cdev);
	unregister_chrdev_region(dev_num, 1);
	gpio_free(SERVO_GPIO);

	pr_info("%s: unloaded\n", DEVICE_NAME);
}

module_init(servo_init);
module_exit(servo_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Doorlock Team");
MODULE_DESCRIPTION("SG90 servo driver using hrtimer");
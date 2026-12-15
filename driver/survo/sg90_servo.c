// SPDX-License-Identifier: GPL-2.0
/*
 * sg90_servo.c - SG90 서보모터 드라이버 (hrtimer / PWM 서브시스템 미사용, kthread 직접 토글)
 *
 * - insmod 즉시 /dev/sg90_servo 생성 및 동작
 * - 사용법:
 *     echo 90 > /dev/sg90_servo
 *     ioctl(fd, SG90_IOC_LOCK)
 *     ioctl(fd, SG90_IOC_UNLOCK)
 */
#include <linux/module.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/gpio.h>
#include <linux/kthread.h>
#include <linux/delay.h>
#include <linux/ktime.h>
#include <linux/uaccess.h>
#include <linux/string.h>

#define DEVICE_NAME   "sg90_servo"
<<<<<<< Updated upstream
<<<<<<< Updated upstream
#define SERVO_GPIO    529        /* GPIO17 (물리 핀 11). 라즈베리파이 4, 커널 6.6+ 기준 */
=======
#define SERVO_GPIO    530        /* GPIO18 (물리 핀 12). 라즈베리파이 4, 커널 6.6+ 는 512 + 18 */
>>>>>>> Stashed changes
=======
#define SERVO_GPIO    530        /* GPIO18 (물리 핀 12). 라즈베리파이 4, 커널 6.6+ 는 512 + 18 */
>>>>>>> Stashed changes

#define PERIOD_NS     20000000U  /* 20ms (50Hz) */
#define MIN_NS        500000U    /* 0도 0.5ms */
#define MAX_NS        2400000U   /* 180도 2.4ms */

#define LOCK_ANGLE    0
#define UNLOCK_ANGLE  90

#define SG90_IOC_MAGIC   'S'
#define SG90_IOC_LOCK    _IO(SG90_IOC_MAGIC, 1)
#define SG90_IOC_UNLOCK  _IO(SG90_IOC_MAGIC, 2)

static dev_t dev_num;
static struct cdev servo_cdev;
static struct class *servo_class;
static struct task_struct *pwm_thread;

static unsigned int high_ns = 1500000U;

static void servo_set_angle(int angle)
{
	if (angle < 0)
		angle = 0;
	if (angle > 180)
		angle = 180;

	WRITE_ONCE(high_ns, MIN_NS + (u32)(((u64)(MAX_NS - MIN_NS) * angle) / 180));
}

/* 펄스 폭만큼 대기 */
static void wait_ns(u64 ns)
{
	u64 start = ktime_get_ns();

	while (ktime_get_ns() - start < ns) {
		if (kthread_should_stop())
			break;
		cond_resched();
	}
}

static int pwm_thread_fn(void *data)
{
	while (!kthread_should_stop()) {
		u32 high = READ_ONCE(high_ns);
		u32 low = (PERIOD_NS > high) ? (PERIOD_NS - high) : 0;

		gpio_set_value(SERVO_GPIO, 1);
		if (high > 0)
			wait_ns(high);

		gpio_set_value(SERVO_GPIO, 0);
		if (low > 0)
			wait_ns(low);
	}

	gpio_set_value(SERVO_GPIO, 0);
	return 0;
}

static ssize_t servo_write(struct file *file, const char __user *buf,
			   size_t count, loff_t *ppos)
{
	char kbuf[16] = {0};
	char *trimmed;
	int angle;

	if (count == 0 || count >= sizeof(kbuf))
		return -EINVAL;
	if (copy_from_user(kbuf, buf, count))
		return -EFAULT;

	trimmed = strstrip(kbuf);
	if (kstrtoint(trimmed, 10, &angle))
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

	ret = gpio_request(SERVO_GPIO, "sg90");
	if (ret) {
		pr_err("%s: GPIO %d request failed (%d)\n", DEVICE_NAME, SERVO_GPIO, ret);
		return ret;
	}
	gpio_direction_output(SERVO_GPIO, 0);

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

	servo_set_angle(UNLOCK_ANGLE);
	pwm_thread = kthread_run(pwm_thread_fn, NULL, "sg90_pwm");
	if (IS_ERR(pwm_thread)) {
		ret = PTR_ERR(pwm_thread);
		goto err_device;
	}

	pr_info("%s: loaded (kthread on GPIO %d)\n", DEVICE_NAME, SERVO_GPIO);
	return 0;

err_device:
	device_destroy(servo_class, dev_num);
	class_destroy(servo_class);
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
	if (pwm_thread)
		kthread_stop(pwm_thread);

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
MODULE_DESCRIPTION("SG90 servo driver using kthread bit-banging");
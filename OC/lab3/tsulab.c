#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/proc_fs.h>
#include <linux/uaccess.h>
#include <linux/timekeeping.h>
#include <linux/rtc.h>
#include <linux/version.h>

#define PROC_NAME      "tsulab"
#define SESSION_YEAR   2027
#define SESSION_MONTH  1
#define SESSION_DAY    11
#define TZ_OFFSET_SEC  (7 * 3600) 

static struct proc_dir_entry *proc_file;

static ssize_t procfile_read(struct file *file, char __user *buffer,
			     size_t buffer_length, loff_t *offset)
{
	char message[128];
	size_t length;
	time64_t now = ktime_get_real_seconds();
	time64_t target = mktime64(SESSION_YEAR, SESSION_MONTH, SESSION_DAY,
				   0, 0, 0) - TZ_OFFSET_SEC;
	s64 left = target - now;

	if (*offset != 0)
		return 0;

	if (left <= 0)
		length = scnprintf(message, sizeof(message),
				   "Session has already started!\n");
	else
		length = scnprintf(message, sizeof(message),
				   "Seconds until the session starts: %lld\n",
				   (long long)left);

	length = min(length, buffer_length);
	if (copy_to_user(buffer, message, length))
		return -EFAULT;

	*offset += length;
	return length;
}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 6, 0)
static const struct proc_ops proc_file_ops = {
	.proc_read = procfile_read,
};
#else
static const struct file_operations proc_file_ops = {
	.read = procfile_read,
};
#endif

static int __init tsulab_init(void)
{
	proc_file = proc_create(PROC_NAME, 0444, NULL, &proc_file_ops);
	if (!proc_file)
		return -ENOMEM;

	pr_info("Welcome to the Tomsk State University\n");
	return 0;
}

static void __exit tsulab_exit(void)
{
	proc_remove(proc_file);
	pr_info("Tomsk State University forever!\n");
}

module_init(tsulab_init);
module_exit(tsulab_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Student");
MODULE_DESCRIPTION("TSU lab: /proc/tsulab with seconds until the session");
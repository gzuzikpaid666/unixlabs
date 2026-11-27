#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/timekeeping.h>
#include <linux/rtc.h>
#include <linux/version.h>
#include <linux/workqueue.h>
#include <linux/slab.h>
#include <linux/random.h>
#include <linux/wait.h>
#include <linux/atomic.h>
#include <linux/jiffies.h>

#define PROC_NAME      "tsulab"
#define SESSION_YEAR   2027
#define SESSION_MONTH  1
#define SESSION_DAY    11
#define TZ_OFFSET_SEC  (7 * 3600)

#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 2, 0)
#define get_random_u32() prandom_u32()
#endif

static int nworks = 5;
static int max_active = 2;
module_param(nworks, int, 0444);
module_param(max_active, int, 0444);

enum { W_QUEUED, W_RUNNING, W_DONE, W_ABORTED, W_CANCELLED };
static const char * const state_name[] = {
	"queued", "running", "done", "aborted", "cancelled"
};

struct long_work {
	struct work_struct work;
	int id;
	int stages;
	int stage_ms;
	atomic_t cur_stage;
	atomic_t state;
};

static struct proc_dir_entry *proc_file;
static struct workqueue_struct *tsulab_wq;
static struct long_work *works;
static int works_cnt;

static atomic_t stopping = ATOMIC_INIT(0);
static DECLARE_WAIT_QUEUE_HEAD(stop_wq);

static void long_work_fn(struct work_struct *w)
{
	struct long_work *lw = container_of(w, struct long_work, work);
	int stage;

	atomic_set(&lw->state, W_RUNNING);

	for (stage = 1; stage <= lw->stages; stage++) {
		if (atomic_read(&stopping))
			goto aborted;

		atomic_set(&lw->cur_stage, stage);
		pr_info("tsulab: work %d: stage %d/%d\n",
			lw->id, stage, lw->stages);

		wait_event_interruptible_timeout(stop_wq,
				atomic_read(&stopping),
				msecs_to_jiffies(lw->stage_ms));
	}

	if (atomic_read(&stopping))
		goto aborted;

	atomic_set(&lw->state, W_DONE);
	pr_info("tsulab: work %d: finished\n", lw->id);
	return;

aborted:
	atomic_set(&lw->state, W_ABORTED);
	pr_info("tsulab: work %d: aborted at stage %d/%d\n",
		lw->id, stage, lw->stages);
}

static void stop_works(void)
{
	int i, done = 0, aborted = 0, cancelled = 0;

	atomic_set(&stopping, 1);
	wake_up_all(&stop_wq);

	for (i = 0; i < works_cnt; i++) {
		if (cancel_work_sync(&works[i].work)) {
			atomic_set(&works[i].state, W_CANCELLED);
			pr_info("tsulab: work %d: cancelled (never started)\n",
				works[i].id);
		}
	}

	destroy_workqueue(tsulab_wq);

	for (i = 0; i < works_cnt; i++) {
		switch (atomic_read(&works[i].state)) {
		case W_DONE:      done++; break;
		case W_ABORTED:   aborted++; break;
		case W_CANCELLED: cancelled++; break;
		}
	}
	pr_info("tsulab: all works stopped: done=%d aborted=%d cancelled=%d (total %d)\n",
		done, aborted, cancelled, works_cnt);

	kfree(works);
}

static int tsulab_show(struct seq_file *m, void *v)
{
	time64_t now = ktime_get_real_seconds();
	time64_t target = mktime64(SESSION_YEAR, SESSION_MONTH, SESSION_DAY,
				   0, 0, 0) - TZ_OFFSET_SEC;
	s64 left = target - now;
	int i;

	if (left <= 0)
		seq_puts(m, "Session has already started!\n");
	else
		seq_printf(m, "Seconds until the session starts: %lld\n",
			   (long long)left);

	seq_printf(m, "Works (%d, max_active=%d):\n", works_cnt, max_active);
	for (i = 0; i < works_cnt; i++) {
		struct long_work *lw = &works[i];

		seq_printf(m, "  work %d: %-9s stage %d/%d (%d ms/stage)\n",
			   lw->id, state_name[atomic_read(&lw->state)],
			   atomic_read(&lw->cur_stage), lw->stages,
			   lw->stage_ms);
	}
	return 0;
}

static int tsulab_open(struct inode *inode, struct file *file)
{
	return single_open(file, tsulab_show, NULL);
}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 6, 0)
static const struct proc_ops proc_file_ops = {
	.proc_open    = tsulab_open,
	.proc_read    = seq_read,
	.proc_lseek   = seq_lseek,
	.proc_release = single_release,
};
#else
static const struct file_operations proc_file_ops = {
	.open    = tsulab_open,
	.read    = seq_read,
	.llseek  = seq_lseek,
	.release = single_release,
};
#endif

static int __init tsulab_init(void)
{
	int i;

	if (nworks < 1 || max_active < 1)
		return -EINVAL;

	works = kcalloc(nworks, sizeof(*works), GFP_KERNEL);
	if (!works)
		return -ENOMEM;
	works_cnt = nworks;

	tsulab_wq = alloc_workqueue("tsulab_wq", WQ_UNBOUND, max_active);
	if (!tsulab_wq) {
		kfree(works);
		return -ENOMEM;
	}

	for (i = 0; i < works_cnt; i++) {
		struct long_work *lw = &works[i];

		lw->id = i + 1;
		lw->stages = 3 + get_random_u32() % 4;
		lw->stage_ms = 1000 + (get_random_u32() % 1500);
		atomic_set(&lw->cur_stage, 0);
		atomic_set(&lw->state, W_QUEUED);
		INIT_WORK(&lw->work, long_work_fn);

		pr_info("tsulab: queue work %d (stages=%d, stage=%d ms)\n",
			lw->id, lw->stages, lw->stage_ms);
		queue_work(tsulab_wq, &lw->work);
	}

	proc_file = proc_create(PROC_NAME, 0444, NULL, &proc_file_ops);
	if (!proc_file) {
		stop_works();
		return -ENOMEM;
	}

	pr_info("Welcome to the Tomsk State University\n");
	return 0;
}

static void __exit tsulab_exit(void)
{
	proc_remove(proc_file);
	stop_works();
	pr_info("Tomsk State University forever!\n");
}

module_init(tsulab_init);
module_exit(tsulab_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Student");
MODULE_DESCRIPTION("TSU lab: /proc/tsulab + long works in a private workqueue");
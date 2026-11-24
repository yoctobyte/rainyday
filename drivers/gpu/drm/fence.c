/* drivers/gpu/drm: fences across the bridge, kernel side. A driver's
   fence leaves as a sync_file (an atomic commit's out-fence, a syncobj's
   export, an execbuf's): the bridge asks here for the fence inside it and
   to be told once it signals (then it signals the kernel's fence it gave
   the client). A client's fence comes in (an in-fence): the bridge makes
   a fence here that stands for it, inside a sync_file (the file DRM's
   sync_file_get_fence looks for), and signals it once the client's has. */
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/workqueue.h>
#include <linux/dma-fence.h>
#include <linux/sync_file.h>

void *bsd_file_data(void *fp);

/* sync_file's file_operations (static in sync_file.c): one sync_file's */
static const struct file_operations *sync_fops;

static int sync_fops_learn(void)
{
    if (sync_fops)
        return 0;
    struct dma_fence *stub = dma_fence_get_stub();
    struct sync_file *sf = sync_file_create(stub);
    dma_fence_put(stub);
    if (!sf)
        return -ENOMEM;
    sync_fops = sf->file->f_op;
    fput(sf->file);
    return 0;
}

/* the fence inside a file of the kernel side's (held), or NULL: not a
   sync_file */
void *bsd_file_fence(void *fp)
{
    struct linux_file *filp = fp ? bsd_file_data(fp) : NULL;
    if (!filp || sync_fops_learn() || filp->f_op != sync_fops)
        return NULL;
    struct sync_file *sf = filp->private_data;
    return dma_fence_get(sf->fence);
}

struct notify {
    struct dma_fence_cb cb;
    struct work_struct work;
    struct dma_fence *fence;
    void (*fn)(void *arg, int status);
    void *arg;
};

static void notify_work(struct work_struct *w)
{
    struct notify *n = container_of(w, struct notify, work);
    int st = dma_fence_get_status(n->fence);
    n->fn(n->arg, st > 0 ? 0 : st ? st : -EIO);
    dma_fence_put(n->fence);
    kfree(n);
}

static void notify_cb(struct dma_fence *f, struct dma_fence_cb *cb)
{
    struct notify *n = container_of(cb, struct notify, cb);
    schedule_work(&n->work);            /* (not under the fence's lock: fn calls the kernel) */
}

/* fn(arg, 0, or -errno: the fence's error), once the fence signals, from
   a worker; the fence's reference is this one's now. 0, or -errno (fn
   not called) */
int bsd_fence_notify(void *fence, void (*fn)(void *arg, int status), void *arg)
{
    struct notify *n = kzalloc(sizeof *n, GFP_KERNEL);
    if (!n) {
        dma_fence_put(fence);
        return -ENOMEM;
    }
    n->fence = fence, n->fn = fn, n->arg = arg;
    INIT_WORK(&n->work, notify_work);
    if (dma_fence_add_callback(fence, &n->cb, notify_cb))
        schedule_work(&n->work);        /* (signaled already) */
    return 0;
}

/* a client's fence, here */
struct stand_in {
    struct dma_fence base;
    spinlock_t lock;
};

static const char *si_name(struct dma_fence *f) { return "rainyday"; }
static const char *si_timeline(struct dma_fence *f) { return "a client's"; }
static const struct dma_fence_ops si_ops = { .get_driver_name = si_name, .get_timeline_name = si_timeline };

/* a new fence, unsignaled, and a sync_file holding it, installed as a
   descriptor of the kernel side's own (the caller takes the file out:
   bsd_fd_take): 0 and *fd, *fence (held: for bsd_fence_signal), or -errno */
int bsd_fence_stand_in(int *fd, void **fence)
{
    struct stand_in *s = kzalloc(sizeof *s, GFP_KERNEL);
    if (!s)
        return -ENOMEM;
    spin_lock_init(&s->lock);
    dma_fence_init(&s->base, &si_ops, &s->lock, dma_fence_context_alloc(1), 1);
    struct sync_file *sf = sync_file_create(&s->base);
    if (!sf) {
        dma_fence_put(&s->base);
        return -ENOMEM;
    }
    int n = get_unused_fd_flags(O_CLOEXEC);
    if (n < 0) {
        fput(sf->file);
        dma_fence_put(&s->base);
        return n;
    }
    fd_install(n, sf->file);
    *fd = n;
    *fence = &s->base;
    return 0;
}

/* the stand-in signaled (status 0, or -errno: failed), its reference dropped */
void bsd_fence_signal(void *fence, int status)
{
    struct dma_fence *f = fence;
    if (status < 0)
        dma_fence_set_error(f, status);
    dma_fence_signal(f);
    dma_fence_put(f);
}

#include <linux/module.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

#define DEVICE_NAME "sbpipe"
#define DEVICE_COUNT 2
#define ATOMIC_BYTES 64

static unsigned int capacity = 4096;
module_param(capacity, uint, 0444);
MODULE_PARM_DESC(capacity, "Bytes per device (minimum 64)");

struct sbpipe_device {
        struct cdev cdev;
        dev_t devt;
        char *buffer;
        size_t head;
        size_t used;
        unsigned int writers;
        struct mutex lock;
        wait_queue_head_t readers_wait;
        wait_queue_head_t writers_wait;
};

static struct sbpipe_device devices[DEVICE_COUNT];
static dev_t first_dev;
static struct class *sbclass;

static int sbpipe_open(struct inode *inode, struct file *file)
{
        struct sbpipe_device *d;

        d = container_of(inode->i_cdev, struct sbpipe_device, cdev);
        file->private_data = d;

        if (file->f_mode & FMODE_WRITE) {
                mutex_lock(&d->lock);
                d->writers++;
                mutex_unlock(&d->lock);
        }

        return stream_open(inode, file);
}

static int sbpipe_release(struct inode *inode, struct file *file)
{
        struct sbpipe_device *d = file->private_data;

        if (file->f_mode & FMODE_WRITE) {
                mutex_lock(&d->lock);
                d->writers--;
                mutex_unlock(&d->lock);

                wake_up_interruptible(&d->readers_wait);
        }

        return 0;
}

static ssize_t sbpipe_read(struct file *file, char __user *dst,
                           size_t n, loff_t *pos)
{
        struct sbpipe_device *d = file->private_data;
        size_t first;
        int ret;

        if (!n)
                return 0;

        for (;;) {
                if (mutex_lock_interruptible(&d->lock))
                        return -ERESTARTSYS;

                if (!d->used && d->writers &&
                !(file->f_flags & O_NONBLOCK)) {
                        mutex_unlock(&d->lock);
                        return -EAGAIN;
                }

                if (d->used || !d->writers)
                        break;

                mutex_unlock(&d->lock);

                if (file->f_flags & O_NONBLOCK)
                        return -EAGAIN;

                ret = wait_event_interruptible(
                        d->readers_wait,
                        READ_ONCE(d->used) || !READ_ONCE(d->writers)
                );

                if (ret)
                        return ret;
        }

        n = min(n, d->used);
        first = min(n, capacity - d->head);

        if (n &&
            (copy_to_user(dst, d->buffer + d->head, first) ||
             (n > first &&
              copy_to_user(dst + first, d->buffer, n - first)))) {
                mutex_unlock(&d->lock);
                return -EFAULT;
        }

        d->head = (d->head + n) % capacity;
        d->used -= n;

        mutex_unlock(&d->lock);

        if (n)
                wake_up_interruptible(&d->writers_wait);

        return n;
}

static ssize_t sbpipe_write(struct file *file, const char __user *src,
                            size_t n, loff_t *pos)
{
        struct sbpipe_device *d = file->private_data;
        size_t need;
        size_t tail;
        size_t first;
        int ret;

        if (!n)
                return 0;

        need = n <= ATOMIC_BYTES ? n : 1;

        for (;;) {
                if (mutex_lock_interruptible(&d->lock))
                        return -ERESTARTSYS;

                if (capacity - d->used >= need)
                        break;

                mutex_unlock(&d->lock);

                if (file->f_flags & O_NONBLOCK)
                        return -EAGAIN;

                ret = wait_event_interruptible(
                        d->writers_wait,
                        capacity - READ_ONCE(d->used) >= need
                );

                if (ret)
                        return ret;
        }

        n = min(n, capacity - d->used);
        tail = (d->head + d->used) % capacity;
        first = min(n, capacity - tail);

        /* Copy data before updating the buffer's used count. */
        if (copy_from_user(d->buffer + tail, src, first) ||
            (n > first &&
             copy_from_user(d->buffer, src + first, n - first))) {
                mutex_unlock(&d->lock);
                return -EFAULT;
        }

        d->used += n;

        mutex_unlock(&d->lock);

        wake_up_interruptible(&d->readers_wait);

        return n;
}

static __poll_t sbpipe_poll(struct file *file, poll_table *wait)
{
        struct sbpipe_device *d = file->private_data;
        __poll_t mask = 0;

        poll_wait(file, &d->readers_wait, wait);
        poll_wait(file, &d->writers_wait, wait);

        mutex_lock(&d->lock);

        if (d->used)
                mask |= EPOLLIN | EPOLLRDNORM;

        if (d->used < capacity)
                mask |= EPOLLOUT | EPOLLWRNORM;

        mutex_unlock(&d->lock);

        return mask;
}

static const struct file_operations sbpipe_fops = {
        .owner = THIS_MODULE,
        .open = sbpipe_open,
        .release = sbpipe_release,
        .read = sbpipe_read,
        .write = sbpipe_write,
        .poll = sbpipe_poll,
};

static void remove_devices(int count)
{
        while (count--) {
                device_destroy(sbclass, devices[count].devt);
                cdev_del(&devices[count].cdev);
                kvfree(devices[count].buffer);
        }

        class_destroy(sbclass);
        unregister_chrdev_region(first_dev, DEVICE_COUNT);
}

static int __init sbpipe_init(void)
{
        struct device *node;
        int ret;
        int i;

        if (capacity < ATOMIC_BYTES) {
                pr_err(KBUILD_MODNAME
                       ": invalid capacity=%u (minimum %u bytes)\n",
                       capacity, (unsigned int)ATOMIC_BYTES);
                return -EINVAL;
        }

        ret = alloc_chrdev_region(&first_dev, 0,
                                  DEVICE_COUNT, DEVICE_NAME);
        if (ret)
                return ret;

        sbclass = class_create(DEVICE_NAME);
        if (IS_ERR(sbclass)) {
                unregister_chrdev_region(first_dev, DEVICE_COUNT);
                return PTR_ERR(sbclass);
        }

        for (i = 0; i < DEVICE_COUNT; i++) {
                struct sbpipe_device *d = &devices[i];

                d->devt = first_dev + i;
                d->buffer = kvmalloc(capacity, GFP_KERNEL);

                if (!d->buffer) {
                        ret = -ENOMEM;
                        goto fail;
                }

                d->head = 0;
                d->used = 0;
                d->writers = 0;

                mutex_init(&d->lock);
                init_waitqueue_head(&d->readers_wait);
                init_waitqueue_head(&d->writers_wait);

                cdev_init(&d->cdev, &sbpipe_fops);
                d->cdev.owner = THIS_MODULE;

                ret = cdev_add(&d->cdev, d->devt, 1);
                if (ret) {
                        kvfree(d->buffer);
                        goto fail;
                }

                node = device_create(sbclass, NULL, d->devt,
                                     NULL, "sbpipe%d", i);

                if (IS_ERR(node)) {
                        ret = PTR_ERR(node);
                        cdev_del(&d->cdev);
                        kvfree(d->buffer);
                        goto fail;
                }
        }

        pr_info(KBUILD_MODNAME
                ": registered %d devices (major=%u, minor=%u..%u, capacity=%u)\n",
                DEVICE_COUNT, MAJOR(first_dev), MINOR(first_dev),
                MINOR(first_dev + DEVICE_COUNT - 1), capacity);

        return 0;

fail:
        remove_devices(i);
        return ret;
}

static void __exit sbpipe_exit(void)
{
        remove_devices(DEVICE_COUNT);

        pr_info(KBUILD_MODNAME
                ": unregistered %d devices\n",
                DEVICE_COUNT);
}

module_init(sbpipe_init);
module_exit(sbpipe_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Do Tuan Khanh");
MODULE_DESCRIPTION("Two independent bounded byte streams");
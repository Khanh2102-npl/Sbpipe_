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
        struct sbpipe_device *dev;

        dev = container_of(inode->i_cdev,
                           struct sbpipe_device, cdev);

        file->private_data = dev;

        if (file->f_mode & FMODE_WRITE) {
                mutex_lock(&dev->lock);
                WRITE_ONCE(dev->writers, dev->writers + 1);
                mutex_unlock(&dev->lock);
        }

        return stream_open(inode, file);
}

static int sbpipe_release(struct inode *inode, struct file *file)
{
        struct sbpipe_device *dev = file->private_data;

        if (file->f_mode & FMODE_WRITE) {
                mutex_lock(&dev->lock);
                WRITE_ONCE(dev->writers, dev->writers - 1);
                mutex_unlock(&dev->lock);

                wake_up_interruptible(&dev->readers_wait);
        }

        return 0;
}

static ssize_t sbpipe_read(struct file *file, char __user *dst,
                           size_t count, loff_t *pos)
{
        struct sbpipe_device *dev = file->private_data;
        size_t first;
        int ret;

        if (!count)
                return 0;

        for (;;) {
                if (mutex_lock_interruptible(&dev->lock))
                        return -ERESTARTSYS;

                if (dev->used || !dev->writers)
                        break;

                mutex_unlock(&dev->lock);

                if (file->f_flags & O_NONBLOCK)
                        return -EAGAIN;

                ret = wait_event_interruptible(
                        dev->readers_wait,
                        READ_ONCE(dev->used) || !READ_ONCE(dev->writers)
                );

                if (ret)
                        return ret;
        }

        count = min(count, dev->used);

        first = min(count, capacity - dev->head);

        /* Copy data from the ring buffer to user space. */
        if (count &&
            (copy_to_user(dst, dev->buffer + dev->head, first) ||
             (count > first &&
              copy_to_user(dst + first, dev->buffer, count - first)))) {
                mutex_unlock(&dev->lock);
                return -EFAULT;
        }

        dev->head = (dev->head + count) % capacity;
        WRITE_ONCE(dev->used, dev->used - count);

        mutex_unlock(&dev->lock);

        if (count)
                wake_up_interruptible(&dev->writers_wait);

        return count;
}

static ssize_t sbpipe_write(struct file *file, const char __user *src,
                            size_t count, loff_t *pos)
{
        struct sbpipe_device *dev = file->private_data;
        size_t need;
        size_t tail;
        size_t first;
        int ret;

        if (!count)
                return 0;

        /* Small writes must have enough space for the entire operation. */
        need = count <= ATOMIC_BYTES ? count : 1;

        for (;;) {
                if (mutex_lock_interruptible(&dev->lock))
                        return -ERESTARTSYS;

                if (capacity - dev->used >= need)
                        break;

                mutex_unlock(&dev->lock);

                if (file->f_flags & O_NONBLOCK)
                        return -EAGAIN;

                ret = wait_event_interruptible(
                        dev->writers_wait,
                        capacity - READ_ONCE(dev->used) >= need
                );

                if (ret)
                        return ret;
        }

        /* Large writes may be partially completed. */
        count = min(count, capacity - dev->used);

        tail = (dev->head + dev->used) % capacity;
        first = min(count, capacity - tail);

        /* Publish the new data only after both copies succeed. */
        if (copy_from_user(dev->buffer + tail, src, first) ||
            (count > first &&
             copy_from_user(dev->buffer, src + first, count - first))) {
                mutex_unlock(&dev->lock);
                return -EFAULT;
        }

        WRITE_ONCE(dev->used, dev->used + count);

        mutex_unlock(&dev->lock);

        wake_up_interruptible(&dev->readers_wait);

        return count;
}

static __poll_t sbpipe_poll(struct file *file, poll_table *wait)
{
        struct sbpipe_device *dev = file->private_data;
        __poll_t mask = 0;

        poll_wait(file, &dev->readers_wait, wait);
        poll_wait(file, &dev->writers_wait, wait);

        mutex_lock(&dev->lock);

        if (dev->used)
                mask |= EPOLLIN | EPOLLRDNORM;

        if (dev->used < capacity)
                mask |= EPOLLOUT | EPOLLWRNORM;

        mutex_unlock(&dev->lock);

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
                struct sbpipe_device *dev = &devices[i];

                dev->devt = first_dev + i;
                dev->buffer = kvmalloc(capacity, GFP_KERNEL);

                if (!dev->buffer) {
                        ret = -ENOMEM;
                        goto fail;
                }

                mutex_init(&dev->lock);
                init_waitqueue_head(&dev->readers_wait);
                init_waitqueue_head(&dev->writers_wait);

                cdev_init(&dev->cdev, &sbpipe_fops);
                dev->cdev.owner = THIS_MODULE;

                ret = cdev_add(&dev->cdev, dev->devt, 1);
                if (ret) {
                        kvfree(dev->buffer);
                        goto fail;
                }

                node = device_create(sbclass, NULL, dev->devt,
                                     NULL, "sbpipe%d", i);

                if (IS_ERR(node)) {
                        ret = PTR_ERR(node);
                        cdev_del(&dev->cdev);
                        kvfree(dev->buffer);
                        goto fail;
                }
        }

        pr_info(KBUILD_MODNAME
                ": registered %d devices (major=%u, minor=%u..%u, capacity=%u)\n",
                DEVICE_COUNT,
                MAJOR(first_dev),
                MINOR(first_dev),
                MINOR(first_dev + DEVICE_COUNT - 1),
                capacity);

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
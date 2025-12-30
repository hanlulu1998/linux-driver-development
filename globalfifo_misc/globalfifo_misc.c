#include <linux/module.h>
#include <linux/fs.h>
#include <linux/uaccess.h>
#include <linux/slab.h>
#include <linux/init.h>
#include <linux/mutex.h>
#include <linux/miscdevice.h>
#include <linux/wait.h>
#include <linux/poll.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/fs.h>

#define GLOBALFIFO_SIZE 0x1000
#define FIFO_CLEAR 0x1
#define DEVICE_NUM 4

struct globalfifo_misc_dev* globalfifo_misc_devp[DEVICE_NUM] = {0};

struct globalfifo_misc_dev {
    struct miscdevice miscdev;
    unsigned int current_len;
    unsigned char mem[GLOBALFIFO_SIZE];
    struct mutex mutex;
    wait_queue_head_t r_wait;
    wait_queue_head_t w_wait;
    struct fasync_struct* async_queue;
};


static ssize_t globalfifo_misc_read(struct file* filp, char __user* buf, size_t count, loff_t* off) {
    int ret = 0;

    struct globalfifo_misc_dev* dev = filp->private_data;
    DECLARE_WAITQUEUE(wait, current);

    mutex_lock(&dev->mutex);
    add_wait_queue(&dev->r_wait, &wait);


    while(dev->current_len == 0) {
        if(filp->f_flags & O_NONBLOCK) {
            ret = -EAGAIN;
            goto out1;
        }

        __set_current_state(TASK_INTERRUPTIBLE);
        mutex_unlock(&dev->mutex);

        schedule();

        if(signal_pending(current)) {
            ret = -ERESTARTSYS;
            goto out2;
        }

        mutex_lock(&dev->mutex);
    }

    if(count > dev->current_len)
        count = dev->current_len;

    if(copy_to_user(buf, dev->mem, count)) {
        ret = -EFAULT;
        goto out1;
    } else {
        memcpy(dev->mem, dev->mem + count, dev->current_len - count);
        dev->current_len -= count;
        printk(KERN_INFO "read %zu bytes, current_len: %u\n", count, dev->current_len);

        wake_up_interruptible(&dev->w_wait);

        ret = count;
    }

out1:
    mutex_unlock(&dev->mutex);
out2:
    remove_wait_queue(&dev->r_wait, &wait);
    set_current_state(TASK_RUNNING);
    return ret;
}

static ssize_t globalfifo_misc_write(struct file* filp, const char __user* buf, size_t count, loff_t* off) {
    int ret = 0;

    struct globalfifo_misc_dev* dev = filp->private_data;

    DECLARE_WAITQUEUE(wait, current);
    mutex_lock(&dev->mutex);

    add_wait_queue(&dev->w_wait, &wait);

    while(dev->current_len == GLOBALFIFO_SIZE) {
        if(filp->f_flags & O_NONBLOCK) {
            ret = -EAGAIN;
            goto out1;
        }

        __set_current_state(TASK_INTERRUPTIBLE);
        mutex_unlock(&dev->mutex);

        schedule();
        if(signal_pending(current)) {
            ret = -ERESTARTSYS;
            goto out2;
        }
        mutex_lock(&dev->mutex);
    }

    if(count > GLOBALFIFO_SIZE - dev->current_len)
        count = GLOBALFIFO_SIZE - dev->current_len;

    if(copy_from_user(dev->mem + dev->current_len, buf, count)) {
        ret = -EFAULT;
        goto out1;
    } else {

        dev->current_len += count;
        printk(KERN_INFO "write %zu bytes, current_len: %u\n", count, dev->current_len);
        wake_up_interruptible(&dev->r_wait);

        if(dev->async_queue) {
            kill_fasync(&dev->async_queue, SIGIO, POLL_IN);
            printk(KERN_DEBUG "%s kill SIGIO\n", __func__);
        }

        ret = count;
    }

out1:
    mutex_unlock(&dev->mutex);
out2:
    remove_wait_queue(&dev->w_wait, &wait);
    set_current_state(TASK_RUNNING);
    return ret;
}


static loff_t globalfifo_misc_llseek(struct file* filp, loff_t off, int whence) {
    loff_t ret = 0;
    switch(whence) {
        case SEEK_SET:
            if(off < 0 || off > GLOBALFIFO_SIZE) {
                ret = -EINVAL;
                break;
            }

            filp->f_pos = off;
            ret = filp->f_pos;
            break;

        case SEEK_CUR:
            loff_t cur_pos = filp->f_pos + off;

            if(cur_pos < 0 || cur_pos > GLOBALFIFO_SIZE) {
                ret = -EINVAL;
                break;
            }

            filp->f_pos = cur_pos;
            ret = filp->f_pos;
            break;
        default:
            ret = -EINVAL;
            break;
    }
    return ret;
}


static long globalfifo_misc_ioctl(struct file* filp, unsigned int cmd, unsigned long arg) {
    struct globalfifo_misc_dev* dev = filp->private_data;

    switch(cmd) {
        case FIFO_CLEAR:
            mutex_lock(&dev->mutex);
            memset(dev->mem, 0, GLOBALFIFO_SIZE);
            mutex_unlock(&dev->mutex);
            printk(KERN_INFO "globalfifo_misc is set to zero\n");
            break;
        default:
            return -EINVAL;
    }
    return 0;
}

static int globalfifo_misc_fasync(int fd, struct file* filp, int mode) {
    struct globalfifo_misc_dev* dev = filp->private_data;
    return fasync_helper(fd, filp, mode, &dev->async_queue);
}

static int globalfifo_misc_open(struct inode* inode, struct file* filp) {
    struct miscdevice* misc = filp->private_data;
    struct globalfifo_misc_dev* dev = container_of(misc, struct globalfifo_misc_dev, miscdev);
    filp->private_data = dev;
    return 0;
}

static int globalfifo_misc_release(struct inode* inode, struct file* filp) {
    globalfifo_misc_fasync(-1, filp, 0);
    return 0;
}


static unsigned int globalfifo_misc_poll(struct file* filp, poll_table* wait) {
    unsigned int mask = 0;

    struct globalfifo_misc_dev* dev = filp->private_data;

    mutex_lock(&dev->mutex);

    poll_wait(filp, &dev->r_wait, wait);
    poll_wait(filp, &dev->w_wait, wait);


    if(dev->current_len != 0)
        mask |= POLLIN | POLLRDNORM;

    if(dev->current_len != GLOBALFIFO_SIZE)
        mask |= POLLOUT | POLLWRNORM;

    mutex_unlock(&dev->mutex);

    return mask;
}

static const struct file_operations globalfifo_misc_fops = {
    .owner = THIS_MODULE,
    .llseek = globalfifo_misc_llseek,
    .read = globalfifo_misc_read,
    .write = globalfifo_misc_write,
    .unlocked_ioctl = globalfifo_misc_ioctl,
    .open = globalfifo_misc_open,
    .release = globalfifo_misc_release,
    .poll = globalfifo_misc_poll,
    .fasync = globalfifo_misc_fasync,
};


static int globalfifo_misc_probe(struct platform_device* pdev) {
    int i = 0;
    int ret = 0;

    for(i = 0; i < DEVICE_NUM; ++i) {
        struct globalfifo_misc_dev* dev = NULL;
        dev = devm_kzalloc(&pdev->dev, sizeof(struct globalfifo_misc_dev), GFP_KERNEL);
        if(!dev) {
            ret = -ENOMEM;
        }

        dev->miscdev.minor = MISC_DYNAMIC_MINOR;
        dev->miscdev.name = devm_kasprintf(&pdev->dev, GFP_KERNEL, "globalfifo_misc%d", i);
        dev->miscdev.fops = &globalfifo_misc_fops;

        mutex_init(&dev->mutex);
        init_waitqueue_head(&dev->r_wait);
        init_waitqueue_head(&dev->w_wait);

        ret = misc_register(&dev->miscdev);
        if(ret) {
            dev_err(&pdev->dev, "misc register failed for %d\n", i);
            goto fail_register;
        }
        globalfifo_misc_devp[i] = dev;
    }
    platform_set_drvdata(pdev, globalfifo_misc_devp);
    return 0;

fail_register:
    while(--i >= 0) {
        misc_deregister(&globalfifo_misc_devp[i]->miscdev);
    }
    return ret;
}


static int globalfifo_remove(struct platform_device* pdev) {
    int i = 0;
    for(i = 0; i < DEVICE_NUM; ++i) {
        if(globalfifo_misc_devp[i]) {
            misc_deregister(&globalfifo_misc_devp[i]->miscdev);
        }
    }
    return 0;
}

static struct platform_driver globalfifo_misc_driver = {
    .probe = globalfifo_misc_probe,
    .remove = globalfifo_remove,
    .driver = {
        .name = "globalfifo_misc",
        .owner = THIS_MODULE,
    },
};

module_platform_driver(globalfifo_misc_driver);
MODULE_AUTHOR("KINGE <hanlulu1998@outlook.com>");
MODULE_LICENSE("GPL v2");
MODULE_DESCRIPTION("A simple globalfifo_misc driver");
MODULE_VERSION("1.0");


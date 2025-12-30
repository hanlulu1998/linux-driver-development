#include <linux/module.h>
#include <linux/fs.h>
#include <linux/uaccess.h>
#include <linux/slab.h>
#include <linux/init.h>
#include <linux/cdev.h>
#include <linux/mutex.h>
#include <linux/device.h>
#include <linux/wait.h>
#include <linux/poll.h>
#include <linux/fs.h>


#define GLOBALFIFO_SIZE 0x1000
#define GLOBALFIFO_MAJOR 231

// #define GLOBALFIFO_MAGIC 'g'
// #define FIFO_CLEAR _IO(GLOBALFIFO_MAGIC, 0)

#define FIFO_CLEAR 0x1

#define DEVICE_NUM 4


static int globalfifo_major = GLOBALFIFO_MAJOR;
module_param(globalfifo_major, int, S_IRUGO);

struct globalfifo_dev* globalfifo_devp = NULL;
struct class* globalfifo_class = NULL;

struct globalfifo_dev {
    struct cdev cdev;
    unsigned int current_len;
    unsigned char mem[GLOBALFIFO_SIZE];
    struct mutex mutex;
    wait_queue_head_t r_wait;
    wait_queue_head_t w_wait;
    struct fasync_struct* async_queue;
};


static ssize_t globalfifo_read(struct file* filp, char __user* buf, size_t count, loff_t* off) {
    int ret = 0;

    struct globalfifo_dev* dev = filp->private_data;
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

static ssize_t globalfifo_write(struct file* filp, const char __user* buf, size_t count, loff_t* off) {
    int ret = 0;

    struct globalfifo_dev* dev = filp->private_data;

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


static loff_t globalfifo_llseek(struct file* filp, loff_t off, int whence) {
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


static long globalfifo_ioctl(struct file* filp, unsigned int cmd, unsigned long arg) {
    struct globalfifo_dev* dev = filp->private_data;

    switch(cmd) {
        case FIFO_CLEAR:
            mutex_lock(&dev->mutex);
            memset(dev->mem, 0, GLOBALFIFO_SIZE);
            mutex_unlock(&dev->mutex);
            printk(KERN_INFO "globalfifo is set to zero\n");
            break;
        default:
            return -EINVAL;
    }
    return 0;
}

static int globalfifo_fasync(int fd, struct file* filp, int mode) {
    struct globalfifo_dev* dev = filp->private_data;
    return fasync_helper(fd, filp, mode, &dev->async_queue);
}

static int globalfifo_open(struct inode* inode, struct file* filp) {
    filp->private_data = container_of(inode->i_cdev, struct globalfifo_dev, cdev);
    return 0;
}

static int globalfifo_release(struct inode* inode, struct file* filp) {
    globalfifo_fasync(-1, filp, 0);
    return 0;
}


static unsigned int globalfifo_poll(struct file* filp, poll_table* wait) {
    unsigned int mask = 0;

    struct globalfifo_dev* dev = filp->private_data;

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

static const struct file_operations globalfifo_fops = {
    .owner = THIS_MODULE,
    .llseek = globalfifo_llseek,
    .read = globalfifo_read,
    .write = globalfifo_write,
    .unlocked_ioctl = globalfifo_ioctl,
    .open = globalfifo_open,
    .release = globalfifo_release,
    .poll = globalfifo_poll,
    .fasync = globalfifo_fasync,
};


static void globalfifo_setup_cdev(struct globalfifo_dev* dev, int index) {
    int err;
    dev_t devno = MKDEV(globalfifo_major, index);


    cdev_init(&dev->cdev, &globalfifo_fops);

    dev->cdev.owner = THIS_MODULE;

    err = cdev_add(&dev->cdev, devno, 1);

    if(err) {
        printk(KERN_NOTICE "Error %d adding globalfifo%d", err, index);
        return;
    }

    device_create(globalfifo_class, NULL, devno, dev, "globalfifo%d", index);
}


static int __init globalfifo_init(void) {
    int ret;
    int i = 0;

    dev_t devno;

    if(globalfifo_major) {
        devno = MKDEV(globalfifo_major, 0);
        ret = register_chrdev_region(devno, DEVICE_NUM, "globalfifo");
    } else {
        ret = alloc_chrdev_region(&devno, 0, DEVICE_NUM, "globalfifo");
        globalfifo_major = MAJOR(devno);
    }

    if(ret < 0) {
        printk(KERN_ERR "globalfifo: failed to get major number\n");
        return ret;
    }

    globalfifo_devp = kmalloc(sizeof(struct globalfifo_dev) * DEVICE_NUM, GFP_KERNEL);
    if(!globalfifo_devp) {
        ret = -ENOMEM;
        goto fail_malloc;
    }

    memset(globalfifo_devp, 0, sizeof(struct globalfifo_dev) * DEVICE_NUM);

    globalfifo_class = class_create(THIS_MODULE, "globalfifo");
    if(IS_ERR(globalfifo_class)) {
        ret = PTR_ERR(globalfifo_class);
        goto fail_class;
    }


    for(; i < DEVICE_NUM; ++i) {
        mutex_init(&globalfifo_devp[i].mutex);
        globalfifo_setup_cdev(globalfifo_devp + i, i);
        init_waitqueue_head(&globalfifo_devp[i].r_wait);
        init_waitqueue_head(&globalfifo_devp[i].w_wait);
    }

    printk(KERN_INFO "globalfifo: module loaded successfully\n");
    return 0;
fail_class:
    kfree(globalfifo_devp);
    globalfifo_devp = NULL;

fail_malloc:
    unregister_chrdev_region(MKDEV(globalfifo_major, 0), DEVICE_NUM);
    return ret;
}
module_init(globalfifo_init);

static void __exit globalfifo_exit(void) {
    int i = 0;

    if(!globalfifo_devp)
        return;

    for(; i < DEVICE_NUM; ++i) {
        cdev_del(&globalfifo_devp[i].cdev);
        device_destroy(globalfifo_class, MKDEV(globalfifo_major, i));
        mutex_destroy(&globalfifo_devp[i].mutex);
    }



    if(globalfifo_class) {
        class_destroy(globalfifo_class);
        globalfifo_class = NULL;
    }

    kfree(globalfifo_devp);
    globalfifo_devp = NULL;


    unregister_chrdev_region(MKDEV(globalfifo_major, 0), DEVICE_NUM);

    printk(KERN_INFO "globalfifo: module unloaded\n");
}
module_exit(globalfifo_exit);

MODULE_AUTHOR("KINGE <hanlulu1998@outlook.com>");
MODULE_LICENSE("GPL v2");
MODULE_DESCRIPTION("A simple globalfifo driver");
MODULE_VERSION("1.0");


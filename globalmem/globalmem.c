#include <linux/module.h>
#include <linux/fs.h>
#include <linux/uaccess.h>
#include <linux/slab.h>
#include <linux/init.h>
#include <linux/cdev.h>
#include <linux/mutex.h>
#include <linux/device.h>

#define GLOBALMEM_SIZE 0x1000
#define GLOBALMEM_MAJOR 230

#define GLOBALMEM_MAGIC 'g'
#define MEM_CLEAR _IO(GLOBALMEM_MAGIC, 0)
#define DEVICE_NUM 4


static int globalmem_major = GLOBALMEM_MAJOR;
module_param(globalmem_major, int, S_IRUGO);

struct globalmem_dev* globalmem_devp = NULL;
struct class* globalmem_class = NULL;

struct globalmem_dev {
    struct cdev cdev;
    unsigned char mem[GLOBALMEM_SIZE];
    struct mutex mutex;
};


static ssize_t globalmem_read(struct file* filp, char __user* buf, size_t size, loff_t* off) {
    loff_t p = *off;
    size_t count = size;

    int ret = 0;


    struct globalmem_dev* dev = filp->private_data;

    if(p >= GLOBALMEM_SIZE)
        return 0;

    if(count > GLOBALMEM_SIZE - p)
        count = GLOBALMEM_SIZE - p;

    mutex_lock(&dev->mutex);
    if(copy_to_user(buf, dev->mem + p, count)) {
        ret = -EFAULT;
    } else {
        *off += count;
        ret = count;
        printk(KERN_INFO "read %zu bytes from %lld\n", count, p);
    }
    mutex_unlock(&dev->mutex);

    return ret;
}

static ssize_t globalmem_write(struct file* filp, const char __user* buf, size_t size, loff_t* off) {
    loff_t p = *off;
    size_t count = size;

    int ret = 0;

    struct globalmem_dev* dev = filp->private_data;

    if(p >= GLOBALMEM_SIZE)
        return 0;

    if(count > GLOBALMEM_SIZE - p)
        count = GLOBALMEM_SIZE - p;

    mutex_lock(&dev->mutex);
    if(copy_from_user(dev->mem + p, buf, count)) {
        ret = -EFAULT;
    } else {
        *off += count;
        ret = count;
        printk(KERN_INFO "written %zu bytes from %lld\n", count, p);
    }
    mutex_unlock(&dev->mutex);

    return ret;
}


static loff_t globalmem_llseek(struct file* filp, loff_t off, int whence) {
    loff_t ret = 0;
    switch(whence) {
        case SEEK_SET:
            if(off < 0 || off > GLOBALMEM_SIZE) {
                ret = -EINVAL;
                break;
            }

            filp->f_pos = off;
            ret = filp->f_pos;
            break;

        case SEEK_CUR:
            loff_t cur_pos = filp->f_pos + off;

            if(cur_pos < 0 || cur_pos > GLOBALMEM_SIZE) {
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


static long globalmem_ioctl(struct file* filp, unsigned int cmd, unsigned long arg) {
    struct globalmem_dev* dev = filp->private_data;

    switch(cmd) {
        case MEM_CLEAR:
            mutex_lock(&dev->mutex);
            memset(dev->mem, 0, GLOBALMEM_SIZE);
            mutex_unlock(&dev->mutex);
            printk(KERN_INFO "globalmem is set to zero\n");
            break;
        default:
            return -EINVAL;
    }
    return 0;
}

static int globalmem_open(struct inode* inode, struct file* filp) {
    filp->private_data = container_of(inode->i_cdev, struct globalmem_dev, cdev);
    return 0;
}

static int globalmem_release(struct inode* inode, struct file* filp) {
    return 0;
}


static const struct file_operations globalmem_fops = {
    .owner = THIS_MODULE,
    .llseek = globalmem_llseek,
    .read = globalmem_read,
    .write = globalmem_write,
    .unlocked_ioctl = globalmem_ioctl,
    .open = globalmem_open,
    .release = globalmem_release,
};


static void globalmem_setup_cdev(struct globalmem_dev* dev, int index) {
    int err;
    dev_t devno = MKDEV(globalmem_major, index);


    cdev_init(&dev->cdev, &globalmem_fops);

    dev->cdev.owner = THIS_MODULE;

    err = cdev_add(&dev->cdev, devno, 1);

    if(err) {
        printk(KERN_NOTICE "Error %d adding globalmem%d", err, index);
        return;
    }

    device_create(globalmem_class, NULL, devno, dev, "globalmem%d", index);
}


static int __init globalmem_init(void) {
    int ret;
    int i = 0;

    dev_t devno;

    if(globalmem_major) {
        devno = MKDEV(globalmem_major, 0);
        ret = register_chrdev_region(devno, DEVICE_NUM, "globalmem");
    } else {
        ret = alloc_chrdev_region(&devno, 0, DEVICE_NUM, "globalmem");
        globalmem_major = MAJOR(devno);
    }

    if(ret < 0) {
        printk(KERN_ERR "globalmem: failed to get major number\n");
        return ret;
    }

    globalmem_devp = kmalloc(sizeof(struct globalmem_dev) * DEVICE_NUM, GFP_KERNEL);
    if(!globalmem_devp) {
        ret = -ENOMEM;
        goto fail_malloc;
    }

    memset(globalmem_devp, 0, sizeof(struct globalmem_dev) * DEVICE_NUM);

    globalmem_class = class_create(THIS_MODULE, "globalmem");
    if(IS_ERR(globalmem_class)) {
        ret = PTR_ERR(globalmem_class);
        goto fail_class;
    }


    for(; i < DEVICE_NUM; ++i) {
        mutex_init(&globalmem_devp[i].mutex);
        globalmem_setup_cdev(globalmem_devp + i, i);
    }

    printk(KERN_INFO "globalmem: module loaded successfully\n");
    return 0;
fail_class:
    kfree(globalmem_devp);
    globalmem_devp = NULL;

fail_malloc:
    unregister_chrdev_region(MKDEV(globalmem_major, 0), DEVICE_NUM);
    return ret;
}
module_init(globalmem_init);

static void __exit globalmem_exit(void) {
    int i = 0;

    if(!globalmem_devp)
        return;

    for(; i < DEVICE_NUM; ++i) {
        cdev_del(&globalmem_devp[i].cdev);
        device_destroy(globalmem_class, MKDEV(globalmem_major, i));
        mutex_destroy(&globalmem_devp[i].mutex);
    }



    if(globalmem_class) {
        class_destroy(globalmem_class);
        globalmem_class = NULL;
    }

    kfree(globalmem_devp);
    globalmem_devp = NULL;


    unregister_chrdev_region(MKDEV(globalmem_major, 0), DEVICE_NUM);

    printk(KERN_INFO "globalmem: module unloaded\n");
}
module_exit(globalmem_exit);

MODULE_AUTHOR("KINGE <hanlulu1998@outlook.com>");
MODULE_LICENSE("GPL v2");
MODULE_DESCRIPTION("A simple globalmem driver");
MODULE_VERSION("1.0");


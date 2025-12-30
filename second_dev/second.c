#include <linux/module.h>
#include <linux/fs.h>
#include <linux/uaccess.h>
#include <linux/slab.h>
#include <linux/init.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/mm.h>
#include <linux/timer.h>

#define SECOND_MAJOR 248

static int second_major = SECOND_MAJOR;
module_param(second_major, int, S_IRUGO);



struct second_dev {
    struct cdev cdev;
    atomic_t counter;
    struct timer_list s_timer;
};


static struct second_dev* second_devp = NULL;
static struct class* second_class = NULL;

static void second_timer_hanlder(struct timer_list * timer) {
    mod_timer(&second_devp->s_timer, jiffies + HZ);
    atomic_inc(&second_devp->counter);
    printk(KERN_INFO "second timer expired at %lu, counter = %d\n", jiffies, atomic_read(&second_devp->counter));
}

static int second_open(struct inode* inode, struct file* filp) {

    timer_setup(&second_devp->s_timer,second_timer_hanlder, 0);
    second_devp->s_timer.expires = jiffies + HZ;

    add_timer(&second_devp->s_timer);
    atomic_set(&second_devp->counter, 0);
    return 0;
}


static int second_release(struct inode* inode, struct file* filp) {
    del_timer(&second_devp->s_timer);
    return 0;
}


static ssize_t second_read(struct file* filp, char __user* buf, size_t count, loff_t* f_pos) {
    int counter = atomic_read(&second_devp->counter);
    if(put_user(counter, (int*) buf))
        return -EFAULT;
    else
        return sizeof(int);
}


static const struct file_operations second_fops = {
    .owner = THIS_MODULE,
    .open = second_open,
    .release = second_release,
    .read = second_read,
};

static void second_setup_cdev(struct second_dev* dev, int index) {
    int ret;
    dev_t devno = MKDEV(second_major, index);
    cdev_init(&dev->cdev, &second_fops);
    dev->cdev.owner = THIS_MODULE;

    ret = cdev_add(&dev->cdev, devno, 1);
    if(ret)
        printk(KERN_ERR "Error %d adding second", ret);

    if(!second_class || IS_ERR(second_class))
        printk(KERN_NOTICE "You need to manually create /dev/second.\n");
    else
        device_create(second_class, NULL, devno, NULL, "second");
}


static int __init second_init(void) {
    int ret;
    dev_t devno;

    if(second_major) {
        devno = MKDEV(second_major, 0);
        ret = register_chrdev_region(devno, 1, "second");
    } else {
        ret = alloc_chrdev_region(&devno, 0, 1, "second");
        second_major = MAJOR(devno);
    }

    if(ret < 0)
        return ret;

    second_class = class_create(THIS_MODULE, "second");
    second_devp = kzalloc(sizeof(struct second_dev), GFP_KERNEL);
    if(!second_devp) {
        ret = -ENOMEM;
        goto fail_handler;
    }
    second_setup_cdev(second_devp, 0);
    return 0;

fail_handler:
    unregister_chrdev_region(devno, 1);
    return ret;
}

module_init(second_init);

static void __exit second_exit(void) {
    dev_t devno = MKDEV(second_major, 0);
    cdev_del(&second_devp->cdev);
    if(!second_class || IS_ERR(second_class)) {
        device_destroy(second_class, devno);
        class_destroy(second_class);
    }
    kfree(second_devp);
    unregister_chrdev_region(devno, 1);
}

module_exit(second_exit);

MODULE_AUTHOR("KINGE <hanlulu1998@outlook.com>");
MODULE_DESCRIPTION("A simple second module");
MODULE_LICENSE("GPL v2");









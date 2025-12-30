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


static struct platform_device* globalfifo_misc_pdev;

static int __init globalfifo_misc_pdev_init(void) {
    int ret;

    globalfifo_misc_pdev = platform_device_alloc("globalfifo_misc", -1);
    if(!globalfifo_misc_pdev) {
        ret = -ENOMEM;
    }
    ret = platform_device_add(globalfifo_misc_pdev);
    if(ret) {
        platform_device_put(globalfifo_misc_pdev);
        return ret;
    }

    return 0;

}
module_init(globalfifo_misc_pdev_init);

static void __exit globalfifo_misc_pdev_exit(void) {
    platform_device_unregister(globalfifo_misc_pdev);
}
module_exit(globalfifo_misc_pdev_exit);

MODULE_AUTHOR("KINGE <hanlulu1998@outlook.com>");
MODULE_LICENSE("GPL v2");
MODULE_DESCRIPTION("A simple globalfifo_misc_pdev driver");
MODULE_VERSION("1.0");

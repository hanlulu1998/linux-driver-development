#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/blkdev.h>
#include <linux/genhd.h>
#include <linux/vmalloc.h>
#include <linux/spinlock.h>
#include <linux/hdreg.h>
#include <linux/bio.h>
#include <linux/blk-mq.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/slab.h>

#define VM_DISK_NAME "vm_disk"
#define VM_DISK_SECTORS (1024 * 64)
#define VM_DISK_SECTOR_SIZE 512

#define VM_DISK_MAJOR 0
#define VM_DISK_PARTITIONS 1

#define NUM_DISKS 4

static int vm_disk_major = VM_DISK_MAJOR;
module_param(vm_disk_major, int, S_IRUGO);
MODULE_PARM_DESC(vm_disk_major, "Major number for vm_disk");


static struct vm_disk {
    struct gendisk* gd;
    struct blk_mq_tag_set tag_set;
    struct request_queue* queue;
    spinlock_t lock;
    int size;
    unsigned char* data;
};


static struct vm_disk* vm_disk_devp = NULL;
static struct class* vm_disk_class = NULL;

static int vm_disk_getgeo(struct block_device* bdev, struct hd_geometry* geo) {
    long size = get_capacity(bdev->bd_disk);
    geo->heads = 4;
    geo->sectors = 16;
    geo->cylinders = size / (geo->heads * geo->sectors);
    geo->start = 0;
    return 0;
}

static struct block_device_operations vm_disk_fops = {
    .owner = THIS_MODULE,
    .getgeo = vm_disk_getgeo,
};

static void vm_disk_transfer(struct vm_disk* disk, unsigned long start_sector, unsigned long num_sectors, char* buffer, int write) {
    unsigned long offset = start_sector * VM_DISK_SECTOR_SIZE;
    unsigned long nbytes = num_sectors * VM_DISK_SECTOR_SIZE;

    if((offset + nbytes) > disk->size) {
        printk(KERN_NOTICE "vm_disk: beyond-end %s\n", write ? "write" : "read");
        return;
    }

    if(write) {
        memcpy(disk->data + offset, buffer, nbytes);
    } else {
        memcpy(buffer, disk->data + offset, nbytes);
    }
}

static int vm_disk_xfer_bio(struct vm_disk* disk, struct bio* bio) {
    struct bio_vec bvec;
    struct bvec_iter iter;
    sector_t sector = bio->bi_iter.bi_sector;

    bio_for_each_segment(bvec, bio, iter) {
        char* buffer = kmap_atomic(bvec.bv_page) + bvec.bv_offset;
        unsigned long num_sectors = bvec.bv_len / VM_DISK_SECTOR_SIZE;
        vm_disk_transfer(disk, sector, num_sectors, buffer,
                         bio_data_dir(bio) == WRITE);
        sector += num_sectors;
        kunmap_atomic(buffer);
    }
    return 0;
}

static blk_status_t vm_disk_mq_rq(struct blk_mq_hw_ctx* hctx,
                                  const struct blk_mq_queue_data* bd) {
    struct request* req = bd->rq;
    struct bio* bio;

    blk_mq_start_request(req);

    bio = req->bio;
    while(bio) {
        struct vm_disk* disk = req->rq_disk->private_data;
        vm_disk_xfer_bio(disk, bio);
        bio = bio->bi_next;
    }

    blk_mq_end_request(req, BLK_STS_OK);

    return BLK_STS_OK;
}

static struct blk_mq_ops vm_disk_mq_ops = {
    .queue_rq = vm_disk_mq_rq,
};

static void setup_vm_disk(struct vm_disk* disk, int which) {
    int ret;
    memset(disk, 0, sizeof(struct vm_disk));
    disk->size = VM_DISK_SECTORS * VM_DISK_SECTOR_SIZE;
    disk->data = vmalloc(disk->size);
    if(disk->data == NULL) {
        printk(KERN_ERR "vm_disk: vmalloc failed\n");
        return;
    }

    spin_lock_init(&disk->lock);

    memset(&disk->tag_set, 0, sizeof(struct blk_mq_tag_set));
    disk->tag_set.ops = &vm_disk_mq_ops;
    disk->tag_set.nr_hw_queues = 1;
    disk->tag_set.queue_depth = 128;
    disk->tag_set.numa_node = NUMA_NO_NODE;
    disk->tag_set.flags = BLK_MQ_F_SHOULD_MERGE;
    disk->tag_set.driver_data = disk;
    disk->tag_set.cmd_size = 0;

    ret = blk_mq_alloc_tag_set(&disk->tag_set);
    if(ret) {
        printk(KERN_ERR "vm_disk: blk_mq_alloc_tag_set failed\n");
        goto out_vfree;
    }

    disk->queue = blk_mq_init_queue(&disk->tag_set);
    if(IS_ERR(disk->queue)) {
        printk(KERN_ERR "vm_disk: blk_mq_init_queue failed\n");
        ret = PTR_ERR(disk->queue);
        goto out_tag_cleanup;
    }

    blk_queue_logical_block_size(disk->queue, VM_DISK_SECTOR_SIZE);
    disk->queue->queuedata = disk;

    disk->gd = blk_alloc_disk(VM_DISK_PARTITIONS);
    if(disk->gd == NULL) {
        printk(KERN_ERR "vm_disk: alloc_disk failed\n");
        goto out_cleanup_queue;
    }

    disk->gd->major = vm_disk_major;
    disk->gd->first_minor = which * VM_DISK_PARTITIONS;
    disk->gd->minors = VM_DISK_PARTITIONS;
    disk->gd->fops = &vm_disk_fops;
    disk->gd->queue = disk->queue;
    disk->gd->private_data = disk;
    snprintf(disk->gd->disk_name, 32, "vm_disk%c", 'a' + which);
    set_capacity(disk->gd, VM_DISK_SECTORS);
    add_disk(disk->gd);

    if(vm_disk_class)
        device_create(vm_disk_class, NULL, MKDEV(disk->gd->major, disk->gd->first_minor),
                      NULL, "vm_disk%c", 'a' + which);

    return;

out_cleanup_queue:
    blk_cleanup_queue(disk->queue);
out_tag_cleanup:
    blk_mq_free_tag_set(&disk->tag_set);
out_vfree:
    if(disk->data != NULL) {
        vfree(disk->data);
        disk->data = NULL;
    }
}


static int __init vm_disk_init(void) {
    int i;

    int ret = -ENOMEM;

    vm_disk_major = register_blkdev(vm_disk_major, VM_DISK_NAME);
    if(vm_disk_major < 0) {
        printk(KERN_ERR "vm_disk: unable to get major number\n");
        return -EBUSY;
    }

    vm_disk_class = class_create(THIS_MODULE, VM_DISK_NAME);
    if(IS_ERR(vm_disk_class)) {
        ret = PTR_ERR(vm_disk_class);
        goto out_unregister;
    }

    vm_disk_devp = kmalloc(NUM_DISKS * sizeof(struct vm_disk), GFP_KERNEL);

    if(vm_disk_devp == NULL) {
        goto out_class_destroy;
    }

    for(i = 0; i < NUM_DISKS; ++i) {
        // 第一个内存设备已经被占用
        setup_vm_disk(vm_disk_devp + i, i + 1);
    }

    printk(KERN_INFO "vm_disk: %d virtual disks initialized\n", NUM_DISKS);

    return 0;
out_class_destroy:
    class_destroy(vm_disk_class);

out_unregister:
    unregister_blkdev(vm_disk_major, VM_DISK_NAME);
    return ret;
}
module_init(vm_disk_init);


static void __exit vm_disk_exit(void) {
    int i;
    struct vm_disk* disk;
    for(i = 0; i < NUM_DISKS; ++i) {
        disk = &vm_disk_devp[i];
        device_destroy(vm_disk_class, MKDEV(disk->gd->major, disk->gd->first_minor));
        del_gendisk(disk->gd);
        put_disk(disk->gd);
        blk_cleanup_queue(disk->queue);
        blk_mq_free_tag_set(&disk->tag_set);
        vfree(disk->data);
    }
    kfree(vm_disk_devp);
    class_destroy(vm_disk_class);
    unregister_blkdev(vm_disk_major, VM_DISK_NAME);
    printk(KERN_INFO "vm_disk: module unloaded\n");
}
module_exit(vm_disk_exit);
MODULE_AUTHOR("KINGE <hanlulu1998@outlook.com>");
MODULE_LICENSE("GPL v2");
MODULE_DESCRIPTION("A simple vm_disk driver");
MODULE_VERSION("1.0");


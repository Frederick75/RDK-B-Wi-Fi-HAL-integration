// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/miscdevice.h>
#include <linux/fs.h>
#include <linux/mm.h>
#include <linux/poll.h>
#include <linux/uaccess.h>
#include <linux/slab.h>
#include <linux/mutex.h>
#include <linux/wait.h>
#include <linux/dma-mapping.h>
#include <linux/errno.h>
#include <linux/sched/signal.h>

#include "../include/rdkb_wza_uapi.h"

/*
 * rdkb_wza: Zero-copy mmap rings for RDK-B Wi-Fi HAL fast-path telemetry/offload.
 *
 * This module intentionally avoids vendor-specific Wi-Fi control plane logic.
 * Wi-Fi control (hostapd/nl80211/TR-181) should remain in userspace.
 *
 * This provides:
 *  - dma_alloc_coherent() shared region mmap()'d into userspace
 *  - TX ring: userspace -> kernel (commands)
 *  - RX ring: kernel -> userspace (events)
 *  - payload pool: shared buffers referenced by offset/length
 *  - poll()/epoll() support for RX readiness
 *
 * "Hardware acceleration" hook:
 *  - RBZ_OP_ACCEL_AEAD_AES_GCM is implemented as a SAFE STUB (memcpy in->out).
 *    Replace with Linux Crypto API or vendor HW engine as needed.
 */

struct rbz_ctx {
    struct mutex lock;

    void *shm_cpu;
    dma_addr_t shm_dma;
    size_t shm_bytes;

    struct rbz_shm_header *hdr;
    u8 *tx_ring;
    u8 *rx_ring;
    u8 *payload;

    u32 tx_size, rx_size, payload_size;

    wait_queue_head_t rx_wq;
    bool configured;
};

static struct rbz_ctx *g_ctx;

static inline u32 ring_free(u32 head, u32 tail, u32 size)
{
    if (head >= tail) return (size - (head - tail) - 1);
    return (tail - head - 1);
}

static inline u32 ring_used(u32 head, u32 tail, u32 size)
{
    if (head >= tail) return (head - tail);
    return (size - (tail - head));
}

static void ring_read_bytes(const u8 *ring, u32 size, u32 *tail_io, void *dst, u32 n)
{
    u32 tail = *tail_io;
    if (tail + n <= size) {
        memcpy(dst, ring + tail, n);
        tail += n;
        if (tail == size) tail = 0;
    } else {
        u32 first = size - tail;
        memcpy(dst, ring + tail, first);
        memcpy((u8 *)dst + first, ring, n - first);
        tail = n - first;
    }
    *tail_io = tail;
}

static void ring_write_bytes(u8 *ring, u32 size, u32 *head_io, const void *src, u32 n)
{
    u32 head = *head_io;
    if (head + n <= size) {
        memcpy(ring + head, src, n);
        head += n;
        if (head == size) head = 0;
    } else {
        u32 first = size - head;
        memcpy(ring + head, src, first);
        memcpy(ring, (const u8 *)src + first, n - first);
        head = n - first;
    }
    *head_io = head;
}

static bool slice_valid(struct rbz_ctx *ctx, struct rbz_slice s)
{
    /* allow {0,0} */
    if (s.len == 0) return true;
    if (s.off >= ctx->payload_size) return false;
    if (s.len > ctx->payload_size) return false;
    if (s.off + s.len > ctx->payload_size) return false;
    return true;
}

static int rbz_push_event(struct rbz_ctx *ctx, u32 ev_type, u64 cookie, const void *payload, u32 payload_len)
{
    struct rbz_record_hdr h = {
        .type = ev_type,
        .len = payload_len,
        .cookie = cookie
    };

    u32 head = READ_ONCE(ctx->hdr->rx_head);
    u32 tail = READ_ONCE(ctx->hdr->rx_tail);
    u32 need = sizeof(h) + payload_len;

    if (ring_free(head, tail, ctx->rx_size) < need)
        return -ENOSPC;

    ring_write_bytes(ctx->rx_ring, ctx->rx_size, &head, &h, sizeof(h));
    if (payload_len)
        ring_write_bytes(ctx->rx_ring, ctx->rx_size, &head, payload, payload_len);

    WRITE_ONCE(ctx->hdr->rx_head, head);
    wake_up_interruptible(&ctx->rx_wq);
    return 0;
}

static int rbz_handle_aead_gcm_stub(struct rbz_ctx *ctx, u64 cookie, const struct rbz_cmd_aead_gcm *cmd)
{
    /* SAFE STUB:
     * - validates slices
     * - memcpy(in -> out) for min(len)
     * - writes a short completion msg
     * Replace with crypto_aead / vendor HW.
     */
    if (!slice_valid(ctx, cmd->in) || !slice_valid(ctx, cmd->out))
        return rbz_push_event(ctx, RBZ_EV_ERROR, cookie, "BAD_SLICE", 9);

    if (cmd->in.len > cmd->out.len)
        return rbz_push_event(ctx, RBZ_EV_ERROR, cookie, "OUT_TOO_SMALL", 13);

    if (cmd->in.len) {
        u8 *in = ctx->payload + cmd->in.off;
        u8 *out = ctx->payload + cmd->out.off;
        memmove(out, in, cmd->in.len);
    }

    return rbz_push_event(ctx, RBZ_EV_ACCEL_DONE, cookie, "STUB_OK", 7);
}

static void rbz_process_tx(struct rbz_ctx *ctx)
{
    u32 head = READ_ONCE(ctx->hdr->tx_head);
    u32 tail = READ_ONCE(ctx->hdr->tx_tail);

    while (ring_used(head, tail, ctx->tx_size) >= sizeof(struct rbz_record_hdr)) {
        struct rbz_record_hdr rh;
        u32 t = tail;

        ring_read_bytes(ctx->tx_ring, ctx->tx_size, &t, &rh, sizeof(rh));

        if (ring_used(head, tail, ctx->tx_size) < (sizeof(rh) + rh.len))
            break; /* incomplete */

        /* Read body into stack if small; for larger, read in chunks (metadata only). */
        if (rh.len > 4096) {
            /* avoid big stack usage; just skip and error */
            /* advance tail by reading to dummy buffer */
            u32 remaining = rh.len;
            u8 dummy[64];
            while (remaining) {
                u32 chunk = remaining > sizeof(dummy) ? sizeof(dummy) : remaining;
                ring_read_bytes(ctx->tx_ring, ctx->tx_size, &t, dummy, chunk);
                remaining -= chunk;
            }
            tail = t;
            WRITE_ONCE(ctx->hdr->tx_tail, tail);
            rbz_push_event(ctx, RBZ_EV_ERROR, rh.cookie, "BODY_TOO_BIG", 12);
            head = READ_ONCE(ctx->hdr->tx_head);
            continue;
        }

        u8 body[4096];
        if (rh.len)
            ring_read_bytes(ctx->tx_ring, ctx->tx_size, &t, body, rh.len);

        tail = t;
        WRITE_ONCE(ctx->hdr->tx_tail, tail);

        switch (rh.type) {
        case RBZ_OP_NOP:
            rbz_push_event(ctx, RBZ_EV_ACK, rh.cookie, NULL, 0);
            break;

        case RBZ_OP_PUSH_TELEMETRY: {
            if (rh.len != sizeof(struct rbz_cmd_push_telemetry)) {
                rbz_push_event(ctx, RBZ_EV_ERROR, rh.cookie, "BAD_LEN", 7);
                break;
            }
            const struct rbz_cmd_push_telemetry *cmd = (const void *)body;
            if (!slice_valid(ctx, cmd->json_blob)) {
                rbz_push_event(ctx, RBZ_EV_ERROR, rh.cookie, "BAD_SLICE", 9);
                break;
            }
            /* In a real driver, you might aggregate/publish telemetry to kernel tracepoints, netlink, etc. */
            rbz_push_event(ctx, RBZ_EV_TELEM_READY, rh.cookie, "TELEM_OK", 8);
            break;
        }

        case RBZ_OP_NOTIFY_STATUS: {
            if (rh.len != sizeof(struct rbz_cmd_notify_status)) {
                rbz_push_event(ctx, RBZ_EV_ERROR, rh.cookie, "BAD_LEN", 7);
                break;
            }
            const struct rbz_cmd_notify_status *cmd = (const void *)body;
            if (!slice_valid(ctx, cmd->msg_blob)) {
                rbz_push_event(ctx, RBZ_EV_ERROR, rh.cookie, "BAD_SLICE", 9);
                break;
            }
            rbz_push_event(ctx, RBZ_EV_ACK, rh.cookie, "STATUS_OK", 9);
            break;
        }

        case RBZ_OP_ACCEL_AEAD_AES_GCM: {
            if (rh.len != sizeof(struct rbz_cmd_aead_gcm)) {
                rbz_push_event(ctx, RBZ_EV_ERROR, rh.cookie, "BAD_LEN", 7);
                break;
            }
            rbz_handle_aead_gcm_stub(ctx, rh.cookie, (const void *)body);
            break;
        }

        default:
            rbz_push_event(ctx, RBZ_EV_ERROR, rh.cookie, "BAD_OP", 6);
            break;
        }

        head = READ_ONCE(ctx->hdr->tx_head);
    }
}

static int rbz_alloc_shm(struct rbz_ctx *ctx, u32 tx, u32 rx, u32 payload)
{
    size_t hdr_sz = sizeof(struct rbz_shm_header);
    size_t total = PAGE_ALIGN(hdr_sz + tx + rx + payload);

    ctx->shm_cpu = dma_alloc_coherent(NULL, total, &ctx->shm_dma, GFP_KERNEL);
    if (!ctx->shm_cpu)
        return -ENOMEM;

    ctx->shm_bytes = total;

    ctx->hdr = (struct rbz_shm_header *)ctx->shm_cpu;
    memset(ctx->hdr, 0, sizeof(*ctx->hdr));
    ctx->hdr->magic = RDKB_WZA_MAGIC;
    ctx->hdr->version = 1;

    ctx->hdr->tx_off = hdr_sz;
    ctx->hdr->tx_size = tx;
    ctx->hdr->rx_off = hdr_sz + tx;
    ctx->hdr->rx_size = rx;
    ctx->hdr->payload_off = hdr_sz + tx + rx;
    ctx->hdr->payload_size = payload;

    ctx->tx_ring = (u8 *)ctx->shm_cpu + ctx->hdr->tx_off;
    ctx->rx_ring = (u8 *)ctx->shm_cpu + ctx->hdr->rx_off;
    ctx->payload = (u8 *)ctx->shm_cpu + ctx->hdr->payload_off;

    ctx->tx_size = tx;
    ctx->rx_size = rx;
    ctx->payload_size = payload;

    ctx->configured = true;
    return 0;
}

static void rbz_free_shm(struct rbz_ctx *ctx)
{
    if (ctx->shm_cpu) {
        dma_free_coherent(NULL, ctx->shm_bytes, ctx->shm_cpu, ctx->shm_dma);
        ctx->shm_cpu = NULL;
    }
    ctx->configured = false;
}

static int rbz_open(struct inode *inode, struct file *file)
{
    file->private_data = g_ctx;
    return 0;
}

static long rbz_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
    struct rbz_ctx *ctx = file->private_data;

    if (_IOC_TYPE(cmd) != RBZ_IOC_MAGIC)
        return -ENOTTY;

    mutex_lock(&ctx->lock);

    switch (cmd) {
    case RBZ_IOCTL_CONFIG: {
        struct rbz_ioctl_config cfg;
        int rc;

        if (copy_from_user(&cfg, (void __user *)arg, sizeof(cfg))) {
            mutex_unlock(&ctx->lock);
            return -EFAULT;
        }

        if (cfg.tx_ring_size < 4096 || cfg.rx_ring_size < 4096 || cfg.payload_pool_size < 4096) {
            mutex_unlock(&ctx->lock);
            return -EINVAL;
        }
        if (cfg.tx_ring_size > (1u<<20) || cfg.rx_ring_size > (1u<<20) || cfg.payload_pool_size > (16u<<20)) {
            mutex_unlock(&ctx->lock);
            return -EINVAL;
        }

        if (ctx->configured)
            rbz_free_shm(ctx);

        rc = rbz_alloc_shm(ctx, cfg.tx_ring_size, cfg.rx_ring_size, cfg.payload_pool_size);
        mutex_unlock(&ctx->lock);
        return rc;
    }

    case RBZ_IOCTL_GETSZ: {
        __u64 sz = ctx->shm_bytes;
        mutex_unlock(&ctx->lock);
        if (copy_to_user((void __user *)arg, &sz, sizeof(sz)))
            return -EFAULT;
        return 0;
    }

    case RBZ_IOCTL_KICK:
        if (ctx->configured)
            rbz_process_tx(ctx);
        mutex_unlock(&ctx->lock);
        return 0;

    default:
        mutex_unlock(&ctx->lock);
        return -ENOTTY;
    }
}

static __poll_t rbz_poll(struct file *file, poll_table *wait)
{
    struct rbz_ctx *ctx = file->private_data;
    __poll_t mask = 0;

    poll_wait(file, &ctx->rx_wq, wait);

    if (!ctx->configured)
        return EPOLLERR;

    if (ring_used(READ_ONCE(ctx->hdr->rx_head), READ_ONCE(ctx->hdr->rx_tail), ctx->rx_size) > 0)
        mask |= EPOLLIN | EPOLLRDNORM;

    return mask;
}

static int rbz_mmap(struct file *file, struct vm_area_struct *vma)
{
    struct rbz_ctx *ctx = file->private_data;
    size_t len = vma->vm_end - vma->vm_start;

    if (!ctx->configured)
        return -EINVAL;
    if (len > ctx->shm_bytes)
        return -EINVAL;

    return dma_mmap_coherent(NULL, vma, ctx->shm_cpu, ctx->shm_dma, ctx->shm_bytes);
}

static int rbz_release(struct inode *inode, struct file *file)
{
    return 0;
}

static const struct file_operations rbz_fops = {
    .owner          = THIS_MODULE,
    .open           = rbz_open,
    .release        = rbz_release,
    .unlocked_ioctl = rbz_ioctl,
    .poll           = rbz_poll,
    .mmap           = rbz_mmap,
    .llseek         = no_llseek,
};

static struct miscdevice rbz_miscdev = {
    .minor = MISC_DYNAMIC_MINOR,
    .name  = RDKB_WZA_DEV_NAME,
    .fops  = &rbz_fops,
    .mode  = 0660,
};

static int __init rbz_init(void)
{
    int rc;

    g_ctx = kzalloc(sizeof(*g_ctx), GFP_KERNEL);
    if (!g_ctx)
        return -ENOMEM;

    mutex_init(&g_ctx->lock);
    init_waitqueue_head(&g_ctx->rx_wq);

    rc = misc_register(&rbz_miscdev);
    if (rc) {
        kfree(g_ctx);
        g_ctx = NULL;
        return rc;
    }

    pr_info("rdkb_wza: loaded /dev/%s\n", RDKB_WZA_DEV_NAME);
    return 0;
}

static void __exit rbz_exit(void)
{
    if (g_ctx) {
        mutex_lock(&g_ctx->lock);
        rbz_free_shm(g_ctx);
        mutex_unlock(&g_ctx->lock);
    }
    misc_deregister(&rbz_miscdev);
    kfree(g_ctx);
    g_ctx = NULL;
    pr_info("rdkb_wza: unloaded\n");
}

module_init(rbz_init);
module_exit(rbz_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("RDK-B HAL template");
MODULE_DESCRIPTION("RDK-B Wi-Fi HAL zero-copy mmap rings + accel hook (stub)");

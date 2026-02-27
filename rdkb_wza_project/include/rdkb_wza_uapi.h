#pragma once
#include <linux/ioctl.h>
#include <linux/types.h>

#define RDKB_WZA_DEV_NAME "rdkb_wza"
#define RDKB_WZA_MAGIC 0x315A4252u /* 'RBZ1' little-endian */

enum rbz_opcode : __u32 {
    RBZ_OP_NOP = 0,

    /* Userspace -> kernel fast path messages */
    RBZ_OP_NOTIFY_STATUS   = 10,   /* status blob in payload */
    RBZ_OP_PUSH_TELEMETRY  = 11,   /* telemetry blob in payload */

    /* Accel requests (kernel may use HW/crypto; template uses stub) */
    RBZ_OP_ACCEL_AEAD_AES_GCM = 100,

    RBZ_OP_VENDOR = 0x80000000
};

enum rbz_event_type : __u32 {
    RBZ_EV_ACK         = 1,
    RBZ_EV_ERROR       = 2,
    RBZ_EV_ACCEL_DONE  = 1000,
    RBZ_EV_TELEM_READY = 1100
};

struct rbz_record_hdr {
    __u32 type;    /* opcode for TX, event_type for RX */
    __u32 len;     /* bytes following this header */
    __u64 cookie;  /* correlation id */
} __attribute__((packed));

struct rbz_shm_header {
    __u32 magic;
    __u32 version;

    __u32 tx_off, tx_size;
    __u32 rx_off, rx_size;
    __u32 payload_off, payload_size;

    volatile __u32 tx_head, tx_tail;
    volatile __u32 rx_head, rx_tail;

    __u32 features;
    __u32 reserved;
} __attribute__((packed));

/* Slice into payload pool (offset relative to payload_off) */
struct rbz_slice {
    __u32 off;
    __u32 len;
} __attribute__((packed));

/* Telemetry: payload contains a JSON blob (TR-181 friendly) */
struct rbz_cmd_push_telemetry {
    __u32 radio_index;
    __u32 reserved;
    struct rbz_slice json_blob;
} __attribute__((packed));

/* Status: payload contains a short JSON/protobuf blob */
struct rbz_cmd_notify_status {
    __u32 component;   /* e.g., 1=hostapd, 2=nl80211, 3=driver */
    __u32 severity;    /* 0=info,1=warn,2=error */
    struct rbz_slice msg_blob;
} __attribute__((packed));

/* Example "accel" request operating fully on shared payload slices */
struct rbz_cmd_aead_gcm {
    struct rbz_slice key;
    struct rbz_slice iv;
    struct rbz_slice aad;
    struct rbz_slice in;
    struct rbz_slice out;
    __u32 encrypt;   /* 1=enc, 0=dec */
    __u32 tag_len;
} __attribute__((packed));

struct rbz_ioctl_config {
    __u32 tx_ring_size;
    __u32 rx_ring_size;
    __u32 payload_pool_size;
};

#define RBZ_IOC_MAGIC 0xBC
#define RBZ_IOCTL_CONFIG _IOW(RBZ_IOC_MAGIC, 1, struct rbz_ioctl_config)
#define RBZ_IOCTL_GETSZ  _IOR(RBZ_IOC_MAGIC, 2, __u64)
#define RBZ_IOCTL_KICK   _IO(RBZ_IOC_MAGIC, 3)

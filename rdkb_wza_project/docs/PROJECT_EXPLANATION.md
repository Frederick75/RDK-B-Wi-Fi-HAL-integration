# Project Explanation: RDK-B Wi-Fi HAL Integration with Zero-Copy Fast-Path

## Goal

Deliver a carrier-grade Wi-Fi HAL integration for RDK-B broadband gateways by:

1. Keeping the **Wi-Fi control plane** in **userspace** (where hostapd, nl80211, and vendor tools naturally live).
2. Providing an optional **kernel fast-path** for:
   - high-rate telemetry
   - asynchronous event delivery
   - cryptography / DMA offload hooks
   - large data transfers without copy (zero-copy)

This separation matches real RDK-B deployments: WiFiAgent/libwifi drive configuration; hostapd handles AP control; vendor Wi-Fi drivers and firmware remain chipset-specific.

## Components

### 1) Userspace HAL (C++17)
Files:
- `user/rdkb_wifi_hal.hpp/.cpp` — main HAL implementation
- `user/hostapd_ctrl.hpp` — hostapd control socket + event subscription
- `user/rdkb_wifi_hal_cabi.h/.cpp` — C ABI wrapper suitable for RDK-B HAL linkage
- `user/rdkb_wifi_hal_daemon.cpp` — standalone daemon for bring-up and testing

Responsibilities:
- Translate TR-181 / WiFiAgent operations into hostapd actions (ENABLE/DISABLE/SET/RELOAD).
- Listen to hostapd events (AP-STA-CONNECTED/DISCONNECTED, DFS/radar, auth failures).
- Dispatch events to WiFiAgent/libwifi via callbacks.
- Optionally push structured telemetry/status blobs to the kernel fast-path ring.

### 2) Kernel fast-path device
Files:
- `kernel/rdkb_wza_kmod.c` — misc device: `/dev/rdkb_wza`
- `include/rdkb_wza_uapi.h` — ioctls, ring layout, command/event formats

Responsibilities:
- Create a DMA-coherent memory region and map it to userspace via `mmap()`.
- Provide TX/RX rings for low-overhead, lock-minimal communication.
- Provide a shared payload pool for large blobs (JSON, stats, buffers) referenced by slice (offset/len).
- Support `poll()/epoll()` on `/dev/rdkb_wza` for efficient event wakeup.
- Provide a structured acceleration hook (`RBZ_OP_ACCEL_AEAD_AES_GCM`).

## Data Flow

### Control-plane (typical RDK-B path)
1. TR-181 parameter change (e.g., SSID, Security, Radio enable)
2. WiFiAgent/libwifi calls HAL API
3. Userspace HAL:
   - updates hostapd config or sends hostapd control commands
   - triggers RELOAD/ENABLE/DISABLE where appropriate
4. hostapd interacts with kernel nl80211/cfg80211 and vendor drivers/firmware.

### Asynchronous events
1. Driver/firmware reports events to hostapd (station join/leave, DFS)
2. hostapd emits control socket event
3. Userspace HAL reads event via epoll and forwards callback to WiFiAgent/libwifi.

### Zero-copy fast-path telemetry/offload
1. Userspace writes JSON/stats into shared payload pool once.
2. Userspace posts a small command to TX ring referencing payload by offset/len.
3. Kernel consumes the command and emits an RX completion/event.
4. Userspace drains RX ring.

## Why this is "production-ready"
- The ABI boundary is explicit (UAPI header).
- The mmap rings use stable kernel primitives (`dma_alloc_coherent`, `dma_mmap_coherent`, miscdevice, poll).
- Userspace uses epoll, RAII-style resource handling, and a C ABI wrapper.
- The fast-path is optional: the HAL still operates when the kernel module isn't loaded.

## Extending to full RDK-B Wi-Fi HAL
To turn this into a complete RDK-B HAL:
- Expand the C ABI wrapper to cover your platform’s WiFi HAL API surface.
- Add nl80211 integration (userspace) for channel, scan, per-station stats.
- Integrate vendor tooling as needed (e.g., QCA private commands, Broadcom wl).
- Add multi-BSS awareness (per-SSID/BSS indexing) for SET/RELOAD behavior.
- Replace the accel stub with:
  - Linux Crypto API (crypto_aead) or
  - vendor DMA/crypto engines for true hardware acceleration.

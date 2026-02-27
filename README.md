# RDK-B Wi-Fi HAL: Zero-Copy Fast-Path + Userspace Control Plane (Template)

This repo is a **production-grade starting point** for an RDK-B broadband gateway Wi-Fi HAL integration.

It follows a pragmatic architecture used in real gateways:

- **Userspace HAL (C++17)** for Wi-Fi control-plane:
  - `hostapd` control socket integration (`ATTACH` events, `SET/RELOAD/ENABLE/DISABLE`)
  - thread-safe API surface
  - async event dispatch suitable for `WiFiAgent` / `libwifi`
  - TR-181 friendly telemetry/status generation

- **Kernel module** for a **zero-copy fast-path channel**:
  - DMA-coherent shared memory mapped with `mmap()` into userspace
  - TX/RX rings + payload pool (offset/length slices)
  - `poll()`/`epoll()` support to signal RX readiness
  - "Hardware acceleration" hook (template uses a safe stub; replace with Crypto API/vendor HW)

## Contents

- `include/rdkb_wza_uapi.h` — shared UAPI (ioctls, rings, command/event formats)
- `kernel/rdkb_wza_kmod.c` — misc device `/dev/rdkb_wza`
- `user/` — C++17 userspace HAL + C ABI wrapper + daemon
- `systemd/rdkb-wifi-hal.service` — service unit template
- `docs/PROJECT_EXPLANATION.md` — architecture and mapping to RDK-B
- `docs/BUILD_DEPLOY.md` — build & deployment instructions

> IMPORTANT: This template does **not** implement cfg80211/nl80211 radio control in kernel.
> In RDK-B systems, control-plane stays in userspace and is integrated via hostapd/nl80211 and vendor tools.

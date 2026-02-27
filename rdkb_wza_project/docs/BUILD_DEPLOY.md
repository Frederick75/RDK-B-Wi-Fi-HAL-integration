# Build & Deploy Instructions (Linux)

These steps assume an embedded Linux dev environment (or Ubuntu/Debian) with:
- kernel headers installed
- build-essential / make / gcc
- cmake + g++

## 1) Build and install the kernel module

```bash
cd kernel
make
sudo insmod rdkb_wza_kmod.ko
ls -l /dev/rdkb_wza
```

Unload:
```bash
sudo rmmod rdkb_wza_kmod
```

### Permissions

The module creates `/dev/rdkb_wza` with mode `0660`.
Add your user to a group with access (or adjust udev rules).

Example quick test:
```bash
sudo chmod 666 /dev/rdkb_wza
```

## 2) Build userspace HAL + daemon

```bash
cd user
cmake -S . -B build
cmake --build build -j
```

Binary output:
- `user/build/rdkb_wifi_hal_daemon`

Install:
```bash
sudo install -m 0755 user/build/rdkb_wifi_hal_daemon /usr/local/bin/
```

## 3) Configure hostapd control sockets

This daemon expects hostapd control sockets like:
- `/var/run/hostapd/wlan0`
- `/var/run/hostapd/wlan1` (optional)

Make sure hostapd is configured with:
- `ctrl_interface=/var/run/hostapd`
- correct permissions for the daemon user/group

On RDK-B, the control interface path can differ; update:
- `user/rdkb_wifi_hal_cabi.cpp` (default radio config)
or create your own config loader.

## 4) Run the daemon manually

```bash
sudo /usr/local/bin/rdkb_wifi_hal_daemon
```

You should see printed events when clients connect/disconnect and periodic telemetry messages.

## 5) Run as a systemd service

Copy unit:
```bash
sudo install -m 0644 systemd/rdkb-wifi-hal.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now rdkb-wifi-hal.service
sudo systemctl status rdkb-wifi-hal.service
```

## 6) Integrating with WiFiAgent / libwifi (RDK-B)

This template exposes a C ABI wrapper:
- `user/rdkb_wifi_hal_cabi.h`
- `user/rdkb_wifi_hal_cabi.cpp`

In a real RDK-B build:
- compile/link the wrapper as your Wi-Fi HAL library
- export the required RDK-B HAL symbols (extend from the examples provided)
- wire callbacks to WiFiAgent event handlers
- map TR-181 set/get operations to hostapd/nl80211/vendor control utilities

## 7) Notes on zero-copy and hardware acceleration

### Zero-copy path
- userspace writes command metadata into TX ring
- large blobs are written once into shared `payload_pool`
- kernel reads slices (offset/len) directly from the shared pool
- kernel writes events into RX ring; userspace consumes with epoll/poll

### Hardware acceleration
The kernel implements `RBZ_OP_ACCEL_AEAD_AES_GCM` as a **safe stub (memcpy)**.

To implement real acceleration:
- Use Linux Crypto API (`crypto_aead`) for AES-GCM and allow hardware-backed drivers to offload.
- Or integrate SoC/vendor engines by programming their DMA queues and doorbells, operating directly on the shared payload buffers.

Search for `rbz_handle_aead_gcm_stub()` in `kernel/rdkb_wza_kmod.c`.

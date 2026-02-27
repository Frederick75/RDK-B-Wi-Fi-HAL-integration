#pragma once
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>
#include <functional>

#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

extern "C" {
#include "../include/rdkb_wza_uapi.h"
}

class RbzDevice {
public:
    struct Slice { uint32_t off; uint32_t len; };

    void open_and_configure(const std::string& dev, uint32_t tx, uint32_t rx, uint32_t payload) {
        fd_ = ::open(dev.c_str(), O_RDWR | O_CLOEXEC);
        if (fd_ < 0) throw std::runtime_error("open failed: " + dev);

        rbz_ioctl_config cfg{tx, rx, payload};
        if (::ioctl(fd_, RBZ_IOCTL_CONFIG, &cfg) != 0)
            throw std::runtime_error("RBZ_IOCTL_CONFIG failed");

        uint64_t sz = 0;
        if (::ioctl(fd_, RBZ_IOCTL_GETSZ, &sz) != 0)
            throw std::runtime_error("RBZ_IOCTL_GETSZ failed");

        map_size_ = (size_t)sz;
        map_ = ::mmap(nullptr, map_size_, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
        if (map_ == MAP_FAILED) { map_ = nullptr; throw std::runtime_error("mmap failed"); }

        hdr_ = (rbz_shm_header*)map_;
        if (hdr_->magic != RDKB_WZA_MAGIC || hdr_->version != 1)
            throw std::runtime_error("bad shm header");

        tx_ = (uint8_t*)map_ + hdr_->tx_off;
        rx_ = (uint8_t*)map_ + hdr_->rx_off;
        payload_ = (uint8_t*)map_ + hdr_->payload_off;

        payload_head_ = 0;
    }

    ~RbzDevice() {
        if (map_) ::munmap(map_, map_size_);
        if (fd_ >= 0) ::close(fd_);
    }

    int fd() const { return fd_; }

    Slice payload_write(const void* data, uint32_t len) {
        if (!hdr_) throw std::runtime_error("device not configured");
        if (len == 0) return {0, 0};
        if (len > hdr_->payload_size) throw std::runtime_error("payload too big");

        // Simple bump allocator with wrap.
        // Production enhancement: free-list, per-thread arenas, or fixed slots.
        if (payload_head_ + len > hdr_->payload_size) payload_head_ = 0;

        std::memcpy(payload_ + payload_head_, data, len);
        Slice s{payload_head_, len};
        payload_head_ += len;
        return s;
    }

    void send(uint32_t opcode, uint64_t cookie, const void* body, uint32_t body_len) {
        rbz_record_hdr rh{opcode, body_len, cookie};

        uint32_t head = hdr_->tx_head;
        uint32_t tail = hdr_->tx_tail;
        uint32_t size = hdr_->tx_size;

        uint32_t need = (uint32_t)(sizeof(rh) + body_len);
        if (ring_free(head, tail, size) < need)
            throw std::runtime_error("tx ring full");

        ring_write(tx_, size, head, &rh, sizeof(rh));
        if (body_len) ring_write(tx_, size, head, body, body_len);
        hdr_->tx_head = head;

        if (::ioctl(fd_, RBZ_IOCTL_KICK) != 0)
            throw std::runtime_error("RBZ_IOCTL_KICK failed");
    }

    void drain_events(const std::function<void(const rbz_record_hdr&, const std::vector<uint8_t>&)>& cb) {
        if (!hdr_) return;

        while (true) {
            uint32_t head = hdr_->rx_head;
            uint32_t tail = hdr_->rx_tail;
            uint32_t size = hdr_->rx_size;

            if (ring_used(head, tail, size) < sizeof(rbz_record_hdr)) break;

            uint32_t t = tail;
            rbz_record_hdr h{};
            ring_read(rx_, size, t, &h, sizeof(h));
            if (ring_used(head, tail, size) < sizeof(rbz_record_hdr) + h.len) break;

            std::vector<uint8_t> body(h.len);
            if (h.len) ring_read(rx_, size, t, body.data(), h.len);
            hdr_->rx_tail = t;

            cb(h, body);
        }
    }

private:
    static uint32_t ring_free(uint32_t head, uint32_t tail, uint32_t size) {
        if (head >= tail) return (size - (head - tail) - 1);
        return (tail - head - 1);
    }
    static uint32_t ring_used(uint32_t head, uint32_t tail, uint32_t size) {
        if (head >= tail) return (head - tail);
        return (size - (tail - head));
    }
    static void ring_write(uint8_t* ring, uint32_t size, uint32_t& head, const void* src, uint32_t n) {
        uint32_t h = head;
        if (h + n <= size) {
            std::memcpy(ring + h, src, n);
            h += n; if (h == size) h = 0;
        } else {
            uint32_t first = size - h;
            std::memcpy(ring + h, src, first);
            std::memcpy(ring, (const uint8_t*)src + first, n - first);
            h = n - first;
        }
        head = h;
    }
    static void ring_read(const uint8_t* ring, uint32_t size, uint32_t& tail, void* dst, uint32_t n) {
        uint32_t t = tail;
        if (t + n <= size) {
            std::memcpy(dst, ring + t, n);
            t += n; if (t == size) t = 0;
        } else {
            uint32_t first = size - t;
            std::memcpy(dst, ring + t, first);
            std::memcpy((uint8_t*)dst + first, ring, n - first);
            t = n - first;
        }
        tail = t;
    }

private:
    int fd_{-1};
    void* map_{nullptr};
    size_t map_size_{0};

    rbz_shm_header* hdr_{nullptr};
    uint8_t* tx_{nullptr};
    uint8_t* rx_{nullptr};
    uint8_t* payload_{nullptr};

    uint32_t payload_head_{0};
};

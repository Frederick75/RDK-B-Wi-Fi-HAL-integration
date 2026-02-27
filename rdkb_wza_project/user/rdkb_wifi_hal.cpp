#include "rdkb_wifi_hal.hpp"
#include "hostapd_ctrl.hpp"
#include "rbz_device.hpp"

#include <atomic>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <stdexcept>

#include <sys/epoll.h>
#include <unistd.h>

extern "C" {
#include "../include/rdkb_wza_uapi.h"
}

struct RdkbWifiHal::Impl {
    explicit Impl(std::vector<RadioConfig> radios) : radios(std::move(radios)) {}

    std::vector<RadioConfig> radios;

    std::atomic<bool> running{false};
    int ep{-1};
    std::thread loop_th;

    std::mutex cb_mtx;
    HalEventCb cb;

    std::unordered_map<int, std::unique_ptr<HostapdCtrl>> hostapd_by_fd;
    std::unordered_map<int, int> fd_to_radio;

    RbzDevice rbz;
    std::atomic<uint64_t> next_cookie{1};

    HostapdCtrl* ctrl_for_radio(int radio) {
        for (auto& kv : hostapd_by_fd) {
            int fd = kv.first;
            if (fd_to_radio[fd] == radio) return kv.second.get();
        }
        return nullptr;
    }

    void emit(int radio, HalEventType t, const std::string& payload) {
        HalEventCb f;
        {
            std::lock_guard<std::mutex> g(cb_mtx);
            f = cb;
        }
        if (f) f(radio, t, payload);
    }

    void add_fd(int fd) {
        epoll_event ev{};
        ev.events = EPOLLIN;
        ev.data.fd = fd;
        if (epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev) != 0)
            throw std::runtime_error("epoll_ctl add failed");
    }

    void handle_hostapd_event(int radio, const std::string& msg) {
        if (msg.find("AP-STA-CONNECTED") != std::string::npos) {
            emit(radio, HalEventType::STA_CONNECTED, msg);
        } else if (msg.find("AP-STA-DISCONNECTED") != std::string::npos) {
            emit(radio, HalEventType::STA_DISCONNECTED, msg);
        } else if (msg.find("WPA:") != std::string::npos && (msg.find("fail") != std::string::npos || msg.find("FAIL") != std::string::npos)) {
            emit(radio, HalEventType::WPA_AUTH_FAIL, msg);
        } else if (msg.find("DFS") != std::string::npos || msg.find("RADAR") != std::string::npos) {
            emit(radio, HalEventType::DFS_RADAR, msg);
        } else {
            emit(radio, HalEventType::UNKNOWN, msg);
        }
    }

    void loop() {
        epoll_event evs[16];

        while (running.load()) {
            int n = epoll_wait(ep, evs, 16, 250);
            if (n < 0) continue;

            for (int i = 0; i < n; ++i) {
                int fd = evs[i].data.fd;

                auto it = hostapd_by_fd.find(fd);
                if (it != hostapd_by_fd.end()) {
                    std::string msg;
                    while (it->second->try_read_event(msg)) {
                        handle_hostapd_event(fd_to_radio[fd], msg);
                    }
                }
            }

            // Drain kernel events (ACKs/telemetry/accel completion)
            rbz.drain_events([&](const rbz_record_hdr& h, const std::vector<uint8_t>& body){
                (void)h;
                (void)body;
                // In production: forward these to your telemetry pipeline or logs.
            });
        }
    }
};

RdkbWifiHal::RdkbWifiHal(std::vector<RadioConfig> radios)
    : impl_(new Impl(std::move(radios))) {}

RdkbWifiHal::~RdkbWifiHal() {
    stop();
}

void RdkbWifiHal::set_event_callback(HalEventCb cb) {
    std::lock_guard<std::mutex> g(impl_->cb_mtx);
    impl_->cb = std::move(cb);
}

void RdkbWifiHal::start() {
    if (impl_->running.exchange(true)) return;

    // Fast-path device (optional). If not present, we still run hostapd eventing.
    try {
        impl_->rbz.open_and_configure("/dev/" RDKB_WZA_DEV_NAME, 64*1024, 64*1024, 512*1024);
    } catch (...) {
        // Device not available; continue in control-plane only mode.
    }

    impl_->ep = epoll_create1(EPOLL_CLOEXEC);
    if (impl_->ep < 0) throw std::runtime_error("epoll_create1 failed");

    for (const auto& r : impl_->radios) {
        auto ctrl = std::make_unique<HostapdCtrl>(r.hostapd_ctrl, r.local_ctrl);
        ctrl->open();
        ctrl->attach();
        impl_->add_fd(ctrl->fd());
        impl_->fd_to_radio[ctrl->fd()] = r.radio_index;
        impl_->hostapd_by_fd[ctrl->fd()] = std::move(ctrl);
    }

    impl_->loop_th = std::thread([this]{ impl_->loop(); });
}

void RdkbWifiHal::stop() {
    if (!impl_->running.exchange(false)) return;
    if (impl_->loop_th.joinable()) impl_->loop_th.join();
    if (impl_->ep >= 0) ::close(impl_->ep);
    impl_->ep = -1;
    impl_->hostapd_by_fd.clear();
    impl_->fd_to_radio.clear();
}

void RdkbWifiHal::set_ap_enable(int radio, bool enable) {
    auto* ctrl = impl_->ctrl_for_radio(radio);
    if (!ctrl) throw std::runtime_error("no hostapd ctrl for radio");

    std::string cmd = enable ? "ENABLE" : "DISABLE";
    auto r = ctrl->request(cmd);
    if (r.find("OK") == std::string::npos)
        throw std::runtime_error("hostapd " + cmd + " failed: " + r);

    impl_->emit(radio, enable ? HalEventType::AP_ENABLED : HalEventType::AP_DISABLED, r);
}

void RdkbWifiHal::set_ssid(int radio, int /*ssid_index*/, const std::string& ssid) {
    auto* ctrl = impl_->ctrl_for_radio(radio);
    if (!ctrl) throw std::runtime_error("no hostapd ctrl for radio");

    // NOTE: This command varies by hostapd build and multi-BSS configuration.
    // In production, you may update hostapd.conf and RELOAD, or use SET per-BSS.
    auto r = ctrl->request("SET ssid " + ssid);
    if (r.find("OK") == std::string::npos)
        throw std::runtime_error("hostapd SET ssid failed: " + r);

    (void)ctrl->request("RELOAD");
}

void RdkbWifiHal::push_tr181_telemetry_json(int radio, const std::string& json) {
    // If fast-path device isn't open, ignore.
    if (impl_->rbz.fd() < 0) return;

    auto slice = impl_->rbz.payload_write(json.data(), (uint32_t)json.size());
    rbz_cmd_push_telemetry cmd{};
    cmd.radio_index = (uint32_t)radio;
    cmd.json_blob.off = slice.off;
    cmd.json_blob.len = slice.len;

    impl_->rbz.send(RBZ_OP_PUSH_TELEMETRY, impl_->next_cookie++, &cmd, sizeof(cmd));
}

void RdkbWifiHal::notify_status(int component, int severity, const std::string& msg) {
    if (impl_->rbz.fd() < 0) return;

    auto slice = impl_->rbz.payload_write(msg.data(), (uint32_t)msg.size());
    rbz_cmd_notify_status cmd{};
    cmd.component = (uint32_t)component;
    cmd.severity = (uint32_t)severity;
    cmd.msg_blob.off = slice.off;
    cmd.msg_blob.len = slice.len;

    impl_->rbz.send(RBZ_OP_NOTIFY_STATUS, impl_->next_cookie++, &cmd, sizeof(cmd));
}

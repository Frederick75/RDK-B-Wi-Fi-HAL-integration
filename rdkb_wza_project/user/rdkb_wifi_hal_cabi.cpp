#include "rdkb_wifi_hal.hpp"
#include "rdkb_wifi_hal_cabi.h"

#include <memory>
#include <mutex>
#include <string>

static std::mutex g_mtx;
static std::unique_ptr<RdkbWifiHal> g_hal;
static rdkb_hal_event_cb_t g_cb = nullptr;

static rdkb_hal_event_type_t map_ev(HalEventType t) {
    switch (t) {
        case HalEventType::STA_CONNECTED: return RDKB_HAL_EV_STA_CONNECTED;
        case HalEventType::STA_DISCONNECTED: return RDKB_HAL_EV_STA_DISCONNECTED;
        case HalEventType::AP_ENABLED: return RDKB_HAL_EV_AP_ENABLED;
        case HalEventType::AP_DISABLED: return RDKB_HAL_EV_AP_DISABLED;
        case HalEventType::WPA_AUTH_FAIL: return RDKB_HAL_EV_WPA_AUTH_FAIL;
        case HalEventType::DFS_RADAR: return RDKB_HAL_EV_DFS_RADAR;
        default: return RDKB_HAL_EV_UNKNOWN;
    }
}

int rdkb_hal_init_default(void) {
    std::lock_guard<std::mutex> g(g_mtx);
    if (g_hal) return 0;

    // Default assumes hostapd control socket per radio at /var/run/hostapd/<ifname>.
    // Adjust for your platform (RDK-B builds differ).
    std::vector<RadioConfig> radios;
    radios.push_back({0, "wlan0", "/var/run/hostapd/wlan0", "/tmp/rdkb_hal_hostapd_wlan0"});
    // Add more radios as needed:
    // radios.push_back({1, "wlan1", "/var/run/hostapd/wlan1", "/tmp/rdkb_hal_hostapd_wlan1"});

    g_hal.reset(new RdkbWifiHal(std::move(radios)));
    g_hal->set_event_callback([](int radio, HalEventType type, const std::string& payload){
        rdkb_hal_event_cb_t cb = nullptr;
        {
            std::lock_guard<std::mutex> gg(g_mtx);
            cb = g_cb;
        }
        if (cb) cb(radio, map_ev(type), payload.c_str());
    });

    return 0;
}

int rdkb_hal_set_event_cb(rdkb_hal_event_cb_t cb) {
    std::lock_guard<std::mutex> g(g_mtx);
    g_cb = cb;
    return 0;
}

int rdkb_hal_start(void) {
    std::lock_guard<std::mutex> g(g_mtx);
    if (!g_hal) rdkb_hal_init_default();
    try {
        g_hal->start();
        return 0;
    } catch (...) {
        return -1;
    }
}

int rdkb_hal_stop(void) {
    std::lock_guard<std::mutex> g(g_mtx);
    if (!g_hal) return 0;
    try {
        g_hal->stop();
        return 0;
    } catch (...) {
        return -1;
    }
}

int rdkb_hal_set_ap_enable(int radio, int enable) {
    std::lock_guard<std::mutex> g(g_mtx);
    if (!g_hal) return -1;
    try {
        g_hal->set_ap_enable(radio, enable != 0);
        return 0;
    } catch (...) {
        return -1;
    }
}

int rdkb_hal_set_ssid(int radio, int ssid_index, const char* ssid) {
    if (!ssid) return -1;
    std::lock_guard<std::mutex> g(g_mtx);
    if (!g_hal) return -1;
    try {
        g_hal->set_ssid(radio, ssid_index, ssid);
        return 0;
    } catch (...) {
        return -1;
    }
}

int rdkb_hal_push_tr181_telemetry_json(int radio, const char* json) {
    if (!json) return -1;
    std::lock_guard<std::mutex> g(g_mtx);
    if (!g_hal) return -1;
    try {
        g_hal->push_tr181_telemetry_json(radio, json);
        return 0;
    } catch (...) {
        return -1;
    }
}

int rdkb_hal_notify_status(int component, int severity, const char* msg) {
    if (!msg) return -1;
    std::lock_guard<std::mutex> g(g_mtx);
    if (!g_hal) return -1;
    try {
        g_hal->notify_status(component, severity, msg);
        return 0;
    } catch (...) {
        return -1;
    }
}

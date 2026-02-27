#pragma once
#include <string>
#include <vector>
#include <functional>
#include <memory>

enum class HalEventType {
    STA_CONNECTED,
    STA_DISCONNECTED,
    AP_ENABLED,
    AP_DISABLED,
    WPA_AUTH_FAIL,
    DFS_RADAR,
    UNKNOWN
};

using HalEventCb = std::function<void(int radio, HalEventType type, const std::string& payload)>;

struct RadioConfig {
    int radio_index{0};
    std::string ifname;
    std::string hostapd_ctrl;  // e.g. /var/run/hostapd/wlan0
    std::string local_ctrl;    // e.g. /tmp/rdkb_hal_hostapd_wlan0
};

class RdkbWifiHal {
public:
    explicit RdkbWifiHal(std::vector<RadioConfig> radios);
    ~RdkbWifiHal();

    void set_event_callback(HalEventCb cb);

    void start();
    void stop();

    // Control-plane API examples (extend to full RDK-B WiFi HAL surface)
    void set_ap_enable(int radio, bool enable);
    void set_ssid(int radio, int ssid_index, const std::string& ssid);

    // Fast-path: push TR-181 telemetry/status as JSON blobs (zero-copy via mmap payload)
    void push_tr181_telemetry_json(int radio, const std::string& json);
    void notify_status(int component, int severity, const std::string& msg);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

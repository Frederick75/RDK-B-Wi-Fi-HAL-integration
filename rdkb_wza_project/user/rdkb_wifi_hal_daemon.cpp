#include "rdkb_wifi_hal_cabi.h"
#include <iostream>
#include <csignal>
#include <atomic>
#include <thread>
#include <chrono>

static std::atomic<bool> g_run{true};

static void on_sig(int) { g_run.store(false); }

static void ev_cb(int radio, rdkb_hal_event_type_t type, const char* payload) {
    std::cout << "[HAL] radio=" << radio << " type=" << (int)type
              << " payload=" << (payload ? payload : "") << std::endl;
}

int main() {
    std::signal(SIGINT, on_sig);
    std::signal(SIGTERM, on_sig);

    if (rdkb_hal_init_default() != 0) {
        std::cerr << "rdkb_hal_init_default failed\n";
        return 1;
    }
    rdkb_hal_set_event_cb(ev_cb);

    if (rdkb_hal_start() != 0) {
        std::cerr << "rdkb_hal_start failed\n";
        return 1;
    }

    // Example: periodically push a small TR-181 telemetry JSON blob (if kernel module is loaded)
    while (g_run.load()) {
        rdkb_hal_push_tr181_telemetry_json(0, "{\"Device.WiFi.Radio.1.Enable\":true}");
        std::this_thread::sleep_for(std::chrono::seconds(5));
    }

    rdkb_hal_stop();
    return 0;
}

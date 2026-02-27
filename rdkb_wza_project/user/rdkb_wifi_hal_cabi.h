#pragma once
#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    RDKB_HAL_EV_STA_CONNECTED = 1,
    RDKB_HAL_EV_STA_DISCONNECTED = 2,
    RDKB_HAL_EV_AP_ENABLED = 3,
    RDKB_HAL_EV_AP_DISABLED = 4,
    RDKB_HAL_EV_WPA_AUTH_FAIL = 5,
    RDKB_HAL_EV_DFS_RADAR = 6,
    RDKB_HAL_EV_UNKNOWN = 100
} rdkb_hal_event_type_t;

/* Callback signature: payload is a NUL-terminated string */
typedef void (*rdkb_hal_event_cb_t)(int radio, rdkb_hal_event_type_t type, const char* payload);

/* Lifecycle */
int rdkb_hal_init_default(void);
int rdkb_hal_start(void);
int rdkb_hal_stop(void);
int rdkb_hal_set_event_cb(rdkb_hal_event_cb_t cb);

/* Control-plane examples */
int rdkb_hal_set_ap_enable(int radio, int enable);
int rdkb_hal_set_ssid(int radio, int ssid_index, const char* ssid);

/* Fast-path examples */
int rdkb_hal_push_tr181_telemetry_json(int radio, const char* json);
int rdkb_hal_notify_status(int component, int severity, const char* msg);

#ifdef __cplusplus
}
#endif

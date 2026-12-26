#include "ble_client.h"

#include <inttypes.h>
#include <string.h>
#include <time.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "os/os_mbuf.h"

#include "schedule.h"

static const char *TAG = "ble";
static QueueHandle_t queue;

typedef enum {
    EV_READY, EV_CONNECT, EV_DISCONNECT, EV_MTU,
    EV_SERVICE, EV_CHARACTERISTIC, EV_DESCRIPTOR, EV_ATTRIBUTE
} event_kind_t;

typedef struct {
    event_kind_t kind;
    uint32_t generation;
    int status;
    uint16_t conn, a, b;
    uint8_t properties;
    bool match1, match2;
} event_t;

static void post(event_t event)
{
    if (xQueueSend(queue, &event, 0) != pdTRUE) {
        ESP_LOGW(TAG, "BLE event queue full; operation will time out");
    }
}

static uint32_t generation(void *arg)
{
    return (uint32_t)(uintptr_t)arg;
}

static void host_sync(void)
{
    int rc = ble_hs_util_ensure_addr(0);
    post((event_t){.kind = EV_READY, .status = rc});
}

static void host_reset(int reason)
{
    ESP_LOGW(TAG, "NimBLE host reset, reason=%d", reason);
}

static void host_task(void *arg)
{
    (void)arg;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    event_t out = {.generation = generation(arg)};
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        out.kind = EV_CONNECT;
        out.status = event->connect.status;
        out.conn = event->connect.conn_handle;
        post(out);
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        out.kind = EV_DISCONNECT;
        out.status = event->disconnect.reason;
        out.conn = event->disconnect.conn.conn_handle;
        post(out);
        break;
    case BLE_GAP_EVENT_NOTIFY_RX:
        ESP_LOGI(TAG, "Notification handle=0x%04x, length=%u bytes",
                 event->notify_rx.attr_handle,
                 (unsigned)OS_MBUF_PKTLEN(event->notify_rx.om));
        break;
    default:
        break;
    }
    return 0;
}

static int mtu_cb(uint16_t conn, const struct ble_gatt_error *error,
                  uint16_t mtu, void *arg)
{
    post((event_t){.kind = EV_MTU, .generation = generation(arg),
                   .conn = conn, .status = error->status, .a = mtu});
    return 0;
}

static int service_cb(uint16_t conn, const struct ble_gatt_error *error,
                      const struct ble_gatt_svc *service, void *arg)
{
    event_t event = {.kind = EV_SERVICE, .generation = generation(arg),
                     .conn = conn, .status = error->status};
    if (!error->status && service) {
        event.a = service->start_handle;
        event.b = service->end_handle;
    }
    post(event);
    return 0;
}

static int characteristic_cb(uint16_t conn, const struct ble_gatt_error *error,
                             const struct ble_gatt_chr *chr, void *arg)
{
    event_t event = {.kind = EV_CHARACTERISTIC, .generation = generation(arg),
                     .conn = conn, .status = error->status};
    if (!error->status && chr) {
        event.a = chr->def_handle;
        event.b = chr->val_handle;
        event.properties = chr->properties;
        event.match1 = ble_uuid_cmp(&chr->uuid.u, BLE_UUID16_DECLARE(0xfff1)) == 0;
        event.match2 = ble_uuid_cmp(&chr->uuid.u, BLE_UUID16_DECLARE(0xfff2)) == 0;
    }
    post(event);
    return 0;
}

static int descriptor_cb(uint16_t conn, const struct ble_gatt_error *error,
                         uint16_t chr_val_handle, const struct ble_gatt_dsc *dsc,
                         void *arg)
{
    (void)chr_val_handle;
    event_t event = {.kind = EV_DESCRIPTOR, .generation = generation(arg),
                     .conn = conn, .status = error->status};
    if (!error->status && dsc) {
        event.a = dsc->handle;
        event.match1 = ble_uuid_cmp(&dsc->uuid.u,
                                  BLE_UUID16_DECLARE(BLE_GATT_DSC_CLT_CFG_UUID16)) == 0;
    }
    post(event);
    return 0;
}

static int attribute_cb(uint16_t conn, const struct ble_gatt_error *error,
                        struct ble_gatt_attr *attr, void *arg)
{
    event_t event = {.kind = EV_ATTRIBUTE, .generation = generation(arg),
                     .conn = conn, .status = error->status};
    if (!error->status && attr && attr->om) {
        event.a = OS_MBUF_PKTLEN(attr->om);
        if (event.a == 2) {
            uint8_t bytes[2];
            if (os_mbuf_copydata(attr->om, 0, sizeof(bytes), bytes) == 0) {
                event.b = bytes[0] | ((uint16_t)bytes[1] << 8);
            }
        }
    }
    post(event);
    return 0;
}

static TickType_t wait_ticks(int64_t deadline, int max_ms)
{
    int64_t ms = (deadline - esp_timer_get_time()) / 1000;
    if (ms <= 0) {
        return 0;
    }
    if (ms > max_ms) {
        ms = max_ms;
    }
    TickType_t ticks = pdMS_TO_TICKS((uint32_t)ms);
    return ticks ? ticks : 1;
}

static bool delay_before_operation(int ms, int64_t deadline)
{
    int64_t until = esp_timer_get_time() + (int64_t)ms * 1000;
    if (until >= deadline) {
        ESP_LOGW(TAG, "Insufficient wake budget for %d ms BLE delay", ms);
        return false;
    }
    for (;;) {
        int64_t now = esp_timer_get_time();
        if (now >= deadline) {
            ESP_LOGW(TAG, "Wake budget expired during BLE delay");
            return false;
        }
        if (now >= until) {
            return true;
        }
        TickType_t ticks = pdMS_TO_TICKS((uint32_t)((until - now + 999) / 1000));
        vTaskDelay(ticks ? ticks : 1);
    }
}

static bool receive(event_kind_t kind, uint32_t gen, uint16_t conn,
                    int64_t deadline, event_t *out)
{
    for (;;) {
        TickType_t wait = wait_ticks(deadline, 5000);
        if (!wait || xQueueReceive(queue, out, wait) != pdTRUE) {
            ESP_LOGW(TAG, "gen=%" PRIu32 " event=%d timed out", gen, kind);
            return false;
        }
        if (out->generation != gen) {
            continue;
        }
        if (out->kind == EV_DISCONNECT && kind != EV_DISCONNECT) {
            ESP_LOGW(TAG, "gen=%" PRIu32 " disconnected, reason=%d", gen, out->status);
            return kind == EV_CONNECT;
        }
        if (out->kind == kind &&
            (kind == EV_READY || kind == EV_CONNECT || out->conn == conn)) {
            return true;
        }
    }
}

typedef struct {
    uint16_t service_start, service_end, notify, notify_end, write, cccd, mtu;
    uint8_t notify_properties, write_properties;
} handles_t;

typedef enum {
    OP_MTU, OP_SERVICE, OP_CHARACTERISTICS, OP_DESCRIPTORS,
    OP_READ_CCCD, OP_SUBSCRIBE, OP_WRITE_TIME
} operation_t;

static const char *op_name(operation_t op)
{
    static const char *const names[] = {
        "MTU", "service discovery", "characteristic discovery", "descriptor discovery",
        "CCCD read", "CCCD write", "time write"
    };
    return names[op];
}

static int start_operation(operation_t op, uint16_t conn, uint32_t gen, handles_t *h)
{
    void *arg = (void *)(uintptr_t)gen;
    switch (op) {
    case OP_MTU:
        return ble_gattc_exchange_mtu(conn, mtu_cb, arg);
    case OP_SERVICE:
        h->service_start = h->service_end = 0;
        return ble_gattc_disc_svc_by_uuid(conn, BLE_UUID16_DECLARE(0xfff0),
                                          service_cb, arg);
    case OP_CHARACTERISTICS:
        h->notify = h->write = 0;
        h->notify_end = h->service_end;
        return ble_gattc_disc_all_chrs(conn, h->service_start, h->service_end,
                                       characteristic_cb, arg);
    case OP_DESCRIPTORS:
        h->cccd = 0;
        return ble_gattc_disc_all_dscs(conn, h->notify, h->notify_end,
                                       descriptor_cb, arg);
    case OP_READ_CCCD:
        return ble_gattc_read(conn, h->cccd, attribute_cb, arg);
    case OP_SUBSCRIBE: {
        const uint8_t value[] = {0x01, 0x00};
        return ble_gattc_write_flat(conn, h->cccd, value, sizeof(value), attribute_cb, arg);
    }
    case OP_WRITE_TIME: {
        char payload[64];
        time_t now;
        time(&now);
        if (!schedule_payload(now, payload, sizeof(payload))) {
            ESP_LOGW(TAG, "Invalid time or payload; refusing to write");
            return BLE_HS_EINVAL;
        }
        size_t len = strlen(payload);
        ESP_LOGI(TAG, "gen=%" PRIu32 " payload=%s (%u bytes)", gen, payload, (unsigned)len);
        if (len <= (size_t)(h->mtu - 3)) {
            return ble_gattc_write_flat(conn, h->write, payload, len, attribute_cb, arg);
        }
        struct os_mbuf *om = os_msys_get_pkthdr(len, 0);
        if (!om) {
            return BLE_HS_ENOMEM;
        }
        if (os_mbuf_append(om, payload, len) != 0) {
            os_mbuf_free_chain(om);
            return BLE_HS_ENOMEM;
        }
        ESP_LOGI(TAG, "Payload exceeds MTU=%u; using GATT long write", h->mtu);
        return ble_gattc_write_long(conn, h->write, 0, om, attribute_cb, arg);
    }
    }
    return BLE_HS_EINVAL;
}

static int operation(operation_t op, uint16_t conn, uint32_t gen,
                     handles_t *h, int64_t deadline)
{
    event_kind_t kind = op == OP_MTU ? EV_MTU :
        op == OP_SERVICE ? EV_SERVICE :
        op == OP_CHARACTERISTICS ? EV_CHARACTERISTIC :
        op == OP_DESCRIPTORS ? EV_DESCRIPTOR : EV_ATTRIBUTE;
    for (int attempt = 0; attempt < 2; ++attempt) {
        int rc = start_operation(op, conn, gen, h);
        if (rc) {
            ESP_LOGW(TAG, "gen=%" PRIu32 " %s start status=%d", gen, op_name(op), rc);
            return rc;
        }
        event_t event;
        for (;;) {
            if (!receive(kind, gen, conn, deadline, &event)) {
                return BLE_HS_ETIMEOUT;
            }
            rc = event.status;
            if (rc) {
                break;
            }
            if (op == OP_MTU) {
                h->mtu = event.a;
                break;
            }
            if (op == OP_SERVICE) {
                if (h->service_start) {
                    ESP_LOGW(TAG, "Multiple FFF0 services; refusing ambiguous handles");
                    return BLE_HS_EINVAL;
                }
                h->service_start = event.a;
                h->service_end = event.b;
            } else if (op == OP_CHARACTERISTICS) {
                if (h->notify && event.a > h->notify && event.a - 1 < h->notify_end) {
                    h->notify_end = event.a - 1;
                }
                if (event.match1) {
                    if (h->notify) return BLE_HS_EINVAL;
                    h->notify = event.b;
                    h->notify_properties = event.properties;
                }
                if (event.match2) {
                    if (h->write) return BLE_HS_EINVAL;
                    h->write = event.b;
                    h->write_properties = event.properties;
                }
            } else if (op == OP_DESCRIPTORS) {
                if (event.match1) {
                    if (h->cccd) return BLE_HS_EINVAL;
                    h->cccd = event.a;
                }
            } else {
                if (op == OP_READ_CCCD) {
                    ESP_LOGI(TAG, "CCCD read length=%u value=0x%04x", event.a, event.b);
                    if (event.a != 2) return BLE_HS_EINVAL;
                }
                break;
            }
        }
        if (rc == BLE_HS_EDONE &&
            (op == OP_SERVICE || op == OP_CHARACTERISTICS || op == OP_DESCRIPTORS)) {
            rc = 0;
        }
        ESP_LOGI(TAG, "gen=%" PRIu32 " %s status=%d", gen, op_name(op), rc);
        if (rc > BLE_HS_ERR_ATT_BASE && rc < BLE_HS_ERR_ATT_BASE + 0x100) {
            ESP_LOGW(TAG, "gen=%" PRIu32 " %s ATT status=0x%02x",
                     gen, op_name(op), rc - BLE_HS_ERR_ATT_BASE);
        }
        if (rc != BLE_HS_ATT_ERR(0x0e) || attempt != 0) {
            return rc;
        }
        ESP_LOGW(TAG, "ATT 0x0e; retrying %s once after 1200 ms", op_name(op));
        if (wait_ticks(deadline, 1200) < pdMS_TO_TICKS(1200)) {
            return BLE_HS_ETIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(1200));
    }
    return BLE_HS_EUNKNOWN;
}

static bool connection_operations(uint16_t conn, uint32_t gen, int64_t deadline,
                                  ble_sync_result_t *result)
{
    handles_t h = {.mtu = 23};
    int8_t rssi;
    int rc = ble_gap_conn_rssi(conn, &rssi);
    if (rc == 0 && rssi != 127 &&
        result->rssi_count < MIRROR_BLE_MAX_ATTEMPTS) {
        result->rssi_dbm[result->rssi_count++] = rssi;
        ESP_LOGI(TAG, "gen=%" PRIu32 " BLE RSSI=%d dBm", gen, rssi);
    } else {
        ESP_LOGW(TAG, "gen=%" PRIu32 " BLE RSSI unavailable, status=%d", gen, rc);
    }
    operation_t state = OP_MTU;
    for (;;) {
        rc = operation(state, conn, gen, &h, deadline);
        if (rc) {
            ESP_LOGW(TAG, "gen=%" PRIu32 " state=%s failed, status=%d",
                     gen, op_name(state), rc);
            return false;
        }
        switch (state) {
        case OP_MTU:
            if (h.mtu < 23) goto invalid;
            state = OP_SERVICE;
            break;
        case OP_SERVICE:
            if (!h.service_start || h.service_start >= h.service_end) goto invalid;
            state = OP_CHARACTERISTICS;
            break;
        case OP_CHARACTERISTICS:
            if (!h.notify || !h.write || h.notify_end <= h.notify ||
                !(h.notify_properties & BLE_GATT_CHR_PROP_NOTIFY) ||
                !(h.write_properties & BLE_GATT_CHR_PROP_WRITE)) goto invalid;
            state = OP_DESCRIPTORS;
            break;
        case OP_DESCRIPTORS:
            if (!h.cccd) goto invalid;
            ESP_LOGI(TAG, "gen=%" PRIu32 " FFF1=0x%04x CCCD=0x%04x FFF2=0x%04x MTU=%u",
                     gen, h.notify, h.cccd, h.write, h.mtu);
            state = OP_SUBSCRIBE;
            break;
        case OP_SUBSCRIBE:
            if (!delay_before_operation(120, deadline)) return false;
            state = OP_READ_CCCD;
            break;
        case OP_READ_CCCD:
            if (!delay_before_operation(150, deadline)) return false;
            state = OP_WRITE_TIME;
            break;
        case OP_WRITE_TIME:
            return true;
        }
    }
invalid:
    ESP_LOGW(TAG, "gen=%" PRIu32 " state=%s returned invalid GATT data",
             gen, op_name(state));
    return false;
}

bool mirror_ble_sync(int64_t deadline, ble_sync_result_t *result)
{
    *result = (ble_sync_result_t){0};
    if (!wait_ticks(deadline, 1)) {
        ESP_LOGW(TAG, "No wake budget left for BLE");
        return false;
    }
    queue = xQueueCreate(64, sizeof(event_t));
    if (!queue) {
        ESP_LOGW(TAG, "Could not allocate BLE event queue");
        return false;
    }
    int rc = nimble_port_init();
    if (rc != 0) {
        ESP_LOGW(TAG, "NimBLE initialization failed: %d", rc);
        return false;
    }
    ble_hs_cfg.sync_cb = host_sync;
    ble_hs_cfg.reset_cb = host_reset;
    rc = ble_att_set_preferred_mtu(128);
    if (rc) {
        ESP_LOGW(TAG, "Setting preferred MTU failed: %d", rc);
        return false;
    }
    nimble_port_freertos_init(host_task);
    event_t event;
    if (!receive(EV_READY, 0, 0, deadline, &event) || event.status) {
        ESP_LOGW(TAG, "NimBLE host did not become ready");
        return false;
    }
    uint8_t own_addr_type;
    rc = ble_hs_id_infer_auto(0, &own_addr_type);
    if (rc) {
        ESP_LOGW(TAG, "Local BLE address unavailable: %d", rc);
        return false;
    }
    const ble_addr_t peer = {
        .type = BLE_ADDR_PUBLIC,
        .val = {0xf5, 0xdc, 0xb7, 0x7a, 0x63, 0x6e}
    };
    for (uint32_t gen = 1; gen <= MIRROR_BLE_MAX_ATTEMPTS && wait_ticks(deadline, 1); ++gen) {
        result->attempts = gen;
        ESP_LOGI(TAG, "gen=%" PRIu32 " connect attempt %" PRIu32 "/%d",
                 gen, gen, MIRROR_BLE_MAX_ATTEMPTS);
        rc = ble_gap_connect(own_addr_type, &peer, 4500, NULL, gap_event,
                             (void *)(uintptr_t)gen);
        if (rc) {
            ESP_LOGW(TAG, "gen=%" PRIu32 " connect start status=%d", gen, rc);
        } else if (!receive(EV_CONNECT, gen, 0, deadline, &event)) {
            ESP_LOGW(TAG, "Connection completion timed out; cancelling");
            rc = ble_gap_conn_cancel();
            if (rc != 0 || !receive(EV_CONNECT, gen, 0, deadline, &event)) {
                ESP_LOGW(TAG, "Connection cancellation not confirmed; stopping retries");
                return false;
            }
            if (event.kind == EV_CONNECT && event.status == 0) {
                rc = ble_gap_terminate(event.conn, BLE_ERR_REM_USER_CONN_TERM);
                if (rc == 0 && !receive(EV_DISCONNECT, gen, event.conn, deadline, &event)) {
                    ESP_LOGW(TAG, "Late connection disconnect not confirmed");
                    return false;
                }
                if (rc != 0 && rc != BLE_HS_ENOTCONN) {
                    ESP_LOGW(TAG, "Late connection disconnect failed: %d", rc);
                    return false;
                }
            }
        } else if (event.kind == EV_DISCONNECT) {
            ESP_LOGW(TAG, "gen=%" PRIu32 " connection ended before completion", gen);
        } else if (event.status) {
            ESP_LOGW(TAG, "gen=%" PRIu32 " connect status=%d", gen, event.status);
        } else {
            uint16_t conn = event.conn;
            bool success = connection_operations(conn, gen, deadline, result);
            rc = ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
            if (rc == 0) {
                if (!receive(EV_DISCONNECT, gen, conn, deadline, &event)) {
                    ESP_LOGW(TAG, "Disconnect not confirmed; stopping retries");
                    return success;
                }
            } else if (rc != BLE_HS_ENOTCONN) {
                ESP_LOGW(TAG, "Disconnect start failed: %d", rc);
                return success;
            }
            if (success) {
                return true;
            }
        }
        if (gen == MIRROR_BLE_MAX_ATTEMPTS) {
            break;
        }
        int backoff_ms = (int)gen * 1000;
        if (wait_ticks(deadline, backoff_ms) < pdMS_TO_TICKS(backoff_ms)) {
            break;
        }
        ESP_LOGW(TAG, "Retrying connection after %d ms", backoff_ms);
        vTaskDelay(pdMS_TO_TICKS(backoff_ms));
    }
    ESP_LOGW(TAG, "BLE retry budget exhausted");
    return false;
}

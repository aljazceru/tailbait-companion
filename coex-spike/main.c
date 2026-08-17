/**
 * ESP32-S3FN8 coexistence spike — the one-question bench test:
 *
 *   Can WiFi (init+start+promiscuous channel hopping) and NimBLE
 *   (GATT server advertising as "TB-S3-COEX" with the TailBait link
 *   service UUID) run SIMULTANEOUSLY when the libs are built with
 *   CONFIG_SW_COEXIST_ENABLE=y (ESP-IDF build)?
 *
 * The Arduino prebuilt libs abort in coex_core_enable in both enable
 * orders (verified on this exact board). This spike uses the IDF build
 * with the tailbait companion service/data UUIDs, so the existing phone
 * harness (com.tailbait.e2e) can also find and connect to it live:
 * scan-hit + CONNECTED + MTU from the phone proves the link survives
 * while the WiFi sniffer is running.
 *
 * Success criteria: 3+ minutes uptime, wifi frame counter increasing,
 * advertising/connection working, no abort.
 */
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

// a7f00001-e8a4-4b0e-a1c3-7461696c6261 (LE byte order)
static const ble_uuid128_t SVC_UUID =
    BLE_UUID128_INIT(0x61, 0x62, 0x6c, 0x69, 0x61, 0x74, 0xc3, 0xa1,
                     0x0e, 0x4b, 0xa4, 0xe8, 0x01, 0x00, 0xf0, 0xa7);
// a7f00002-... (DATA, notify)
static const ble_uuid128_t DATA_UUID =
    BLE_UUID128_INIT(0x62, 0x62, 0x6c, 0x69, 0x61, 0x74, 0xc3, 0xa1,
                     0x0e, 0x4b, 0xa4, 0xe8, 0x01, 0x00, 0xf0, 0xa7);

static uint16_t data_val_handle;
static int peer_conn = -1;

static int gap_event(struct ble_gap_event *event, void *arg);

static uint32_t n_mgmt = 0, n_data = 0, n_probe = 0, n_beacon = 0;
static volatile uint8_t cur_ch = 1;

// ============================ WiFi side ============================
static void sniffer_cb(void *buf, wifi_promiscuous_pkt_type_t type) {
    const wifi_promiscuous_pkt_t *pkt = (const wifi_promiscuous_pkt_t *)buf;
    if (type == WIFI_PKT_MGMT) {
        n_mgmt++;
        const uint8_t *f = pkt->payload;
        uint8_t sub = (f[0] & 0xF0) >> 4;
        if (sub == 4) n_probe++;
        else if (sub == 8) n_beacon++;
    } else {
        n_data++;
    }
}

static void wifi_start_promisc(void) {
    esp_netif_t *sta = esp_netif_create_default_wifi_sta();
    (void)sta;
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_ERROR_CHECK(esp_wifi_start());

    wifi_promiscuous_filter_t filt = {
        .filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA,
    };
    ESP_ERROR_CHECK(esp_wifi_set_promiscuous_filter(&filt));
    ESP_ERROR_CHECK(esp_wifi_set_promiscuous_rx_cb(sniffer_cb));
    ESP_ERROR_CHECK(esp_wifi_set_promiscuous(true));
    printf("[wifi] promiscuous up\n");
}

static void hopper_task(void *arg) {
    static const uint8_t chans[] = {1, 6, 11, 3, 8, 13, 2, 5, 9, 4, 7, 10, 12};
    int i = 0;
    for (;;) {
        cur_ch = chans[i % (sizeof(chans))];
        esp_wifi_set_channel(cur_ch, WIFI_SECOND_CHAN_NONE);
        i++;
        vTaskDelay(pdMS_TO_TICKS(300));
    }
}

// ============================ NimBLE side ============================
static int chr_access(uint16_t conn, uint16_t handle,
                      struct ble_gatt_access_ctxt *ctxt, void *arg) {
    // read returns empty; notify-only characteristic
    return 0;
}

static const struct ble_gatt_svc_def gatts[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &SVC_UUID.u,
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                .uuid = &DATA_UUID.u,
                .access_cb = chr_access,
                .flags = BLE_GATT_CHR_F_NOTIFY,
                .val_handle = &data_val_handle,
            },
            { 0 },
        },
    },
    { 0 },
};

static void start_advertise(void) {
    struct ble_hs_adv_fields fields = {0};
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.uuids128 = &SVC_UUID;
    fields.num_uuids128 = 1;
    fields.uuids128_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) { printf("[ble] adv_set_fields rc=%d\n", rc); return; }


    struct ble_gap_adv_params params = {0};
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    rc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER,
                           &params, gap_event, NULL);
    printf("[ble] adv_start rc=%d\n", rc);
}

static int gap_event(struct ble_gap_event *event, void *arg) {
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            peer_conn = event->connect.conn_handle;
            printf("[ble] CENTRAL CONNECTED handle=%d\n", peer_conn);
        } else {
            start_advertise();
        }
        return 0;
    case BLE_GAP_EVENT_DISCONNECT:
        printf("[ble] disconnected reason=%d — restarting adv\n", event->disconnect.reason);
        peer_conn = -1;
        start_advertise();
        return 0;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        start_advertise();
        return 0;
    default:
        return 0;
    }
}

static void on_sync(void) {
    printf("[ble] host synced — advertising\n");
    start_advertise();
}

static void on_reset(int reason) { printf("[ble] host reset reason=%d\n", reason); }

static void host_task(void *param) {
    nimble_port_run();
    nimble_port_freertos_deinit();
}

// ============================ heartbeat ============================
static void heartbeat_task(void *arg) {
    uint32_t beat = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        beat++;
        printf("[hb] #%lu up=+%lus ch=%u mgmt=%lu data=%lu probe=%lu beacon=%lu "
               "conn=%d heap=%lu\n",
               (unsigned long)beat, (unsigned long)(beat * 5), cur_ch,
               (unsigned long)n_mgmt, (unsigned long)n_data,
               (unsigned long)n_probe, (unsigned long)n_beacon,
               peer_conn, (unsigned long)esp_get_free_heap_size());
    }
}


void app_main(void) {
    printf("=== S3 coex spike: IDF + SW_COEXIST + NimBLE + WiFi promiscuous ===\n");

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    // --- WiFi up first, then BT (both orders are fine IF coex is compiled in;
    //     we keep this order to mirror the failed Arduino experiment) ---
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    wifi_start_promisc();

    // --- NimBLE GATT server ---
    ESP_ERROR_CHECK(nimble_port_init());
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_svc_gap_device_name_set("TB-S3-COEX");
    ESP_ERROR_CHECK(ble_gatts_count_cfg(gatts));
    ESP_ERROR_CHECK(ble_gatts_add_svcs(gatts));
    nimble_port_freertos_init(host_task);

    // --- channel hopper + heartbeat ---
    xTaskCreate(hopper_task, "hop", 2048, NULL, 5, NULL);
    xTaskCreate(heartbeat_task, "hb", 3072, NULL, 5, NULL);

    printf("[main] both stacks up — watching for abort...\n");
}

// Wi-Fi bring-up for the demo: an access point for the phone to join, or a
// station on an existing network (menuconfig: "BB9780 demo").
#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"

#include "wifi.h"

static const char *TAG = "wifi";

#if CONFIG_DEMO_WIFI_AP

static void ap_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STACONNECTED) {
        wifi_event_ap_staconnected_t *e = data;
        ESP_LOGI(TAG, "device " MACSTR " joined", MAC2STR(e->mac));
    }
    else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STADISCONNECTED) {
        wifi_event_ap_stadisconnected_t *e = data;
        ESP_LOGI(TAG, "device " MACSTR " left (reason %d)", MAC2STR(e->mac), e->reason);
    }
    else if (base == IP_EVENT && id == IP_EVENT_ASSIGNED_IP_TO_CLIENT) {
        ip_event_assigned_ip_to_client_t *e = data;
        ESP_LOGI(TAG, "gave " IPSTR " to " MACSTR, IP2STR(&e->ip), MAC2STR(e->mac));
    }
}

void wifi_start(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_ap();
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, ap_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ASSIGNED_IP_TO_CLIENT, ap_event, NULL));

    // Plain WPA2-PSK (AES): the 9780 predates WPA3 and protected management frames
    wifi_config_t cfg = {
        .ap = {
            .ssid = CONFIG_DEMO_WIFI_SSID,
            .ssid_len = strlen(CONFIG_DEMO_WIFI_SSID),
            .password = CONFIG_DEMO_WIFI_PASSWORD,
            .channel = CONFIG_DEMO_WIFI_CHANNEL,
            .max_connection = 2,
            .authmode = WIFI_AUTH_WPA2_PSK,
            .pairwise_cipher = WIFI_CIPHER_TYPE_CCMP,
            .pmf_cfg = {.required = false},
        },
    };
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_ps(WIFI_PS_NONE);
    ESP_LOGI(TAG, "access point \"%s\" up: on the phone, join it and connect to 192.168.4.1", CONFIG_DEMO_WIFI_SSID);
}

#else // CONFIG_DEMO_WIFI_STA

#define GOT_IP BIT0
static EventGroupHandle_t events;

static void sta_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    }
    else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        // Keep retrying; the display server simply waits
        ESP_LOGW(TAG, "disconnected from \"%s\", retrying", CONFIG_DEMO_WIFI_SSID);
        esp_wifi_connect();
    }
    else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        ESP_LOGI(TAG, "connected: on the phone, connect to " IPSTR, IP2STR(&e->ip_info.ip));
        xEventGroupSetBits(events, GOT_IP);
    }
}

void wifi_start(void)
{
    events = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, sta_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, sta_event, NULL));

    wifi_config_t cfg = {
        .sta = {
            .ssid = CONFIG_DEMO_WIFI_SSID,
            .password = CONFIG_DEMO_WIFI_PASSWORD,
        },
    };
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_ps(WIFI_PS_NONE);
    ESP_LOGI(TAG, "joining \"%s\"...", CONFIG_DEMO_WIFI_SSID);
    xEventGroupWaitBits(events, GOT_IP, pdFALSE, pdTRUE, pdMS_TO_TICKS(15000));
}

#endif

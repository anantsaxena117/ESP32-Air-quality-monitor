#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs_flash.h"

char WIFI_AP_SSID[] = "ESP32C6_AP";

char WIFI_AP_PASS[] = "12345678";

int8_t WIFI_AP_CHANNEL = 1;
int8_t MAX_STA_CONN = 4;
int8_t VAR_MAX_LEN = 64;

static const char *TAG = "ESP32C6_AP_WEB";

/* C backend variables directly linked to the two web text boxes */
static char set_ssid[VAR_MAX_LEN] = "Initial Value 1";
static char set_pass[VAR_MAX_LEN] = "Initial Value 2";
static SemaphoreHandle_t vars_mutex = NULL;

/* C function executed whenever the web button is pressed */
static void on_web_button_pressed(void)
{
    xSemaphoreTake(vars_mutex, portMAX_DELAY);
    ESP_LOGI(TAG, "Button pressed! Running C function with Var1='%s', Var2='%s'",
             set_ssid, set_pass);
    /* Place your custom logic (e.g., GPIO toggle, motor trigger, UART send) here */
    xSemaphoreGive(vars_mutex);
}

/* Decode URL-encoded form strings (%XX and '+') */
static void url_decode(char *dst, const char *src, size_t dst_size)
{
    size_t di = 0;
    for (size_t si = 0; src[si] != '\0' && di + 1 < dst_size; si++) {
        if (src[si] == '+') {
            dst[di++] = ' ';
        } else if (src[si] == '%' && isxdigit((unsigned char)src[si + 1]) &&
                   isxdigit((unsigned char)src[si + 2])) {
            char hex[3] = { src[si + 1], src[si + 2], '\0' };
            dst[di++] = (char)strtol(hex, NULL, 16);
            si += 2;
        } else {
            dst[di++] = src[si];
        }
    }
    dst[di] = '\0';
}

/* Escape quotes and backslashes for valid JSON output */
static void json_escape(char *dst, const char *src, size_t dst_size)
{
    size_t di = 0;
    for (size_t si = 0; src[si] != '\0' && di + 2 < dst_size; si++) {
        if (src[si] == '"' || src[si] == '\\') {
            dst[di++] = '\\';
        }
        dst[di++] = src[si];
    }
    dst[di] = '\0';
}

/* ADD: Linker symbols generated from EMBED_TXTFILES "index.html" */
extern const char index_html_start[] asm("_binary_index_html_start");
extern const char index_html_end[]   asm("_binary_index_html_end");

/* MODIFY: Update root_get_handler to use index_html_start */
static esp_err_t root_get_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    httpd_resp_send(req, index_html_start, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

/* GET /api/vars -> Send current C backend variables to the web UI */
static esp_err_t vars_get_handler(httpd_req_t *req)
{
    char esc1[VAR_MAX_LEN * 2];
    char esc2[VAR_MAX_LEN * 2];
    char resp[VAR_MAX_LEN * 4 + 32];

    xSemaphoreTake(vars_mutex, portMAX_DELAY);
    json_escape(esc1, set_ssid, sizeof(esc1));
    json_escape(esc2, set_pass, sizeof(esc2));
    xSemaphoreGive(vars_mutex);

    snprintf(resp, sizeof(resp), "{\"var1\":\"%s\",\"var2\":\"%s\"}", esc1, esc2);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, resp, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

/* POST /api/vars -> Update C backend variables from the web text boxes */
static esp_err_t vars_post_handler(httpd_req_t *req)
{
    char buf[512];
    int total_len = req->content_len;
    if (total_len <= 0 || total_len >= (int)sizeof(buf)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid payload size");
        return ESP_FAIL;
    }

    int received = 0;
    while (received < total_len) {
        int ret = httpd_req_recv(req, buf + received, total_len - received);
        if (ret <= 0) {
            return ESP_FAIL;
        }
        received += ret;
    }
    buf[received] = '\0';

    char enc1[VAR_MAX_LEN * 3] = {0};
    char enc2[VAR_MAX_LEN * 3] = {0};

    xSemaphoreTake(vars_mutex, portMAX_DELAY);
    if (httpd_query_key_value(buf, "var1", enc1, sizeof(enc1)) == ESP_OK) {
        url_decode(set_ssid, enc1, sizeof(set_ssid));
    }
    if (httpd_query_key_value(buf, "var2", enc2, sizeof(enc2)) == ESP_OK) {
        url_decode(set_pass, enc2, sizeof(set_pass));
    }
    ESP_LOGI(TAG, "Updated variables -> Var1='%s', Var2='%s'", set_ssid, set_pass);
    xSemaphoreGive(vars_mutex);

    httpd_resp_sendstr(req, "OK");
    return ESP_OK;
}

/* POST /api/action -> Trigger C function on button press */
static esp_err_t action_post_handler(httpd_req_t *req)
{
    on_web_button_pressed();
    httpd_resp_sendstr(req, "C function executed successfully");
    return ESP_OK;
}

static const httpd_uri_t root_uri = {
    .uri = "/", .method = HTTP_GET, .handler = root_get_handler
};
static const httpd_uri_t vars_get_uri = {
    .uri = "/api/vars", .method = HTTP_GET, .handler = vars_get_handler
};
static const httpd_uri_t vars_post_uri = {
    .uri = "/api/vars", .method = HTTP_POST, .handler = vars_post_handler
};
static const httpd_uri_t action_post_uri = {
    .uri = "/api/action", .method = HTTP_POST, .handler = action_post_handler
};

static httpd_handle_t start_webserver(void)
{
    httpd_handle_t server = NULL;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.lru_purge_enable = true;

    if (httpd_start(&server, &config) == ESP_OK) {
        httpd_register_uri_handler(server, &root_uri);
        httpd_register_uri_handler(server, &vars_get_uri);
        httpd_register_uri_handler(server, &vars_post_uri);
        httpd_register_uri_handler(server, &action_post_uri);
        ESP_LOGI(TAG, "Web server started at http://192.168.4.1");
        return server;
    }

    ESP_LOGE(TAG, "Failed to start HTTP server");
    return NULL;
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    if (event_id == WIFI_EVENT_AP_STACONNECTED) {
        wifi_event_ap_staconnected_t *event = (wifi_event_ap_staconnected_t *)event_data;
        ESP_LOGI(TAG, "Station " MACSTR " joined, AID=%d", MAC2STR(event->mac), event->aid);
    } else if (event_id == WIFI_EVENT_AP_STADISCONNECTED) {
        wifi_event_ap_stadisconnected_t *event = (wifi_event_ap_stadisconnected_t *)event_data;
        ESP_LOGI(TAG, "Station " MACSTR " left, AID=%d", MAC2STR(event->mac), event->aid);
    }
}

static void wifi_init_softap(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_ap();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT,
                                                        ESP_EVENT_ANY_ID,
                                                        &wifi_event_handler,
                                                        NULL,
                                                        NULL));

    wifi_config_t wifi_config = {
        .ap = {
            .channel = WIFI_AP_CHANNEL,
            .max_connection = MAX_STA_CONN,
            .authmode = WIFI_AUTH_WPA2_PSK,
            .pmf_cfg = {
                .capable = true,
                .required = false,
            },
        },
    };

    size_t ssid_len = strlen(WIFI_AP_SSID);
    if (ssid_len > sizeof(wifi_config.ap.ssid))
    {
    ssid_len = sizeof(wifi_config.ap.ssid);
    }
    memcpy(wifi_config.ap.ssid, WIFI_AP_SSID, ssid_len);
    wifi_config.ap.ssid_len = (uint8_t)ssid_len;

    size_t pass_len = strlen(WIFI_AP_PASS);
    memcpy(wifi_config.ap.password, WIFI_AP_PASS, pass_len);

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
}

void app_main(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    vars_mutex = xSemaphoreCreateMutex();
    configASSERT(vars_mutex != NULL);

    wifi_init_softap();
    start_webserver();
}
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"

#include "driver/gpio.h"
#include "esp_rom_sys.h"

#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "nvs_flash.h"
#include "esp_log.h"

#include "esp_http_client.h"
#include "esp_http_server.h"

/* ================= USER CONFIG ================= */

#define DHT_PIN        4
#define MOTION_PIN     27
#define LED_PIN 2

#define WIFI_SSID      "M35"
#define WIFI_PASS      "12345678"

//#define SERVER_URL     "http://httpbin.org/post"
//#define SERVER_URL "http://172.16.0.104:8080"
#define SERVER_URL "http://10.115.205.116:8081"

/* ================= WIFI ================= */

EventGroupHandle_t wifi_event_group;
#define WIFI_CONNECTED_BIT BIT0

static void wifi_event_handler(void *arg,
                               esp_event_base_t event_base,
                               int32_t event_id,
                               void *event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START)
    {
        esp_wifi_connect();
    }
    else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED)
    {
        esp_wifi_connect();
    }
    else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP)
    {
        xEventGroupSetBits(wifi_event_group, WIFI_CONNECTED_BIT);
        printf("WiFi connected\n");
    }
}

void wifi_init(void)
{
    wifi_event_group = xEventGroupCreate();

    nvs_flash_init();
    esp_netif_init();
    esp_event_loop_create_default();
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_wifi_init(&cfg);

    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL);

    wifi_config_t wifi_config = {
        .sta = {
            .ssid = WIFI_SSID,
            .password = WIFI_PASS,
        },
    };

    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    esp_wifi_start();

    printf("Connecting to WiFi...\n");
}

/* ================= DHT ================= */

static int wait_for_level(int level, int timeout_us)
{
    int count = 0;
    while (gpio_get_level(DHT_PIN) == level)
    {
        if (++count > timeout_us) return -1;
        esp_rom_delay_us(1);
    }
    return count;
}

bool dht_read(int *temperature)
{
    uint8_t data[5] = {0};

    gpio_set_direction(DHT_PIN, GPIO_MODE_OUTPUT);
    gpio_set_level(DHT_PIN, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(DHT_PIN, 1);
    esp_rom_delay_us(30);
    gpio_set_direction(DHT_PIN, GPIO_MODE_INPUT);

    if (wait_for_level(1, 80) < 0) return false;
    if (wait_for_level(0, 80) < 0) return false;
    if (wait_for_level(1, 80) < 0) return false;

    for (int i = 0; i < 40; i++)
    {
        if (wait_for_level(0, 50) < 0) return false;
        int high_time = wait_for_level(1, 70);
        if (high_time < 0) return false;

        data[i / 8] <<= 1;
        if (high_time > 28) data[i / 8] |= 1;
    }

    if ((data[0] + data[1] + data[2] + data[3]) != data[4])
        return false;

    *temperature = data[2];
    return true;
}

/* ================= LED ================= */

void led_init()
{
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << LED_PIN),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = 0,
        .pull_down_en = 0,
        .intr_type = GPIO_INTR_DISABLE
    };
    gpio_config(&io_conf);

    gpio_set_level(LED_PIN, 0); // LED OFF initially
}

/* ================= MOTION ================= */

void motion_init(void)
{
    gpio_config_t io_conf = {
        .pin_bit_mask = 1ULL << MOTION_PIN,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_DISABLE
    };
    gpio_config(&io_conf);
}

/* ================= HTTP HANDLER  ================= */

esp_err_t led_control_handler(httpd_req_t *req)
{
    char buf[20];
    int ret = httpd_req_recv(req, buf, sizeof(buf));
    if (ret <= 0)
        return ESP_FAIL;

    buf[ret] = '\0';

    if (strstr(buf, "on"))
    {
        gpio_set_level(LED_PIN, 1);
    }
    else if (strstr(buf, "off"))
    {
        gpio_set_level(LED_PIN, 0);
    }

    httpd_resp_send(req, "OK", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

/* ================= WEB SERVER  ================= */

void start_webserver()
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    httpd_handle_t server = NULL;

    if (httpd_start(&server, &config) == ESP_OK)
    {
        httpd_uri_t led_uri = {
            .uri       = "/led",
            .method    = HTTP_POST,
            .handler   = led_control_handler,
            .user_ctx  = NULL
        };
	ESP_LOGI("WEBSERVER", "Webserver started");

        httpd_register_uri_handler(server, &led_uri);
    }
}


/* ================= HTTP SEND ================= */

void send_data(int temp, int motion)
{
    char post_data[64];
/*    snprintf(post_data, sizeof(post_data),"{\"temp\":%d,\"motion\":%s}", temp, motion ? "DETECTED" : "NOT DETECTED");*/
    snprintf(post_data, sizeof(post_data),
         "{\"temp\":%d,\"motion\":%d}", temp, motion);


    esp_http_client_config_t config = {
        .url = SERVER_URL,
        .method = HTTP_METHOD_POST,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_post_field(client, post_data, strlen(post_data));

    esp_http_client_perform(client);
    esp_http_client_cleanup(client);

    printf("Sent: %s\n", post_data);
}

/* ================= TASK ================= */

void sensor_task(void *pv)
{
    int temp;

    while (1)
    {
        int motion = gpio_get_level(MOTION_PIN);

        if (dht_read(&temp))
        {
            printf("Temp: %d*C | Motion: %s\n",
			    temp,motion ? "DETECTED" : "NOT DETECTED");

            send_data(temp, motion);
        }
        else
        {
            printf("DHT read failed\n");
        }

        printf("----------------------\n");
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}

/* ================= MAIN ================= */

void app_main(void)
{
    motion_init();
    wifi_init();

    xEventGroupWaitBits(wifi_event_group,
                        WIFI_CONNECTED_BIT,
                        false,
                        true,
                        portMAX_DELAY);
    led_init();
    start_webserver();

    xTaskCreate(sensor_task, "sensor_task", 4096, NULL, 5, NULL);
}


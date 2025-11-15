#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "mqtt_client.h"
#include "esp_tls.h"       // ✅ Necesario para TLS/SSL
#include "driver/touch_pad.h"

// ===============================
// Configuración WiFi
// ===============================
#define WIFI_SSID "POCO F6 Pro"
#define WIFI_PASS "Popero432"

// ===============================
// Configuración MQTT (EMQX)
// ===============================
#define MQTT_BROKER_URI "mqtts://u68f9001.ala.us-east-1.emqxsl.com:8883"
#define MQTT_USERNAME "juangarcia"
#define MQTT_PASSWORD "admin1234"

// Topics MQTT
#define TOPIC_PUBLISH "uteq/esp32/touch"
#define TOPIC_SUBSCRIBE "uteq/esp32/control"

// ===============================
// Pines Touch (GPIO 13, 12, 14, 27)
// ===============================
#define TOUCH_UP TOUCH_PAD_NUM4      // GPIO 13
#define TOUCH_DOWN TOUCH_PAD_NUM5    // GPIO 12
#define TOUCH_LEFT TOUCH_PAD_NUM6    // GPIO 14
#define TOUCH_RIGHT TOUCH_PAD_NUM7   // GPIO 27

#define TOUCH_THRESHOLD_PERCENT 80
#define TOUCHPAD_FILTER_TOUCH_PERIOD 10

// ===============================
// Variables Globales
// ===============================
static const char *TAG = "MQTT_TOUCH";
static EventGroupHandle_t wifi_event_group;
static esp_mqtt_client_handle_t mqtt_client = NULL;
const int WIFI_CONNECTED_BIT = BIT0;

// ===============================
// Estructura para botones táctiles
// ===============================
typedef struct {
    touch_pad_t pad_num;
    const char *name;
    int gpio_num;
    uint16_t base_value;
    uint16_t threshold;
    bool last_state;
} touch_button_t;

// 4 botones táctiles
static touch_button_t buttons[] = {
    {TOUCH_UP, "ARRIBA", 13, 0, 0, false},
    {TOUCH_DOWN, "ABAJO", 12, 0, 0, false},
    {TOUCH_LEFT, "IZQUIERDA", 14, 0, 0, false},
    {TOUCH_RIGHT, "DERECHA", 27, 0, 0, false}
};

// ===============================
// Certificado PEM embebido
// ===============================
extern const uint8_t _binary_emqxsl_ca_pem_start[] asm("_binary_emqxsl_ca_pem_start");
extern const uint8_t _binary_emqxsl_ca_pem_end[] asm("_binary_emqxsl_ca_pem_end");

// ===============================
// WiFi Event Handler
// ===============================
static void wifi_event_handler(void* arg, esp_event_base_t event_base,
                                int32_t event_id, void* event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        ESP_LOGI(TAG, "WiFi desconectado, reconectando...");
        esp_wifi_connect();
        xEventGroupClearBits(wifi_event_group, WIFI_CONNECTED_BIT);
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t* event = (ip_event_got_ip_t*) event_data;
        ESP_LOGI(TAG, "✓ Conectado! IP:" IPSTR, IP2STR(&event->ip_info.ip));
        xEventGroupSetBits(wifi_event_group, WIFI_CONNECTED_BIT);
    }
}

// ===============================
// Inicializar WiFi
// ===============================
void wifi_init(void)
{
    wifi_event_group = xEventGroupCreate();

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL));

    wifi_config_t wifi_config = {
        .sta = {
            .ssid = WIFI_SSID,
            .password = WIFI_PASS,
        },
    };

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "WiFi iniciado. Conectando a %s...", WIFI_SSID);
}

// ===============================
// MQTT Event Handler
// ===============================
static void mqtt_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data)
{
    esp_mqtt_event_handle_t event = event_data;
    
    switch (event_id) {
        case MQTT_EVENT_CONNECTED:
            ESP_LOGI(TAG, "✓ MQTT Conectado al broker EMQX!");
            esp_mqtt_client_subscribe(mqtt_client, TOPIC_SUBSCRIBE, 0);
            ESP_LOGI(TAG, "Suscrito a: %s", TOPIC_SUBSCRIBE);
            break;
            
        case MQTT_EVENT_DISCONNECTED:
            ESP_LOGW(TAG, "MQTT Desconectado");
            break;
            
        case MQTT_EVENT_DATA:
            ESP_LOGI(TAG, "Mensaje recibido");
            ESP_LOGI(TAG, "  Topic: %.*s", event->topic_len, event->topic);
            ESP_LOGI(TAG, "  Data: %.*s", event->data_len, event->data);
            break;
            
        case MQTT_EVENT_ERROR:
            ESP_LOGE(TAG, "✗ MQTT Error");
            if (event->error_handle->error_type == MQTT_ERROR_TYPE_TCP_TRANSPORT) {
                ESP_LOGE(TAG, "Error de transporte TLS");
            }
            break;
            
        default:
            break;
    }
}

// ===============================
// Inicializar MQTT
// ===============================
void mqtt_init(void)
{
    esp_mqtt_client_config_t mqtt_cfg = {
        .broker = {
            .address.uri = MQTT_BROKER_URI,
            .verification.certificate = (const char *) _binary_emqxsl_ca_pem_start,
        },
        .credentials = {
            .username = MQTT_USERNAME,
            .authentication.password = MQTT_PASSWORD,
        },
    };

    mqtt_client = esp_mqtt_client_init(&mqtt_cfg);
    esp_mqtt_client_register_event(mqtt_client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
    esp_mqtt_client_start(mqtt_client);
    
    ESP_LOGI(TAG, "MQTT Cliente iniciado");
}

// ===============================
// Touch Pads
// ===============================
static bool is_touched(touch_button_t *btn)
{
    uint16_t value;
    touch_pad_read_filtered(btn->pad_num, &value);
    return (value < btn->threshold);
}

static void touch_pad_init_custom(void)
{
    ESP_LOGI(TAG, "Inicializando touch pads...");
    ESP_ERROR_CHECK(touch_pad_init());
    
    for (int i = 0; i < 4; i++) {
        ESP_ERROR_CHECK(touch_pad_config(buttons[i].pad_num, 0));
    }
    
    touch_pad_filter_start(TOUCHPAD_FILTER_TOUCH_PERIOD);
    
    ESP_LOGI(TAG, "Calibrando touch pads...");
    for (int i = 0; i < 4; i++) {
        uint32_t sum = 0;
        uint16_t value;
        
        for (int j = 0; j < 10; j++) {
            touch_pad_read_filtered(buttons[i].pad_num, &value);
            sum += value;
            vTaskDelay(pdMS_TO_TICKS(50));
        }
        
        buttons[i].base_value = sum / 10;
        buttons[i].threshold = (buttons[i].base_value * TOUCH_THRESHOLD_PERCENT) / 100;
        
        ESP_LOGI(TAG, "  %s (GPIO %d): base=%d, umbral=%d",
                 buttons[i].name, buttons[i].gpio_num, 
                 buttons[i].base_value, buttons[i].threshold);
    }
    
    ESP_LOGI(TAG, "✓ Touch pads listos (GPIO 13, 12, 14, 27)");
}

// ===============================
// Tarea principal de Touch
// ===============================
void touch_task(void *pvParameter)
{
    char message[150];
    
    ESP_LOGI(TAG, "Tarea touch iniciada. Esperando toques...");
    
    while (1) {
        for (int i = 0; i < 4; i++) {
            bool touched = is_touched(&buttons[i]);
            
            if (touched && !buttons[i].last_state) {
                snprintf(message, sizeof(message),
                         "{\"direccion\":\"%s\",\"gpio\":%d,\"estado\":\"pressed\"}",
                         buttons[i].name, buttons[i].gpio_num);
                
                printf("%s\n", buttons[i].name);
                
                if (mqtt_client != NULL) {
                    int msg_id = esp_mqtt_client_publish(mqtt_client, TOPIC_PUBLISH, message, 0, 0, 0);
                    ESP_LOGI(TAG, "👆 %s tocado! (GPIO %d) - msg_id=%d", 
                             buttons[i].name, buttons[i].gpio_num, msg_id);
                }
            }
            
            buttons[i].last_state = touched;
        }
        
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

// ===============================
// MAIN
// ===============================
void app_main(void)
{
    ESP_LOGI(TAG, "========================================");
    ESP_LOGI(TAG, "  ESP32 MQTT Touch Control - UTEQ");
    ESP_LOGI(TAG, "========================================");
    
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    touch_pad_init_custom();
    wifi_init();

    ESP_LOGI(TAG, "Esperando conexión WiFi...");
    xEventGroupWaitBits(wifi_event_group, WIFI_CONNECTED_BIT, false, true, portMAX_DELAY);

    mqtt_init();
    vTaskDelay(pdMS_TO_TICKS(3000));

    xTaskCreate(&touch_task, "touch_task", 4096, NULL, 5, NULL);

    ESP_LOGI(TAG, "========================================");
    ESP_LOGI(TAG, "Sistema listo. Toca los sensores:");
    ESP_LOGI(TAG, "  - GPIO 13: ARRIBA");
    ESP_LOGI(TAG, "  - GPIO 12: ABAJO");
    ESP_LOGI(TAG, "  - GPIO 14: IZQUIERDA");
    ESP_LOGI(TAG, "  - GPIO 27: DERECHA");
    ESP_LOGI(TAG, "========================================");
}

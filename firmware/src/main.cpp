#include <stdio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <driver/gpio.h>
#include <esp_log.h>
#include <sdkconfig.h>
#include <driver/gpio.h>
#include <Arduino.h>
#include <ArduinoJson.h>
#include <esp_system.h>
#include "mqtt.hpp"
#include "dht_sensor.hpp"
#include "lead-battery_inferencing.h"

#include "wifi.hpp"
#include "oled.hpp"
#include "ina219.hpp"

#define uS_TO_S_FACTOR 1000000ULL
#define TIME_TO_SLEEP  5
#define TX_CYCLES 5
#define PRG_PIN 0

float features[EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE];
constexpr float USABLE_CAPACITY_MAH = 10811.4f;
constexpr float CUTOFF_VOLTAGE      = 10.5f;
constexpr uint32_t SAMPLE_INTERVAL_MS = 5000;
size_t sample_idx = 0;
bool initialized = false;
float remaining_mah = 0.0f;
float boot_soc = 0;
uint32_t last_sample_ms = 0;

/* ============ WIFI CONFIGS ===================*/ 
const char* ap_ssid = ENV_WIFI_AP_SSID;
const char* ap_pwd = ENV_WIFI_AP_PWD;
const char* ssid = ENV_WIFI_SSID;
const char* password = ENV_WIFI_PASS;

Wifi *wifi_client;
MQTT *mqtt_client;

/* ============ BROKER CONFIGS ===================*/ 
const char *broker_user = ENV_BROKER_USER;
const char *broker_password = ENV_BROKER_PASS;
const char *broker_addr = ENV_BROKER_ADDR;
const int broker_port = atoi(ENV_BROKER_PORT);

const char *client_id = ENV_BROKER_CLIENT_ID;
const char *mqtt_topic = ENV_BROKER_TOPIC;

/* ============ CLOCK CONFIGS ===================*/ 
unsigned long epochTime; 

/* ================= OLED CONFIGS ===============*/

#define OLED_SDA  (gpio_num_t)  17
#define OLED_SCL  (gpio_num_t)  18
#define OLED_RST  (gpio_num_t)  21
#define VEXT_PIN  (gpio_num_t)  36
#define WIDTH  128
#define HEIGHT 64

OLED *display;

/*  ==============  I2C Config ================o */

#define I2C_SDA (gpio_num_t) 41
#define I2C_SCL (gpio_num_t) 42

TwoWire *i2c_channel = new TwoWire(1);

/* ============ SENSOR CONFIGS ===================*/ 

#define DHT_PIN (gpio_num_t) 38

const char *dht_temp_id = ENV_DHT_TEMP_ID;
const char *voltmeter_id = ENV_VOLTMETER_ID;
const char *amperimeter_id = ENV_AMPERIMETER_ID;
const char *wattmeter_id = ENV_WATTMETER_ID;

INA219 *power_sensor;
PowerInfo power_info;
DHTSensor *dht_sensor;
DHTInfo dht_reading;


/* ============ MISC VARIABLES ===================*/ 

JsonDocument doc;
SemaphoreHandle_t global_lock;
char msg_buffer[1024]; 

const char *ntp_server = "pool.ntp.org";
volatile bool data_loop_running = false;
volatile bool is_display_enabled = false;

time_t get_ntp_time() {
    time_t now;
    struct tm timeinfo;
    configTime(0, 0, ntp_server);
    while(!getLocalTime(&timeinfo)) {
        Serial.println("Failed to obtain time");
        delay(300);
    }
    time(&now);
    return now;
};

String get_time_formatted(time_t timestamp) {
    struct tm *t = localtime(&timestamp);
    char buf[20];
    strftime(buf, sizeof(buf), "%d/%m/%y %H:%M", t);
    return String(buf);
}

void setup_i2c() {
    if (!i2c_channel->begin(I2C_SDA, I2C_SCL)) {
        Serial.println("Cannot initialize custom bmp I2C Channel");
    };
    i2c_channel->setTimeout(100);
}

void setup_sensors() {
    power_sensor = new INA219(i2c_channel);
    dht_sensor = new DHTSensor(DHT_PIN, DHT_MODEL_DHT22);
}

void setup_network() {
    wifi_client = new Wifi((char *)ssid, (char *)password, (char *)ap_ssid, (char *)ap_pwd);
    mqtt_client = new MQTT(wifi_client, (char *)broker_addr, broker_port, (char *)broker_user, (char *)broker_password);
}

void setup_display() {
    display = new OLED(OLED_SDA, OLED_SCL, OLED_RST, VEXT_PIN, WIDTH, HEIGHT);
    display->begin();
}

void read_sensors() {
    time_t current_time = 0; // get_ntp_time();
    power_info = power_sensor->read();

    JsonObject voltmeter_data = doc[voltmeter_id].to<JsonObject>();
    voltmeter_data["timestamp"] = current_time;
    voltmeter_data["value"] = power_info.voltage;

    JsonObject amperimeter_data = doc[amperimeter_id].to<JsonObject>();
    amperimeter_data["timestamp"] = current_time;
    amperimeter_data["value"] = power_info.current;

    JsonObject wattmeter_data = doc[wattmeter_id].to<JsonObject>();
    wattmeter_data["timestamp"] = current_time;
    wattmeter_data["value"] = power_info.power;

    dht_reading = dht_sensor->read();
    JsonObject dht_data = doc[dht_temp_id].to<JsonObject>();
    dht_data["timestamp"] = current_time;
    dht_data["value"] = dht_reading.temperature;

    doc.shrinkToFit();
}

float run_boot_soc_inference() {
    signal_t signal;
    if (numpy::signal_from_buffer(features, EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE, &signal) != 0) {
        return 50.0f;
    }

    ei_impulse_result_t result = { 0 };
    if (run_classifier(&signal, &result, false) != EI_IMPULSE_OK) {
        return 50.0f;
    }

    // Clamp predicted SoC safely between 0% and 100%
    float soc = result.classification[0].value;
    return constrain(soc, 0.0f, 100.0f);
}

void data_loop(void *pvParameters) {
    // while(true) {
       // if (xSemaphoreTake(global_lock, portMAX_DELAY) == pdTRUE) {
            read_sensors();
            uint32_t now = millis();
            if (now - last_sample_ms < SAMPLE_INTERVAL_MS) {
                return;
            }
            uint32_t dt_ms = now - last_sample_ms;
            last_sample_ms = now;
            float voltage = doc[voltmeter_id]["value"].as<float>();
            float current_ma = doc[amperimeter_id]["value"].as<float>();
            float v_comp     = voltage + (current_ma * 0.001 * 1.41);
            float temp_c     = doc[dht_temp_id]["value"].as<float>();

            if (!initialized) {
                features[EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE - 3] = v_comp;
                features[EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE - 2] = current_ma;
                features[EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE - 1] = temp_c;
                boot_soc = run_boot_soc_inference();
                remaining_mah = (boot_soc / 100.0f) * USABLE_CAPACITY_MAH;
                initialized = true;
                Serial.printf("Cold-boot ML estimate with V=%.2f, I=%.2f, T=%.2f: %.2f%% (%.2f mAh)\n", v_comp, current_ma, temp_c, boot_soc, remaining_mah);
                return;
            } else {
                memmove(features, features + 3, (EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE - 3) * sizeof(float));
                features[EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE - 3] = v_comp;
                features[EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE - 2] = current_ma;
                features[EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE - 1] = temp_c;
                boot_soc = run_boot_soc_inference();
                remaining_mah = (boot_soc / 100.0f) * USABLE_CAPACITY_MAH;
                Serial.printf("ML estimate with V=%.2f, I=%.2f, T=%.2f: %.2f%% (%.2f mAh)\n", v_comp, current_ma, temp_c, boot_soc, remaining_mah);

            }
            if (doc[voltmeter_id]["value"].is<float>()) {
                display->display_message(
                    // "Time: " + get_time_formatted(doc[voltmeter_id]["timestamp"])
                    "\nV: " + String(v_comp, 2) + " V"
                    + " A: " + String(current_ma, 2) + " mA"
                    + "\nBat: " + boot_soc + " - " + remaining_mah
                    + "\nTemp: " + String(doc[dht_temp_id]["value"].as<String>()) + " ºC"
                );

            // serializeJsonPretty(doc, Serial);
            // if (mqtt_client != nullptr) {
            //     serializeJson(doc, msg_buffer);
            //     mqtt_client->publish((char *)mqtt_topic, msg_buffer);
            // }
            }
         //   xSemaphoreGive(global_lock);
        // }
        delay(1000);
    // }
}
void setup(){
    global_lock = xSemaphoreCreateMutex();
    Serial.begin(115200);
    Serial.println("Metereolog Battery monitor Starting...");
    setup_display();
    display->display_message("Metereolog Weather Station\nARU 01 Starting...");
    try {
        setup_i2c();
        // setup_network();
        setup_sensors();
    } catch (const std::runtime_error& error) {
        display->display_message(error.what());
        esp_restart();
    }
    pinMode(PRG_PIN, INPUT_PULLUP);
    display->display_message("Configured!");
    // xTaskCreatePinnedToCore(
    //   data_loop,   /* Task function */
    //   "Data Loop", /* Name for debugging */
    //   4096,           /* Stack depth in bytes */
    //   NULL,           /* Pass input parameters */
    //   1,              /* Task priority */
    //   NULL,           /* Task handle */
    //   1               /* Core ID (0 or 1) */
    // );
};



void loop() {
    data_loop(NULL);
    // if (xSemaphoreTake(global_lock, portMAX_DELAY) == pdTRUE) {
       // xSemaphoreGive(global_lock);
    // }
    delay(000);
}


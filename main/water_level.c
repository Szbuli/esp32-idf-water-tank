#include "water_level.h"
#include <math.h>
#include <stdio.h>
#include <stdbool.h>
#include "mqtt_topics.h"
#include "mqtt.h"
#include "esp_log.h"
#include "memory.h"

#define LPF_ALPHA 0.3f

// Home Assistant sets a sensor to unknown when it receives this payload
#define UNKNOWN_PAYLOAD "None"

static float filteredDistanceCm = 0.0f;
static bool filterInitialized = false;

static int sensorHeight = 0;
static int maxWaterLevel = 0;
static float tankFootPrint = 0.0f;

static const char* TAG = "water-level";

const char* SENSOR_HEIGHT_KEY = "sensor-height";
const char* MAX_WATER_LEVEL_KEY = "max-water-level";
const char* TANK_FOOTPRINT_KEY = "tank-footprint";

static int tankFootprintToStorage(float value) {
    return (int)lroundf(value * 10000);
}

static float tankFootprintFromStorage() {
    int tankFootprintRaw = readMemory(TANK_FOOTPRINT_KEY);
    return tankFootprintRaw / 10000.0f;
}

void water_level_init() {
    maxWaterLevel = readMemory(MAX_WATER_LEVEL_KEY);
    sensorHeight = readMemory(SENSOR_HEIGHT_KEY);
    tankFootPrint = tankFootprintFromStorage();

    ESP_LOGI(TAG, "maxWaterLevel: %d", maxWaterLevel);
    ESP_LOGI(TAG, "sensorHeight: %d", sensorHeight);
    ESP_LOGI(TAG, "tankFootPrint: %.4f m^2", tankFootPrint);

    filterInitialized = false;
}

static float low_pass_filter(float newValue) {
    if (!filterInitialized) {
        // start from the first measurement, otherwise the level converges from 0 for minutes
        filteredDistanceCm = newValue;
        filterInitialized = true;
    }
    else {
        filteredDistanceCm = LPF_ALPHA * newValue + (1.0f - LPF_ALPHA) * filteredDistanceCm;
    }
    return filteredDistanceCm;
}

void water_level_update(int distance_mm) {
    float distanceCmFiltered = low_pass_filter(distance_mm / 10.0f);
    int distanceCm = (int)roundf(distanceCmFiltered);
    ESP_LOGI(TAG, "distance: %d cm (median: %d mm, filtered: %.2f cm)", distanceCm, distance_mm, distanceCmFiltered);

    float currentWaterHeight = sensorHeight - distanceCmFiltered;

    int waterLevelInPercentage = 0;
    if (maxWaterLevel > 0) {
        waterLevelInPercentage = (int)roundf(currentWaterHeight * 100 / maxWaterLevel);
    }
    ESP_LOGV(TAG, "waterLevelInPercentage: %d", waterLevelInPercentage);
    char waterLevelStr[12];
    snprintf(waterLevelStr, sizeof(waterLevelStr), "%d", waterLevelInPercentage);
    esp_mqtt_client_enqueue(mqtt_client, MQTT_WATER_LEVEL_TOPIC, waterLevelStr, 0, 0, 0, true);

    char distanceStr[12];
    snprintf(distanceStr, sizeof(distanceStr), "%d", distanceCm);
    esp_mqtt_client_enqueue(mqtt_client, MQTT_SENSOR_MEASURED_DISTANCE_TOPIC, distanceStr, 0, 0, 0, true);

    if (tankFootPrint > 0 && maxWaterLevel > 0) {
        float tankVolumeM3 = tankFootPrint * (maxWaterLevel / 100.0f);
        float currentVolumeM3 = tankFootPrint * (fmaxf(currentWaterHeight, 0.0f) / 100.0f);
        ESP_LOGI(TAG, "Tank max capacity: %.3f m^3, current: %.3f m^3", tankVolumeM3, currentVolumeM3);
        char tankCurrentVolumeStr[16];
        snprintf(tankCurrentVolumeStr, sizeof(tankCurrentVolumeStr), "%.3f", currentVolumeM3);
        esp_mqtt_client_enqueue(mqtt_client, MQTT_WATER_TANK_CURRENT_VOLUME_TOPIC, tankCurrentVolumeStr, 0, 0, 0, true);
    }
}

void water_level_set_unknown() {
    ESP_LOGE(TAG, "no valid measurement from the sensor, water level is unknown");
    filterInitialized = false;
    esp_mqtt_client_enqueue(mqtt_client, MQTT_WATER_LEVEL_TOPIC, UNKNOWN_PAYLOAD, 0, 0, 0, true);
    esp_mqtt_client_enqueue(mqtt_client, MQTT_SENSOR_MEASURED_DISTANCE_TOPIC, UNKNOWN_PAYLOAD, 0, 0, 0, true);
    esp_mqtt_client_enqueue(mqtt_client, MQTT_WATER_TANK_CURRENT_VOLUME_TOPIC, UNKNOWN_PAYLOAD, 0, 0, 0, true);
}

void persistSensorHeight(int newSensorHeight) {
    ESP_LOGI(TAG, "persistSensorHeight: %d", newSensorHeight);
    persistMemory(SENSOR_HEIGHT_KEY, newSensorHeight);
    sensorHeight = newSensorHeight;
}

void persistMaxWaterLevel(int newMaxWaterLevel) {
    ESP_LOGI(TAG, "persistMaxWaterLevel: %d", newMaxWaterLevel);
    persistMemory(MAX_WATER_LEVEL_KEY, newMaxWaterLevel);
    maxWaterLevel = newMaxWaterLevel;
}

void persistTankFootprint(float tankFootprint) {
    ESP_LOGI(TAG, "persistTankFootprint: %f", tankFootprint);
    persistMemory(TANK_FOOTPRINT_KEY, tankFootprintToStorage(tankFootprint));
    tankFootPrint = tankFootprint;
}

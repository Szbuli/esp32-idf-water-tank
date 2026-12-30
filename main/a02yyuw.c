#include <stdbool.h>
#include <stdlib.h>
#include "water_level.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_err.h"

#include "a02yyuw.h"

#define BUF_SIZE (1024)
#define SENSOR_READ_FREQUENCY_MS 30 * 1000

// the sensor sends a frame every 100-300 ms
#define MEASURE_TIMEOUT_MS 500

// each cycle takes the median of a quick burst of measurements
#define BURST_SAMPLES 5
#define BURST_MIN_SAMPLES 3
#define BURST_MAX_ATTEMPTS 10

// report the level as unknown after this many failed cycles in a row
#define MAX_FAILED_CYCLES 3

static const char* TAG = "a02yyuw";

int distance;
static int rawDistance = -1; // last distance with a valid checksum, even if out of range

bool _checkSum(unsigned char data[]) {
    return ((data[0] + data[1] + data[2]) & 0x00FF) == data[3];
}

int measure() {
    unsigned char data[4] = {};
    int i = 0;
    unsigned int meassuredDistance;

    uart_flush(A02YYUW_UART_PORT);

    TickType_t start = xTaskGetTickCount();

    while (i < 4) {
        if (xTaskGetTickCount() - start > pdMS_TO_TICKS(MEASURE_TIMEOUT_MS)) {
            return DistanceSensor_A02YYUW_MEASSUREMENT_STATUS_ERROR_SERIAL;
        }

        if (uart_read_bytes(A02YYUW_UART_PORT, &data[i], 1, pdMS_TO_TICKS(20)) != 1) {
            continue;
        }

        // wait for the start of a frame
        if (data[0] == SERIAL_HEAD_DATA) {
            i++;
        }
    }

    if (!_checkSum(data)) {
        return DistanceSensor_A02YYUW_MEASSUREMENT_STATUS_ERROR_CHECK_SUM;
    }

    meassuredDistance = ((data[1] << 8) + data[2]);
    rawDistance = meassuredDistance;

    ESP_LOGV(TAG, "dist: %d", meassuredDistance);

    if (meassuredDistance < MIN_DISTANCE) {
        return DistanceSensor_A02YYUW_MEASSUREMENT_STATUS_ERROR_MIN_LIMIT;
    }

    if (meassuredDistance > MAX_DISTANCE) {
        return DistanceSensor_A02YYUW_MEASSUREMENT_STATUS_ERROR_MAX_LIMIT;
    }

    distance = meassuredDistance;

    return DistanceSensor_A02YYUW_MEASSUREMENT_STATUS_OK;
}

static int compareInt(const void* a, const void* b) {
    return *(const int*)a - *(const int*)b;
}

static bool measureMedian(int* medianMm) {
    int samples[BURST_SAMPLES];
    int count = 0;
    int measurementStatus = DistanceSensor_A02YYUW_MEASSUREMENT_STATUS_OK;
    int silent = 0, badChecksum = 0, tooClose = 0, tooFar = 0;

    for (int attempt = 0; attempt < BURST_MAX_ATTEMPTS && count < BURST_SAMPLES; attempt++) {
        measurementStatus = measure();
        if (measurementStatus == DistanceSensor_A02YYUW_MEASSUREMENT_STATUS_OK) {
            samples[count++] = distance;
        }
        silent += measurementStatus == DistanceSensor_A02YYUW_MEASSUREMENT_STATUS_ERROR_SERIAL;
        badChecksum += measurementStatus == DistanceSensor_A02YYUW_MEASSUREMENT_STATUS_ERROR_CHECK_SUM;
        tooClose += measurementStatus == DistanceSensor_A02YYUW_MEASSUREMENT_STATUS_ERROR_MIN_LIMIT;
        tooFar += measurementStatus == DistanceSensor_A02YYUW_MEASSUREMENT_STATUS_ERROR_MAX_LIMIT;
    }

    if (count < BURST_MIN_SAMPLES) {
        ESP_LOGW(TAG, "only %d valid measurements, no data: %d, bad checksum: %d, too close: %d, too far: %d, last raw distance: %d mm",
            count, silent, badChecksum, tooClose, tooFar, rawDistance);
        return false;
    }

    qsort(samples, count, sizeof(samples[0]), compareInt);
    *medianMm = samples[count / 2];
    return true;
}

void loopA02yyuw(void* arg) {
    int failedCycles = 0;

    vTaskDelay(pdMS_TO_TICKS(3000));
    while (1) {
        int medianMm;

        if (measureMedian(&medianMm)) {
            failedCycles = 0;
            water_level_update(medianMm);
        }
        else if (failedCycles < MAX_FAILED_CYCLES && ++failedCycles == MAX_FAILED_CYCLES) {
            water_level_set_unknown();
        }

        vTaskDelay(pdMS_TO_TICKS(SENSOR_READ_FREQUENCY_MS));
    }
}

void initA02yyuw() {
    uart_config_t uart_config = {
        .baud_rate = A02YYUW_SERIAL_BAUD_RATE,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    int intr_alloc_flags = 0;

    ESP_ERROR_CHECK(uart_driver_install(A02YYUW_UART_PORT, BUF_SIZE * 2, 0, 0, NULL, intr_alloc_flags));
    ESP_ERROR_CHECK(uart_param_config(A02YYUW_UART_PORT, &uart_config));
    ESP_ERROR_CHECK(uart_set_pin(A02YYUW_UART_PORT, A02YYUW_SERIAL_PIN_TX, A02YYUW_SERIAL_PIN_RX, -1, -1));

    water_level_init();
    xTaskCreate(loopA02yyuw, "a02yyuw", 4096, NULL, 2, NULL);
}

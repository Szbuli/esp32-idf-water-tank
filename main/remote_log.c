#include "remote_log.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "esp_log.h"

#define MAX_LINE 200

// keeps the end of the log in memory, the serial output is unchanged
static char ring[REMOTE_LOG_SIZE];
static uint32_t written = 0;
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static vprintf_like_t serialOutput = NULL;

static int log_to_ring(const char* format, va_list args) {
    char line[MAX_LINE];
    va_list copy;
    va_copy(copy, args);
    int length = vsnprintf(line, sizeof(line), format, copy);
    va_end(copy);

    if (length >= (int)sizeof(line)) {
        length = sizeof(line) - 1;
        line[length - 1] = '\n';
    }

    portENTER_CRITICAL(&lock);
    for (int i = 0; i < length; i++) {
        ring[written % REMOTE_LOG_SIZE] = line[i];
        written++;
    }
    portEXIT_CRITICAL(&lock);

    return serialOutput(format, args);
}

void remote_log_init() {
    serialOutput = esp_log_set_vprintf(log_to_ring);
}

size_t remote_log_read(uint32_t from, char* out, uint32_t* next) {
    size_t length;

    portENTER_CRITICAL(&lock);
    uint32_t oldest = written > REMOTE_LOG_SIZE ? written - REMOTE_LOG_SIZE : 0;
    // a position from before a restart can be ahead of the log
    if (from < oldest || from > written) {
        from = oldest;
    }
    length = written - from;
    size_t start = from % REMOTE_LOG_SIZE;
    size_t untilEnd = REMOTE_LOG_SIZE - start;
    if (length <= untilEnd) {
        memcpy(out, ring + start, length);
    }
    else {
        memcpy(out, ring + start, untilEnd);
        memcpy(out + untilEnd, ring, length - untilEnd);
    }
    *next = written;
    portEXIT_CRITICAL(&lock);

    return length;
}

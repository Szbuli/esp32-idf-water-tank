#pragma once

#include <stddef.h>
#include <stdint.h>

#define REMOTE_LOG_SIZE (8 * 1024)

void remote_log_init();
// Copies the log from the given position, or from the oldest available one if that is already overwritten.
// Returns the number of bytes copied, *next is the position to continue from.
size_t remote_log_read(uint32_t from, char* out, uint32_t* next);

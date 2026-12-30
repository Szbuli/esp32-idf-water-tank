#pragma once

#include <stdbool.h>

// call before anything that can block or crash, so a broken update is always rolled back
void ota_init();
// a new firmware is only kept if it can connect to MQTT
void ota_set_mqtt_connected(bool connected);
void ota_start_server();

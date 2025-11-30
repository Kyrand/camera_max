#ifndef WIFI_H
#define WIFI_H

#include "esp_err.h"
#include <stdbool.h>

/**
 * Initialize WiFi in station mode.
 * Must be called before wifi_connect().
 */
esp_err_t wifi_init(void);

/**
 * Connect to the configured WiFi network.
 * Blocks until connected or max retries exceeded.
 * @return ESP_OK on success, ESP_FAIL on connection failure
 */
esp_err_t wifi_connect(void);

/**
 * Disconnect from WiFi and stop the station.
 */
void wifi_disconnect(void);

/**
 * Check if currently connected to WiFi.
 */
bool wifi_is_connected(void);

#endif // WIFI_H

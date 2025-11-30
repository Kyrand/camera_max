#ifndef HTTP_CLIENT_H
#define HTTP_CLIENT_H

#include "esp_err.h"
#include <stddef.h>
#include <stdint.h>

/**
 * Upload a JPEG image to the image server.
 * @param image_data Pointer to JPEG image data
 * @param image_len Length of image data in bytes
 * @return ESP_OK on success, ESP_FAIL on error
 */
esp_err_t http_upload_image(const uint8_t *image_data, size_t image_len);

#endif // HTTP_CLIENT_H

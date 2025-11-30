#ifndef CAMERA_H
#define CAMERA_H

#include "esp_err.h"
#include "esp_camera.h"
#include <stddef.h>

/**
 * Initialize the camera.
 * @return ESP_OK on success
 */
esp_err_t camera_init(void);

/**
 * Capture a JPEG image.
 * @param out_buf Pointer to store the image buffer (caller must call camera_return_fb())
 * @param out_len Pointer to store the image size in bytes
 * @return ESP_OK on success
 */
esp_err_t camera_capture(uint8_t **out_buf, size_t *out_len);

/**
 * Return the frame buffer after use.
 * Must be called after camera_capture() when done with the image.
 */
void camera_return_fb(void);

/**
 * Deinitialize the camera.
 */
void camera_deinit(void);

/**
 * Turn LED flash on or off.
 */
void camera_set_flash(bool on);

#endif // CAMERA_H

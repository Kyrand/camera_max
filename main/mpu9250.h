#ifndef MPU9250_H
#define MPU9250_H

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

/**
 * Initialize I2C and MPU-9250.
 * Call this AFTER disabling WoM interrupt on wake from deep sleep.
 */
esp_err_t mpu9250_init(void);

/**
 * Disable Wake-on-Motion interrupt.
 * MUST be called immediately after waking from deep sleep,
 * BEFORE any other I2C communication.
 * This releases SCL so it can function as I2C clock.
 */
esp_err_t mpu9250_disable_wom(void);

/**
 * Enable Wake-on-Motion interrupt.
 * Call this before entering deep sleep.
 * The MPU-9250 will pull SCL low when motion is detected.
 * @param threshold_mg Motion threshold in milli-g (recommended: 50-200)
 */
esp_err_t mpu9250_enable_wom(uint16_t threshold_mg);

/**
 * Read accelerometer data.
 * @param x, y, z Pointers to store acceleration in mg
 */
esp_err_t mpu9250_read_accel(int16_t *x, int16_t *y, int16_t *z);

/**
 * Check if motion was detected (reads interrupt status).
 */
bool mpu9250_motion_detected(void);

/**
 * Read interrupt status register.
 * @param status Pointer to store INT_STATUS value
 */
esp_err_t mpu9250_read_int_status(uint8_t *status);

/**
 * Enable Wake-on-Motion for polling mode (no interrupt pin output).
 * Call this before entering deep sleep when using timer-based polling.
 * The MPU will set the WOM bit in INT_STATUS when motion is detected,
 * but won't drive the interrupt pin (avoiding GPIO conflicts).
 * @param threshold_mg Motion threshold in milli-g (recommended: 50-200)
 */
esp_err_t mpu9250_enable_wom_polling(uint16_t threshold_mg);

/**
 * Quick check if motion was detected (for polling mode).
 * Initializes I2C, reads INT_STATUS, deinitializes I2C.
 * Designed for minimal wake time during polling.
 * @param motion_detected Output: true if WOM interrupt flag is set
 * @return ESP_OK on success, error code on I2C failure
 */
esp_err_t mpu9250_quick_motion_check(bool *motion_detected);

/**
 * Deinitialize I2C bus.
 * Call before enabling WoM and entering deep sleep.
 */
void mpu9250_deinit(void);

#endif // MPU9250_H

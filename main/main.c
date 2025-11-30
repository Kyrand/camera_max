#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "driver/gpio.h"
#include "driver/rtc_io.h"

#include "wifi.h"
#include "camera.h"
#include "http_client.h"
#include "mpu9250.h"

static const char *TAG = "main";

// RTC memory survives deep sleep but resets on power cycle
RTC_DATA_ATTR static uint32_t s_boot_count = 0;
RTC_DATA_ATTR static uint32_t s_consecutive_failures = 0;
RTC_DATA_ATTR static uint32_t s_rapid_wake_count = 0;  // Count rapid EXT0 wakes
#define MAX_CONSECUTIVE_FAILURES 3
#define EXTENDED_SLEEP_MINUTES 5
#define MAX_RAPID_WAKES 3  // After this many rapid wakes, use timer sleep

// RTC memory for polling mode
#ifdef CONFIG_MOTION_USE_TIMER_POLLING
RTC_DATA_ATTR static bool s_wom_configured = false;  // Track if MPU is configured for WoM
RTC_DATA_ATTR static uint32_t s_poll_count = 0;      // Number of polls since last motion
RTC_DATA_ATTR static bool s_mpu_available = true;    // Assume MPU works until proven otherwise
RTC_DATA_ATTR static uint32_t s_fallback_counter = 0; // Counter for timer-only mode
#define FALLBACK_CAPTURE_INTERVAL 150  // In timer-only mode, capture every N wakes (150*2s = 5min)
#endif

// Wake GPIO (SCL line - MPU9250 pulls low on motion)
#define WAKE_GPIO CONFIG_I2C_SCL_GPIO

static void enter_deep_sleep(void)
{
    ESP_LOGI(TAG, "Preparing for deep sleep...");

    // Enable Wake-on-Motion - MPU9250 will pull SCL low when motion detected
    // Note: mpu9250_enable_wom() will reinit I2C if needed
    esp_err_t wom_err = mpu9250_enable_wom(CONFIG_MOTION_THRESHOLD_MG);
    if (wom_err != ESP_OK) {
        // WoM setup failed (likely GPIO conflict after wake from timer sleep)
        // Fall back to timer-based sleep to allow system to recover
        ESP_LOGW(TAG, "WoM setup failed (%s) - using timer sleep for recovery", esp_err_to_name(wom_err));
        mpu9250_deinit();
        esp_sleep_enable_timer_wakeup(30 * 1000000ULL);  // 30 second timer
        ESP_LOGI(TAG, "Entering timer-based sleep (30s) for recovery");
        esp_deep_sleep_start();
        return;
    }

    // Give MPU9250 time to settle and take a stable reference sample
    // This is critical - without this delay, the WoM can trigger immediately
    ESP_LOGI(TAG, "Waiting 500ms for MPU9250 WoM to settle...");
    vTaskDelay(pdMS_TO_TICKS(500));

    // Clear interrupt again after settling
    uint8_t int_status;
    // Try reading INT_STATUS multiple times to ensure it's clear
    for (int i = 0; i < 3; i++) {
        if (mpu9250_read_int_status(&int_status) == ESP_OK) {
            ESP_LOGI(TAG, "INT_STATUS after settle[%d]: 0x%02X", i, int_status);
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }

    // Deinitialize I2C after configuring WoM
    mpu9250_deinit();

    // Reset GPIO13 to clean state (removes any I2C driver config)
    gpio_reset_pin(WAKE_GPIO);

    // Configure GPIO13 using RTC GPIO APIs exclusively for deep sleep wake
    // This is critical - digital GPIO APIs don't persist through deep sleep
    rtc_gpio_init(WAKE_GPIO);
    rtc_gpio_set_direction(WAKE_GPIO, RTC_GPIO_MODE_INPUT_ONLY);
    rtc_gpio_pullup_en(WAKE_GPIO);
    rtc_gpio_pulldown_dis(WAKE_GPIO);

    // Small delay to let GPIO settle after configuration
    vTaskDelay(pdMS_TO_TICKS(100));

    // Check GPIO level - must be HIGH before we can use it as wake source
    int gpio_level = rtc_gpio_get_level(WAKE_GPIO);
    ESP_LOGI(TAG, "GPIO%d level after RTC config: %d (must be 1/HIGH)", WAKE_GPIO, gpio_level);
    if (gpio_level == 0) {
        ESP_LOGW(TAG, "WARNING: GPIO%d is LOW - INT asserted or pull-up not working!", WAKE_GPIO);
        ESP_LOGW(TAG, "Will enter extended timer sleep instead of motion wake");
        // Don't use ext0 wake if GPIO is already low - use timer instead
        esp_sleep_enable_timer_wakeup(60 * 1000000ULL);  // 60 second timer
        ESP_LOGI(TAG, "Entering timer-based sleep (60s) due to GPIO issue");
        esp_deep_sleep_start();
        return;
    }

    // Configure GPIO13 (SCL) as ext0 wake source
    // Wake on low level (MPU9250 pulls low on motion)
    ESP_ERROR_CHECK(esp_sleep_enable_ext0_wakeup(WAKE_GPIO, 0));

    // Isolate unused RTC GPIOs to reduce current leakage
    rtc_gpio_isolate(GPIO_NUM_12);

    ESP_LOGI(TAG, "Entering deep sleep - waiting for motion on GPIO %d", WAKE_GPIO);

    // Enter deep sleep
    esp_deep_sleep_start();

    // Never reaches here
}

#ifdef CONFIG_MOTION_USE_TIMER_POLLING
// Forward declarations for polling mode
static void handle_motion_wake_polling(void);
static void handle_power_on_polling(void);

static void enter_deep_sleep_polling(void)
{
    ESP_LOGI(TAG, "Preparing for timer-based deep sleep (polling mode)...");

    // If MPU is available, try to configure WoM
    if (s_mpu_available && !s_wom_configured) {
        esp_err_t err = mpu9250_enable_wom_polling(CONFIG_MOTION_THRESHOLD_MG);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "WoM polling setup failed (%s), using timer sleep anyway",
                     esp_err_to_name(err));
        } else {
            s_wom_configured = true;
            ESP_LOGI(TAG, "MPU configured for WoM polling");
        }
    } else if (s_wom_configured) {
        ESP_LOGI(TAG, "MPU already configured for WoM polling");
    } else {
        // MPU not available - timer-only mode
        ESP_LOGI(TAG, "Timer-only mode (no MPU), counter=%lu/%d",
                 (unsigned long)s_fallback_counter, FALLBACK_CAPTURE_INTERVAL);
    }

    // Deinitialize I2C before sleep
    mpu9250_deinit();

    // Configure timer wake (no GPIO wake source needed)
    uint64_t sleep_us = CONFIG_MOTION_POLL_INTERVAL_MS * 1000ULL;
    esp_sleep_enable_timer_wakeup(sleep_us);

    ESP_LOGI(TAG, "Entering deep sleep, will poll in %d ms", CONFIG_MOTION_POLL_INTERVAL_MS);
    esp_deep_sleep_start();

    // Never reaches here
}

static void handle_poll_wake(void)
{
    s_poll_count++;

    // If MPU is not available, use timer-only fallback mode
    if (!s_mpu_available) {
        s_fallback_counter++;
        ESP_LOGI(TAG, "Timer-only wake #%lu (capture in %lu wakes)",
                 (unsigned long)s_fallback_counter,
                 (unsigned long)(FALLBACK_CAPTURE_INTERVAL - (s_fallback_counter % FALLBACK_CAPTURE_INTERVAL)));

        if (s_fallback_counter >= FALLBACK_CAPTURE_INTERVAL) {
            ESP_LOGI(TAG, "=== Timer capture interval reached ===");
            s_fallback_counter = 0;
            handle_motion_wake_polling();  // Reuse capture sequence
        } else {
            enter_deep_sleep_polling();
        }
        return;
    }

    ESP_LOGI(TAG, "Poll wake #%lu - checking for motion...", (unsigned long)s_poll_count);

    bool motion_detected = false;
    esp_err_t err = mpu9250_quick_motion_check(&motion_detected);

    if (err != ESP_OK) {
        // I2C failure - MPU may need reconfiguration
        ESP_LOGW(TAG, "Motion check failed (%s), will reconfigure on next wake",
                 esp_err_to_name(err));
        s_wom_configured = false;
        s_consecutive_failures++;

        if (s_consecutive_failures >= MAX_CONSECUTIVE_FAILURES) {
            ESP_LOGW(TAG, "MPU not responding after %lu attempts - switching to timer-only mode",
                     (unsigned long)s_consecutive_failures);
            s_mpu_available = false;
            s_consecutive_failures = 0;
            s_fallback_counter = 0;
            // Take a photo immediately as this is essentially a mode change
            handle_motion_wake_polling();
            return;
        }

        enter_deep_sleep_polling();
        return;
    }

    // Reset failure counter on successful I2C
    s_consecutive_failures = 0;

    if (motion_detected) {
        ESP_LOGI(TAG, "=== Motion detected after %lu polls ===", (unsigned long)s_poll_count);
        s_poll_count = 0;
        s_wom_configured = false;  // Will reconfigure after photo capture

        // Proceed with full capture sequence
        handle_motion_wake_polling();
    } else {
        // No motion - go back to sleep immediately
        ESP_LOGD(TAG, "No motion detected, returning to sleep");
        enter_deep_sleep_polling();
    }
}

static void handle_motion_wake_polling(void)
{
    if (s_mpu_available) {
        ESP_LOGI(TAG, "=== Motion Detected - Starting capture sequence ===");
    } else {
        ESP_LOGI(TAG, "=== Timer Capture - Starting capture sequence ===");
    }

    // Initialize MPU9250 for reading (if available)
    if (s_mpu_available) {
        ESP_LOGI(TAG, "Step 1: Initializing MPU9250...");
        esp_err_t mpu_err = mpu9250_init();
        if (mpu_err == ESP_OK) {
            // Read accelerometer to see what triggered wake
            int16_t ax, ay, az;
            if (mpu9250_read_accel(&ax, &ay, &az) == ESP_OK) {
                ESP_LOGI(TAG, "Accelerometer: X=%d mg, Y=%d mg, Z=%d mg", ax, ay, az);
            }
        } else {
            ESP_LOGW(TAG, "MPU9250 read failed, continuing without accelerometer data");
        }
    } else {
        ESP_LOGI(TAG, "Step 1: MPU not available (timer-only mode), skipping accelerometer read");
    }

    // Step 2: Connect to WiFi
    ESP_LOGI(TAG, "Step 2: Connecting to WiFi...");
    esp_err_t err = wifi_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "WiFi init failed");
        enter_deep_sleep_polling();
        return;
    }

    err = wifi_connect();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "WiFi connection failed");
        wifi_disconnect();
        enter_deep_sleep_polling();
        return;
    }

    // Step 3: Initialize camera
    ESP_LOGI(TAG, "Step 3: Initializing camera...");
    err = camera_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Camera init failed");
        wifi_disconnect();
        enter_deep_sleep_polling();
        return;
    }

    // Optional: Brief flash to indicate capture
    camera_set_flash(true);
    vTaskDelay(pdMS_TO_TICKS(50));

    // Step 4: Capture image
    ESP_LOGI(TAG, "Step 4: Capturing image...");
    uint8_t *image_buf;
    size_t image_len;
    err = camera_capture(&image_buf, &image_len);

    camera_set_flash(false);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Camera capture failed");
        camera_deinit();
        wifi_disconnect();
        enter_deep_sleep_polling();
        return;
    }

    // Step 5: Upload image
    ESP_LOGI(TAG, "Step 5: Uploading image (%u bytes)...", image_len);
    err = http_upload_image(image_buf, image_len);

    // Return frame buffer
    camera_return_fb();

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Upload successful!");
        s_consecutive_failures = 0;
        s_rapid_wake_count = 0;
    } else {
        ESP_LOGE(TAG, "Upload failed");
        s_consecutive_failures++;
    }

    // Step 6: Cleanup
    ESP_LOGI(TAG, "Step 6: Cleaning up...");
    camera_deinit();
    wifi_disconnect();

    // Step 7: Cooldown period
    if (CONFIG_MOTION_COOLDOWN_SEC > 0) {
        ESP_LOGI(TAG, "Cooldown: waiting %d seconds...", CONFIG_MOTION_COOLDOWN_SEC);
        vTaskDelay(pdMS_TO_TICKS(CONFIG_MOTION_COOLDOWN_SEC * 1000));
    }

    // Step 8: Return to polling deep sleep
    enter_deep_sleep_polling();
}

static void handle_power_on_polling(void)
{
    ESP_LOGI(TAG, "=== Power-on boot - Testing system (polling mode) ===");

    // Test MPU9250
    ESP_LOGI(TAG, "Testing MPU9250...");
    esp_err_t err = mpu9250_init();
    if (err == ESP_OK) {
        int16_t ax, ay, az;
        if (mpu9250_read_accel(&ax, &ay, &az) == ESP_OK) {
            ESP_LOGI(TAG, "MPU9250 OK - Accel: X=%d, Y=%d, Z=%d mg", ax, ay, az);
            s_mpu_available = true;
        } else {
            ESP_LOGW(TAG, "MPU9250 init OK but accel read failed");
            s_mpu_available = false;
        }
    } else {
        ESP_LOGE(TAG, "MPU9250 not available - switching to timer-only capture mode");
        ESP_LOGI(TAG, "Will capture photos every %d seconds",
                 (CONFIG_MOTION_POLL_INTERVAL_MS * FALLBACK_CAPTURE_INTERVAL) / 1000);
        s_mpu_available = false;
    }

    // Test WiFi
    ESP_LOGI(TAG, "Testing WiFi...");
    err = wifi_init();
    if (err == ESP_OK) {
        err = wifi_connect();
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "WiFi OK - connected");
        } else {
            ESP_LOGE(TAG, "WiFi connection failed");
        }
    }

    // Test camera
    ESP_LOGI(TAG, "Testing camera...");
    err = camera_init();
    if (err == ESP_OK) {
        uint8_t *buf;
        size_t len;
        err = camera_capture(&buf, &len);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "Camera OK - captured %u bytes", len);

            // Try uploading if WiFi connected
            if (wifi_is_connected()) {
                ESP_LOGI(TAG, "Testing upload...");
                err = http_upload_image(buf, len);
                if (err == ESP_OK) {
                    ESP_LOGI(TAG, "Upload OK");
                } else {
                    ESP_LOGE(TAG, "Upload failed");
                }
            }
            camera_return_fb();
        } else {
            ESP_LOGE(TAG, "Camera capture failed");
        }
        camera_deinit();
    } else {
        ESP_LOGE(TAG, "Camera init failed");
    }

    wifi_disconnect();

    // Reset counters
    s_consecutive_failures = 0;
    s_wom_configured = false;
    s_poll_count = 0;

    ESP_LOGI(TAG, "=== Self-test complete, entering motion-detection polling mode ===");

    // Enter polling deep sleep
    enter_deep_sleep_polling();
}
#endif  // CONFIG_MOTION_USE_TIMER_POLLING

static void handle_motion_wake(void)
{
    ESP_LOGI(TAG, "=== Motion Detected - Starting capture sequence ===");

    // Step 1: IMMEDIATELY disable WoM so SCL can work as I2C clock
    ESP_LOGI(TAG, "Step 1: Disabling WoM interrupt...");
    esp_err_t err = mpu9250_disable_wom();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to disable WoM, cannot proceed");
        enter_deep_sleep();
        return;
    }

    // Step 2: Initialize MPU9250 normally
    ESP_LOGI(TAG, "Step 2: Initializing MPU9250...");
    err = mpu9250_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "MPU9250 init failed, continuing anyway...");
    } else {
        // Read accelerometer to see what triggered wake
        int16_t ax, ay, az;
        if (mpu9250_read_accel(&ax, &ay, &az) == ESP_OK) {
            ESP_LOGI(TAG, "Accelerometer: X=%d mg, Y=%d mg, Z=%d mg", ax, ay, az);
        }
    }

    // Step 3: Connect to WiFi
    ESP_LOGI(TAG, "Step 3: Connecting to WiFi...");
    err = wifi_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "WiFi init failed");
        enter_deep_sleep();
        return;
    }

    err = wifi_connect();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "WiFi connection failed");
        wifi_disconnect();
        enter_deep_sleep();
        return;
    }

    // Step 4: Initialize camera
    ESP_LOGI(TAG, "Step 4: Initializing camera...");
    err = camera_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Camera init failed");
        wifi_disconnect();
        enter_deep_sleep();
        return;
    }

    // Optional: Brief flash to indicate capture
    camera_set_flash(true);
    vTaskDelay(pdMS_TO_TICKS(50));

    // Step 5: Capture image
    ESP_LOGI(TAG, "Step 5: Capturing image...");
    uint8_t *image_buf;
    size_t image_len;
    err = camera_capture(&image_buf, &image_len);

    camera_set_flash(false);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Camera capture failed");
        camera_deinit();
        wifi_disconnect();
        enter_deep_sleep();
        return;
    }

    // Step 6: Upload image
    ESP_LOGI(TAG, "Step 6: Uploading image (%u bytes)...", image_len);
    err = http_upload_image(image_buf, image_len);

    // Return frame buffer
    camera_return_fb();

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Upload successful!");
        s_consecutive_failures = 0;  // Reset failure counter on success
        s_rapid_wake_count = 0;       // Reset rapid wake counter on success
    } else {
        ESP_LOGE(TAG, "Upload failed");
        s_consecutive_failures++;
    }

    // Step 7: Cleanup
    ESP_LOGI(TAG, "Step 7: Cleaning up...");
    camera_deinit();
    wifi_disconnect();

    // Step 8: Cooldown period
    if (CONFIG_MOTION_COOLDOWN_SEC > 0) {
        ESP_LOGI(TAG, "Cooldown: waiting %d seconds...", CONFIG_MOTION_COOLDOWN_SEC);
        vTaskDelay(pdMS_TO_TICKS(CONFIG_MOTION_COOLDOWN_SEC * 1000));
    }

    // Step 9: Return to deep sleep
    enter_deep_sleep();
}

static void handle_power_on(void)
{
    ESP_LOGI(TAG, "=== Power-on boot - Testing system ===");

    // On first boot, test all components

    // Test MPU9250
    ESP_LOGI(TAG, "Testing MPU9250...");
    esp_err_t err = mpu9250_disable_wom();  // Init I2C
    if (err == ESP_OK) {
        err = mpu9250_init();
        if (err == ESP_OK) {
            int16_t ax, ay, az;
            if (mpu9250_read_accel(&ax, &ay, &az) == ESP_OK) {
                ESP_LOGI(TAG, "MPU9250 OK - Accel: X=%d, Y=%d, Z=%d mg", ax, ay, az);
            }
        }
    } else {
        ESP_LOGE(TAG, "MPU9250 test failed");
    }

    // Test WiFi
    ESP_LOGI(TAG, "Testing WiFi...");
    err = wifi_init();
    if (err == ESP_OK) {
        err = wifi_connect();
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "WiFi OK - connected");
        } else {
            ESP_LOGE(TAG, "WiFi connection failed");
        }
    }

    // Test camera
    ESP_LOGI(TAG, "Testing camera...");
    err = camera_init();
    if (err == ESP_OK) {
        uint8_t *buf;
        size_t len;
        err = camera_capture(&buf, &len);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "Camera OK - captured %u bytes", len);

            // Try uploading if WiFi connected
            if (wifi_is_connected()) {
                ESP_LOGI(TAG, "Testing upload...");
                err = http_upload_image(buf, len);
                if (err == ESP_OK) {
                    ESP_LOGI(TAG, "Upload OK");
                } else {
                    ESP_LOGE(TAG, "Upload failed");
                }
            }
            camera_return_fb();
        } else {
            ESP_LOGE(TAG, "Camera capture failed");
        }
        camera_deinit();
    } else {
        ESP_LOGE(TAG, "Camera init failed");
    }

    wifi_disconnect();

    // Reset failure counter after successful self-test
    s_consecutive_failures = 0;

    ESP_LOGI(TAG, "=== Self-test complete, entering motion-detection mode ===");

    // Enter deep sleep waiting for motion
    enter_deep_sleep();
}

void app_main(void)
{
    // Increment boot counter
    s_boot_count++;

    ESP_LOGI(TAG, "M5 Timer Camera - Motion Triggered Image Upload");
    ESP_LOGI(TAG, "Server: %s", CONFIG_IMAGE_SERVER_URL);
    ESP_LOGI(TAG, "Client ID: %s", CONFIG_IMAGE_SERVER_CLIENT_ID);
    ESP_LOGI(TAG, "Motion threshold: %d mg", CONFIG_MOTION_THRESHOLD_MG);
#ifdef CONFIG_MOTION_USE_TIMER_POLLING
    ESP_LOGI(TAG, "Mode: Timer polling (interval: %d ms)", CONFIG_MOTION_POLL_INTERVAL_MS);
    ESP_LOGI(TAG, "Boot count: %lu, failures: %lu, polls: %lu",
             (unsigned long)s_boot_count, (unsigned long)s_consecutive_failures,
             (unsigned long)s_poll_count);
#else
    ESP_LOGI(TAG, "Mode: EXT0 wake on GPIO %d", WAKE_GPIO);
    ESP_LOGI(TAG, "Boot count: %lu, failures: %lu, rapid wakes: %lu",
             (unsigned long)s_boot_count, (unsigned long)s_consecutive_failures,
             (unsigned long)s_rapid_wake_count);
#endif

    // Check reset reason for watchdog resets
    esp_reset_reason_t reset_reason = esp_reset_reason();
    ESP_LOGI(TAG, "Reset reason: %d", reset_reason);
    if (reset_reason == ESP_RST_TASK_WDT || reset_reason == ESP_RST_WDT) {
        ESP_LOGW(TAG, "Previous boot was watchdog reset - incrementing failure counter");
        s_consecutive_failures++;
    }

    // If too many consecutive failures, enter extended sleep
    if (s_consecutive_failures >= MAX_CONSECUTIVE_FAILURES) {
        ESP_LOGW(TAG, "Too many failures (%lu), entering extended sleep (%d min)",
                 (unsigned long)s_consecutive_failures, EXTENDED_SLEEP_MINUTES);
        esp_sleep_enable_timer_wakeup(EXTENDED_SLEEP_MINUTES * 60 * 1000000ULL);
        esp_deep_sleep_start();
    }

#ifdef CONFIG_MOTION_USE_TIMER_POLLING
    // Timer polling mode - wake periodically and check MPU for motion
    esp_sleep_wakeup_cause_t wakeup_cause = esp_sleep_get_wakeup_cause();

    if (wakeup_cause == ESP_SLEEP_WAKEUP_TIMER) {
        ESP_LOGI(TAG, "Wake reason: TIMER (polling mode)");
        handle_poll_wake();
    } else if (wakeup_cause == ESP_SLEEP_WAKEUP_UNDEFINED) {
        // Power-on reset
        ESP_LOGI(TAG, "Wake reason: Power-on or reset");
        s_wom_configured = false;
        s_poll_count = 0;
        handle_power_on_polling();
    } else {
        // Unexpected wake source (shouldn't happen in polling mode)
        ESP_LOGW(TAG, "Wake reason: Other (%d) - returning to sleep", wakeup_cause);
        enter_deep_sleep_polling();
    }
#else
    // Original EXT0 mode (kept for fallback)
    // Wake loop detection: if we're waking very rapidly, something is wrong
    if (s_rapid_wake_count >= MAX_RAPID_WAKES) {
        ESP_LOGW(TAG, "Wake loop detected (%lu rapid wakes) - using timer sleep for 60s",
                 (unsigned long)s_rapid_wake_count);
        s_rapid_wake_count = 0;  // Reset counter
        esp_sleep_enable_timer_wakeup(60 * 1000000ULL);
        esp_deep_sleep_start();
    }

    // Check wake reason (new API returns bitmask of causes)
    // Note: ESP_SLEEP_WAKEUP_EXT0 is an enum (2), but bitmask uses BIT(2) = 4
    uint32_t wakeup_causes = esp_sleep_get_wakeup_causes();

    if (wakeup_causes & BIT(ESP_SLEEP_WAKEUP_EXT0)) {
        // Woke from motion detection (GPIO13/SCL pulled low)
        ESP_LOGI(TAG, "Wake reason: EXT0 (motion detected on GPIO %d)", WAKE_GPIO);
        // Increment rapid wake counter - will be reset on successful upload
        s_rapid_wake_count++;
        handle_motion_wake();
    } else if (wakeup_causes == 0) {
        // Power-on reset (no wake cause set)
        ESP_LOGI(TAG, "Wake reason: Power-on or reset");
        handle_power_on();
    } else {
        // Other wake source (timer, brownout, etc.) - NOT motion, skip photo
        ESP_LOGW(TAG, "Wake reason: Other (causes: 0x%lx) - skipping photo", (unsigned long)wakeup_causes);
        // Reset failure counter since we're awake and functional
        s_consecutive_failures = 0;
        enter_deep_sleep();
    }
#endif

    // Should never reach here (deep sleep called in handlers)
    ESP_LOGE(TAG, "Unexpected return from handler, restarting...");
    esp_restart();
}

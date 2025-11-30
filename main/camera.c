#include "camera.h"
#include "esp_log.h"
#include "driver/gpio.h"

static const char *TAG = "camera";

static camera_fb_t *s_fb = NULL;

// M5Stack Timer Camera pin configuration
// Reference: https://docs.m5stack.com/en/unit/timercam
#define CAM_PIN_PWDN    -1  // Not used
#define CAM_PIN_RESET   15  // Reset pin
#define CAM_PIN_XCLK    27  // External clock
#define CAM_PIN_SIOD    25  // SCCB data (I2C for camera)
#define CAM_PIN_SIOC    23  // SCCB clock
#define CAM_PIN_D7      19
#define CAM_PIN_D6      36
#define CAM_PIN_D5      18
#define CAM_PIN_D4      39
#define CAM_PIN_D3      5
#define CAM_PIN_D2      34
#define CAM_PIN_D1      35
#define CAM_PIN_D0      32
#define CAM_PIN_VSYNC   22
#define CAM_PIN_HREF    26
#define CAM_PIN_PCLK    21

esp_err_t camera_init(void)
{
    // Configure LED flash GPIO
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << CONFIG_LED_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_conf);
    gpio_set_level(CONFIG_LED_GPIO, 0);  // Flash off by default

    camera_config_t config = {
        .pin_pwdn = CAM_PIN_PWDN,
        .pin_reset = CAM_PIN_RESET,
        .pin_xclk = CAM_PIN_XCLK,
        .pin_sccb_sda = CAM_PIN_SIOD,
        .pin_sccb_scl = CAM_PIN_SIOC,
        .pin_d7 = CAM_PIN_D7,
        .pin_d6 = CAM_PIN_D6,
        .pin_d5 = CAM_PIN_D5,
        .pin_d4 = CAM_PIN_D4,
        .pin_d3 = CAM_PIN_D3,
        .pin_d2 = CAM_PIN_D2,
        .pin_d1 = CAM_PIN_D1,
        .pin_d0 = CAM_PIN_D0,
        .pin_vsync = CAM_PIN_VSYNC,
        .pin_href = CAM_PIN_HREF,
        .pin_pclk = CAM_PIN_PCLK,

        .xclk_freq_hz = 20000000,
        .ledc_timer = LEDC_TIMER_0,
        .ledc_channel = LEDC_CHANNEL_0,

        .pixel_format = PIXFORMAT_JPEG,
        .frame_size = FRAMESIZE_VGA,  // 640x480
        .jpeg_quality = 12,           // 0-63, lower = better quality
        .fb_count = 1,                // Single buffer for capture
        .fb_location = CAMERA_FB_IN_PSRAM,
        .grab_mode = CAMERA_GRAB_WHEN_EMPTY,
    };

    esp_err_t err = esp_camera_init(&config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Camera init failed: %s", esp_err_to_name(err));
        return err;
    }

    // Get sensor and adjust settings
    sensor_t *sensor = esp_camera_sensor_get();
    if (sensor) {
        // Flip image if needed (depends on camera orientation)
        sensor->set_vflip(sensor, 1);
        sensor->set_hmirror(sensor, 1);

        // Auto white balance and exposure
        sensor->set_whitebal(sensor, 1);
        sensor->set_awb_gain(sensor, 1);
        sensor->set_exposure_ctrl(sensor, 1);
        sensor->set_aec2(sensor, 1);
        sensor->set_gain_ctrl(sensor, 1);
    }

    ESP_LOGI(TAG, "Camera initialized (VGA, JPEG)");
    return ESP_OK;
}

esp_err_t camera_capture(uint8_t **out_buf, size_t *out_len)
{
    if (s_fb != NULL) {
        ESP_LOGW(TAG, "Previous frame buffer not returned");
        esp_camera_fb_return(s_fb);
        s_fb = NULL;
    }

    s_fb = esp_camera_fb_get();
    if (!s_fb) {
        ESP_LOGE(TAG, "Camera capture failed");
        return ESP_FAIL;
    }

    *out_buf = s_fb->buf;
    *out_len = s_fb->len;

    ESP_LOGI(TAG, "Captured image: %dx%d, %u bytes",
             s_fb->width, s_fb->height, s_fb->len);

    return ESP_OK;
}

void camera_return_fb(void)
{
    if (s_fb != NULL) {
        esp_camera_fb_return(s_fb);
        s_fb = NULL;
    }
}

void camera_deinit(void)
{
    if (s_fb != NULL) {
        esp_camera_fb_return(s_fb);
        s_fb = NULL;
    }
    esp_camera_deinit();
    ESP_LOGI(TAG, "Camera deinitialized");
}

void camera_set_flash(bool on)
{
    gpio_set_level(CONFIG_LED_GPIO, on ? 1 : 0);
}

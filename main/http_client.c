#include "http_client.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include <string.h>
#include <stdio.h>

static const char *TAG = "http_client";

#define BOUNDARY "----ESP32CameraBoundary"
#define MAX_RESPONSE_SIZE 1024

static char s_response_buffer[MAX_RESPONSE_SIZE];
static int s_response_len = 0;

static esp_err_t http_event_handler(esp_http_client_event_t *evt)
{
    switch (evt->event_id) {
        case HTTP_EVENT_ON_DATA:
            if (evt->data_len > 0 && s_response_len < MAX_RESPONSE_SIZE - 1) {
                int copy_len = evt->data_len;
                if (s_response_len + copy_len >= MAX_RESPONSE_SIZE) {
                    copy_len = MAX_RESPONSE_SIZE - s_response_len - 1;
                }
                memcpy(s_response_buffer + s_response_len, evt->data, copy_len);
                s_response_len += copy_len;
                s_response_buffer[s_response_len] = '\0';
            }
            break;
        default:
            break;
    }
    return ESP_OK;
}

esp_err_t http_upload_image(const uint8_t *image_data, size_t image_len)
{
    esp_err_t ret = ESP_FAIL;

    // Build URL
    char url[256];
    snprintf(url, sizeof(url), "%s/api/images/upload", CONFIG_IMAGE_SERVER_URL);

    // Reset response buffer
    s_response_len = 0;
    s_response_buffer[0] = '\0';

    // Create multipart form body parts
    const char *part1_fmt =
        "--" BOUNDARY "\r\n"
        "Content-Disposition: form-data; name=\"client_id\"\r\n\r\n"
        "%s\r\n"
        "--" BOUNDARY "\r\n"
        "Content-Disposition: form-data; name=\"image\"; filename=\"capture.jpg\"\r\n"
        "Content-Type: image/jpeg\r\n\r\n";

    const char *part2 =
        "\r\n--" BOUNDARY "--\r\n";

    // Calculate sizes
    char part1[512];
    int part1_len = snprintf(part1, sizeof(part1), part1_fmt, CONFIG_IMAGE_SERVER_CLIENT_ID);
    int part2_len = strlen(part2);
    int total_len = part1_len + image_len + part2_len;

    ESP_LOGI(TAG, "Uploading to %s (image: %u bytes, total: %d bytes)",
             url, image_len, total_len);

    // HTTP client config
    esp_http_client_config_t config = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .event_handler = http_event_handler,
        .timeout_ms = 30000,
        .buffer_size = 4096,
        .buffer_size_tx = 4096,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        ESP_LOGE(TAG, "Failed to create HTTP client");
        return ESP_FAIL;
    }

    // Set headers
    char content_type[64];
    snprintf(content_type, sizeof(content_type), "multipart/form-data; boundary=%s", BOUNDARY);
    esp_http_client_set_header(client, "Content-Type", content_type);
    esp_http_client_set_header(client, "X-API-Key", CONFIG_IMAGE_SERVER_API_KEY);

    // Open connection
    esp_err_t err = esp_http_client_open(client, total_len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open connection: %s", esp_err_to_name(err));
        goto cleanup;
    }

    // Write part 1 (client_id field header + image field header)
    int written = esp_http_client_write(client, part1, part1_len);
    if (written < 0) {
        ESP_LOGE(TAG, "Failed to write part1");
        goto cleanup;
    }

    // Write image data in chunks
    const int chunk_size = 4096;
    size_t offset = 0;
    while (offset < image_len) {
        size_t to_write = image_len - offset;
        if (to_write > chunk_size) {
            to_write = chunk_size;
        }
        written = esp_http_client_write(client, (const char *)(image_data + offset), to_write);
        if (written < 0) {
            ESP_LOGE(TAG, "Failed to write image data at offset %u", offset);
            goto cleanup;
        }
        offset += written;
    }

    // Write part 2 (closing boundary)
    written = esp_http_client_write(client, part2, part2_len);
    if (written < 0) {
        ESP_LOGE(TAG, "Failed to write part2");
        goto cleanup;
    }

    // Fetch response
    int content_length = esp_http_client_fetch_headers(client);
    ESP_LOGI(TAG, "Response content length: %d", content_length);

    // Read response body
    if (content_length > 0) {
        esp_http_client_read_response(client, s_response_buffer, MAX_RESPONSE_SIZE - 1);
    }

    // Check status code
    int status_code = esp_http_client_get_status_code(client);
    ESP_LOGI(TAG, "HTTP Status: %d", status_code);

    if (status_code == 200) {
        ESP_LOGI(TAG, "Upload successful: %s", s_response_buffer);
        ret = ESP_OK;
    } else {
        ESP_LOGE(TAG, "Upload failed (status %d): %s", status_code, s_response_buffer);
        ret = ESP_FAIL;
    }

cleanup:
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return ret;
}

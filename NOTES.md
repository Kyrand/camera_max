# Technical Notes: M5 Timer Camera Firmware

This document provides technical details about the firmware implementation for developers who want to understand, modify, or debug the code.

## Project Structure

```
camera_max/
├── CMakeLists.txt           # Top-level ESP-IDF project file
├── Kconfig.projbuild        # Menuconfig options (WiFi, server, motion settings)
├── sdkconfig.defaults       # Default ESP32 configuration
├── partitions.csv           # Flash partition layout
├── main/
│   ├── CMakeLists.txt       # Component build configuration
│   ├── idf_component.yml    # Managed component dependencies
│   ├── main.c               # Application entry point & state machine
│   ├── wifi.c / wifi.h      # WiFi station management
│   ├── camera.c / camera.h  # Camera driver wrapper
│   ├── mpu9250.c / mpu9250.h # IMU driver with Wake-on-Motion
│   └── http_client.c / http_client.h # Multipart HTTP upload
└── scripts/
    ├── build.sh             # Docker build wrapper
    ├── flash.sh             # Docker flash wrapper
    ├── monitor.sh           # Docker serial monitor
    └── menuconfig.sh        # Docker menuconfig wrapper
```

## Architecture Overview

### State Machine

The firmware operates as a simple state machine based on wake reason:

```
                    ┌──────────────────┐
                    │   Power On /     │
                    │     Reset        │
                    └────────┬─────────┘
                             │
              ┌──────────────┴──────────────┐
              │                             │
              ▼                             ▼
    ┌─────────────────┐          ┌─────────────────┐
    │  handle_power_on │          │ handle_motion_  │
    │   (self-test)    │          │     wake        │
    └────────┬─────────┘          └────────┬────────┘
             │                             │
             │                             │
             ▼                             ▼
    ┌─────────────────────────────────────────────┐
    │              enter_deep_sleep               │
    │  (configure WoM, set GPIO13 as wake source) │
    └─────────────────────┬───────────────────────┘
                          │
                          ▼
    ┌─────────────────────────────────────────────┐
    │               DEEP SLEEP                     │
    │         (~10µA, waiting for motion)          │
    └─────────────────────┬───────────────────────┘
                          │ GPIO13 pulled low
                          │ by MPU-9250 WoM
                          ▼
                ┌─────────────────┐
                │ ESP_SLEEP_      │
                │ WAKEUP_EXT0     │
                └────────┬────────┘
                         │
                         └──────► handle_motion_wake
```

### Wake-on-Motion: The SCL Trick

This firmware uses a clever GPIO-saving technique for wake-on-motion:

**Problem:** The ESP32 needs an RTC-capable GPIO for deep sleep wake, but we're already using GPIO13 for I2C SCL.

**Solution:** The MPU-9250's interrupt output is configured as open-drain, active-low. Instead of connecting it to a separate GPIO, we wire it to pull SCL low when motion is detected.

**Flow:**

1. **Before sleep:** Enable MPU-9250 Wake-on-Motion (WoM) interrupt, configured as open-drain
2. **During sleep:** ESP32 is in deep sleep with GPIO13 (SCL) as ext0 wake source (trigger on low)
3. **Motion detected:** MPU-9250 pulls its INT pin (connected to SCL) low
4. **ESP32 wakes:** ext0 triggered by GPIO13 going low
5. **Immediately on wake:** Disable WoM interrupt so SCL can function as I2C clock again
6. **Normal operation:** I2C works normally with SCL as clock line

This is implemented in `mpu9250.c`:

```c
// Called FIRST after wake from deep sleep
esp_err_t mpu9250_disable_wom(void)
{
    // Init I2C
    i2c_init();

    // Disable the interrupt that's holding SCL low
    mpu9250_write_reg(REG_INT_ENABLE, 0x00);

    // Clear pending interrupt
    mpu9250_read_reg(REG_INT_STATUS, &status);

    // Now SCL is released and I2C works
}
```

---

## Module Details

### main.c

**Purpose:** Application entry point and orchestration

**Key Functions:**

- `app_main()` - Entry point, checks wake reason and dispatches to handler
- `handle_power_on()` - Self-test on first boot (tests all hardware, uploads test image)
- `handle_motion_wake()` - Main capture/upload sequence
- `enter_deep_sleep()` - Configure WoM and enter deep sleep

**Wake Reasons:**
- `ESP_SLEEP_WAKEUP_EXT0` - Motion detected (GPIO13 pulled low)
- `ESP_SLEEP_WAKEUP_UNDEFINED` - Power-on reset

### wifi.c / wifi.h

**Purpose:** WiFi station mode connection management

**Key Functions:**

- `wifi_init()` - Initialize WiFi subsystem, NVS, event handlers
- `wifi_connect()` - Connect to configured AP, blocks until connected or failed
- `wifi_disconnect()` - Disconnect and stop WiFi
- `wifi_is_connected()` - Check connection status

**Implementation Notes:**

- Uses ESP-IDF event loop for connection state management
- Blocks on FreeRTOS event group until connected or max retries exceeded
- Credentials come from Kconfig (`CONFIG_WIFI_SSID`, `CONFIG_WIFI_PASSWORD`)

### camera.c / camera.h

**Purpose:** OV3660 camera initialization and JPEG capture

**Key Functions:**

- `camera_init()` - Initialize camera with Timer Camera pin mapping
- `camera_capture()` - Capture JPEG image, returns buffer pointer and length
- `camera_return_fb()` - Return frame buffer to driver (must call after capture)
- `camera_deinit()` - Deinitialize camera
- `camera_set_flash()` - Control LED flash

**Pin Mapping (M5Stack Timer Camera):**

```c
#define CAM_PIN_RESET   15
#define CAM_PIN_XCLK    27
#define CAM_PIN_SIOD    25  // Camera I2C (separate from MPU9250)
#define CAM_PIN_SIOC    23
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
```

**Configuration:**
- Resolution: VGA (640x480)
- Format: JPEG
- Quality: 12 (0-63, lower = better)
- Frame buffer: PSRAM (external RAM)

### mpu9250.c / mpu9250.h

**Purpose:** MPU-9250 IMU driver with Wake-on-Motion support

**Key Functions:**

- `mpu9250_disable_wom()` - Disable WoM interrupt (call first after wake!)
- `mpu9250_init()` - Full initialization (after WoM disabled)
- `mpu9250_enable_wom(threshold_mg)` - Enable WoM for deep sleep
- `mpu9250_read_accel(x, y, z)` - Read accelerometer in milli-g
- `mpu9250_deinit()` - Deinitialize I2C

**I2C Configuration:**
- Bus: I2C_NUM_0
- SDA: GPIO 4 (configurable via Kconfig)
- SCL: GPIO 13 (configurable via Kconfig)
- Speed: 400kHz
- Address: 0x68 (AD0 pin low)

**Wake-on-Motion Configuration:**

```c
// Interrupt pin: active low, open drain, latched
REG_INT_PIN_CFG = 0x80 | 0x40 | 0x20;

// Threshold: 4mg per LSB
REG_WOM_THR = threshold_mg / 4;

// Enable accelerometer intelligence
REG_ACCEL_INTEL_CTRL = 0x80 | 0x40;

// Low power mode: cycle at 15.63Hz
REG_LP_ACCEL_ODR = 0x06;
REG_PWR_MGMT_1 |= 0x20;  // Cycle bit

// Enable WoM interrupt
REG_INT_ENABLE = 0x40;
```

### http_client.c / http_client.h

**Purpose:** Upload JPEG images to image-server via multipart/form-data

**Key Functions:**

- `http_upload_image(data, len)` - Upload image to configured server

**Request Format:**

```
POST /api/images/upload HTTP/1.1
Content-Type: multipart/form-data; boundary=----ESP32CameraBoundary
X-API-Key: <CONFIG_IMAGE_SERVER_API_KEY>

------ESP32CameraBoundary
Content-Disposition: form-data; name="client_id"

<CONFIG_IMAGE_SERVER_CLIENT_ID>
------ESP32CameraBoundary
Content-Disposition: form-data; name="image"; filename="capture.jpg"
Content-Type: image/jpeg

<JPEG binary data>
------ESP32CameraBoundary--
```

**Implementation Notes:**

- Uses ESP-IDF HTTP client with chunked upload
- Image data sent in 4KB chunks to avoid memory issues
- 30-second timeout for upload
- Logs response body for debugging

---

## Configuration System

### Kconfig.projbuild

Defines menuconfig options under "M5 Timer Camera Configuration":

| Option | Type | Default | Description |
|--------|------|---------|-------------|
| `WIFI_SSID` | string | "myssid" | WiFi network name |
| `WIFI_PASSWORD` | string | "mypassword" | WiFi password |
| `WIFI_MAXIMUM_RETRY` | int | 5 | Connection retry count |
| `IMAGE_SERVER_URL` | string | "http://192.168.1.100:5176" | Server base URL |
| `IMAGE_SERVER_API_KEY` | string | "imgsvr_test123456789" | API authentication |
| `IMAGE_SERVER_CLIENT_ID` | string | "" | Client UUID |
| `MOTION_THRESHOLD_MG` | int | 100 | Motion sensitivity (10-2000mg) |
| `MOTION_COOLDOWN_SEC` | int | 5 | Minimum time between captures |
| `I2C_SDA_GPIO` | int | 4 | MPU-9250 SDA pin |
| `I2C_SCL_GPIO` | int | 13 | MPU-9250 SCL pin |
| `LED_GPIO` | int | 2 | Flash LED pin |

### sdkconfig.defaults

Pre-configured ESP32 settings:

- **PSRAM:** Enabled (required for camera frame buffer)
- **Flash size:** 4MB
- **CPU frequency:** 240MHz
- **WiFi buffers:** Optimized for throughput
- **FreeRTOS tick:** 1000Hz
- **Log level:** INFO

---

## Memory Layout

### Flash Partitions (partitions.csv)

| Name | Type | Offset | Size |
|------|------|--------|------|
| nvs | data | 0x9000 | 24KB |
| phy_init | data | 0xF000 | 4KB |
| factory | app | 0x10000 | 3MB |

### RAM Usage

- **DRAM:** ~50KB (stack, heap, WiFi buffers)
- **IRAM:** ~30KB (interrupt handlers, hot code)
- **PSRAM:** ~300KB (camera frame buffer)

---

## Dependencies

### Managed Components (idf_component.yml)

```yaml
dependencies:
  espressif/esp32-camera: "^2.0.0"
```

This pulls in the official ESP32 camera driver from the ESP Component Registry.

### ESP-IDF Components Used

- `driver` - GPIO, I2C
- `esp_wifi` - WiFi station
- `esp_http_client` - HTTP requests
- `nvs_flash` - Non-volatile storage
- `esp_sleep` - Deep sleep
- `freertos` - Tasks, event groups

---

## Debugging Tips

### Serial Logging

All modules use ESP-IDF logging:

```c
ESP_LOGI(TAG, "Info message");
ESP_LOGW(TAG, "Warning message");
ESP_LOGE(TAG, "Error message");
```

To change log verbosity, use menuconfig:
`Component config → Log output → Default log verbosity`

### Common Issues

**I2C not working after wake:**
- Ensure `mpu9250_disable_wom()` is called FIRST after wake
- The WoM interrupt holds SCL low until disabled

**Camera capture fails:**
- Check PSRAM is enabled in sdkconfig
- Verify camera pins match your hardware variant
- Try reducing resolution (FRAMESIZE_QVGA)

**Upload fails with timeout:**
- Increase timeout in http_client.c
- Check WiFi signal strength
- Verify server is reachable (ping from another device)

**Not waking on motion:**
- Check I2C wiring (SDA=GPIO4, SCL=GPIO13)
- Verify MPU-9250 WHO_AM_I reads 0x71
- Lower threshold (try 50mg or even 20mg)
- Check MPU-9250 is powered

### Useful Debug Commands

```bash
# Check firmware size
docker run --rm -v "$PWD":/project -w /project espressif/idf idf.py size

# Check component sizes
docker run --rm -v "$PWD":/project -w /project espressif/idf idf.py size-components

# Erase flash completely
docker run --rm -v "$PWD":/project -w /project --device=/dev/ttyUSB0 espressif/idf \
  idf.py -p /dev/ttyUSB0 erase-flash

# Flash and monitor in one command
docker run -it --rm -v "$PWD":/project -w /project --device=/dev/ttyUSB0 espressif/idf \
  idf.py -p /dev/ttyUSB0 flash monitor
```

---

## Extending the Firmware

### Adding Metrics to Upload

The image-server supports optional metrics. To add sensor data:

1. Modify `http_client.c` to accept metrics JSON
2. Build the multipart body with a `metrics` field:

```c
// Add after client_id field
"--" BOUNDARY "\r\n"
"Content-Disposition: form-data; name=\"metrics\"\r\n\r\n"
"{\"temperature\": 25.5, \"humidity\": 60}\r\n"
```

### Changing Camera Resolution

In `camera.c`, modify the `frame_size` in config:

```c
.frame_size = FRAMESIZE_VGA,    // 640x480 (default)
// Options: FRAMESIZE_QVGA (320x240), FRAMESIZE_SVGA (800x600),
//          FRAMESIZE_XGA (1024x768), FRAMESIZE_SXGA (1280x1024)
```

Higher resolutions use more memory and take longer to upload.

### Adding Timer-Based Wake

To also wake periodically (e.g., every hour):

```c
// In enter_deep_sleep(), add:
esp_sleep_enable_timer_wakeup(3600 * 1000000ULL);  // 1 hour in microseconds

// In app_main(), handle:
case ESP_SLEEP_WAKEUP_TIMER:
    handle_timer_wake();
    break;
```

### Using Different Motion Sensor

If using a different accelerometer:

1. Replace `mpu9250.c` with your sensor's driver
2. Ensure it supports:
   - Open-drain interrupt output
   - Motion detection / threshold crossing
   - Low-power mode
3. Wire INT pin to GPIO13 (or change `WAKE_GPIO`)

---

## References

- [ESP-IDF Programming Guide](https://docs.espressif.com/projects/esp-idf/en/latest/)
- [ESP32 Camera Driver](https://github.com/espressif/esp32-camera)
- [MPU-9250 Register Map](https://invensense.tdk.com/wp-content/uploads/2015/02/RM-MPU-9250A-00-v1.6.pdf)
- [M5Stack Timer Camera Docs](https://docs.m5stack.com/en/unit/timercam)

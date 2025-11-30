# M5 Timer Camera X - Complete Setup Guide

This document explains how the motion-triggered camera system works, from code structure to compilation and flashing.

## Table of Contents

1. [Project Overview](#project-overview)
2. [Code Structure](#code-structure)
3. [Header Files Explained](#header-files-explained)
4. [MPU-9250 Sensor Reading](#mpu-9250-sensor-reading)
5. [Build and Flash Process](#build-and-flash-process)
6. [Configuration Options](#configuration-options)
7. [Appendix A: Hardware Configuration](#appendix-a-hardware-configuration)
8. [Appendix B: Register Reference](#appendix-b-register-reference)

---

## Project Overview

This project implements a motion-triggered camera using:
- **ESP32 Timer Camera X** - Main microcontroller with OV3660 camera sensor
- **MPU-9250** - 9-axis IMU (accelerometer, gyroscope, magnetometer) for motion detection

### How It Works

```
┌─────────────────────────────────────────────────────────────┐
│                    NORMAL OPERATION                         │
├─────────────────────────────────────────────────────────────┤
│  1. ESP32 enters deep sleep with timer wake (2 seconds)     │
│  2. Timer wakes ESP32                                       │
│  3. ESP32 reads MPU-9250 INT_STATUS register via I2C        │
│  4. If motion flag (0x40) is set:                           │
│     - Initialize WiFi                                       │
│     - Capture JPEG image                                    │
│     - Upload to server via HTTP POST                        │
│     - Return to deep sleep                                  │
│  5. If no motion: Return to deep sleep immediately (~30ms)  │
└─────────────────────────────────────────────────────────────┘
```

---

## Code Structure

```
main/
├── main.c           # Application entry point, wake handling
├── mpu9250.c        # MPU-9250 I2C driver and motion detection
├── mpu9250.h        # MPU-9250 API declarations
├── camera.c         # OV3660 camera driver wrapper
├── camera.h         # Camera API declarations
├── wifi.c           # WiFi connection management
├── wifi.h           # WiFi API declarations
├── http_client.c    # HTTP POST image upload
├── http_client.h    # HTTP client API declarations
└── Kconfig.projbuild # Build-time configuration menu
```

---

## Header Files Explained

### mpu9250.h - Motion Sensor API

```c
#ifndef MPU9250_H
#define MPU9250_H

#include "esp_err.h"    // ESP-IDF error codes (ESP_OK, ESP_FAIL, etc.)
#include <stdbool.h>    // C99 boolean type (true/false)
#include <stdint.h>     // Fixed-width integers (uint8_t, int16_t, etc.)

/**
 * Initialize I2C bus and MPU-9250 sensor.
 *
 * This function:
 * 1. Creates I2C master bus on GPIO 4 (SDA) and GPIO 13 (SCL)
 * 2. Adds MPU-9250 device at address 0x68
 * 3. Reads WHO_AM_I register to verify communication
 * 4. Performs software reset and configures accelerometer
 *
 * @return ESP_OK (0) on success
 * @return ESP_ERR_INVALID_RESPONSE if WHO_AM_I doesn't match
 * @return ESP_ERR_TIMEOUT if I2C communication fails
 */
esp_err_t mpu9250_init(void);

/**
 * Read 3-axis accelerometer data.
 *
 * Reads 6 bytes from registers 0x3B-0x40:
 *   ACCEL_XOUT_H, ACCEL_XOUT_L (X-axis, big-endian)
 *   ACCEL_YOUT_H, ACCEL_YOUT_L (Y-axis, big-endian)
 *   ACCEL_ZOUT_H, ACCEL_ZOUT_L (Z-axis, big-endian)
 *
 * Values are converted from raw 16-bit signed integers to milli-g:
 *   mg = raw * 1000 / 16384  (for +/-2g range)
 *
 * @param x Pointer to store X-axis acceleration in mg
 * @param y Pointer to store Y-axis acceleration in mg
 * @param z Pointer to store Z-axis acceleration in mg
 * @return ESP_OK on success
 */
esp_err_t mpu9250_read_accel(int16_t *x, int16_t *y, int16_t *z);

/**
 * Enable Wake-on-Motion (WoM) for polling mode.
 *
 * Configures the MPU to detect motion and set INT_STATUS bit 6:
 * 1. Sets motion threshold (4mg per LSB)
 * 2. Enables accelerometer intelligence mode
 * 3. Enables low-power cycle mode at 15.63Hz
 * 4. Enables WoM interrupt flag (but not physical INT pin)
 *
 * @param threshold_mg Motion threshold in milli-g (50-200 recommended)
 * @return ESP_OK on success
 */
esp_err_t mpu9250_enable_wom_polling(uint16_t threshold_mg);

/**
 * Quick motion check for polling wake cycles.
 *
 * Designed for minimal wake time:
 * 1. Initializes I2C (~5ms)
 * 2. Reads INT_STATUS register (0x3A)
 * 3. Checks bit 6 (WoM flag)
 * 4. Deinitializes I2C
 *
 * Total wake time: ~30ms
 *
 * @param motion_detected Output: true if WoM flag is set
 * @return ESP_OK on successful I2C communication
 */
esp_err_t mpu9250_quick_motion_check(bool *motion_detected);

/**
 * Deinitialize I2C bus.
 *
 * Must be called before entering deep sleep to:
 * - Release GPIO pins
 * - Free I2C driver resources
 */
void mpu9250_deinit(void);

#endif // MPU9250_H
```

### ESP-IDF Types and Error Codes

```c
// From esp_err.h - Error handling
typedef int esp_err_t;              // Error code type

#define ESP_OK                  0   // Success
#define ESP_FAIL               -1   // Generic failure
#define ESP_ERR_NO_MEM      0x101   // Out of memory
#define ESP_ERR_INVALID_ARG 0x102   // Invalid argument
#define ESP_ERR_TIMEOUT     0x107   // Operation timed out
#define ESP_ERR_INVALID_RESPONSE 0x108  // Invalid response received

// Common usage pattern:
esp_err_t err = some_function();
if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed: %s", esp_err_to_name(err));
    return err;
}
```

### camera.h - Camera API

```c
#ifndef CAMERA_H
#define CAMERA_H

#include "esp_err.h"
#include "esp_camera.h"   // ESP32 camera driver
#include <stddef.h>       // size_t definition

/**
 * Initialize OV3660 camera sensor.
 *
 * Configures:
 * - Resolution: VGA (640x480)
 * - Format: JPEG (compressed)
 * - Quality: 12 (0-63, lower = better quality)
 * - Frame buffer: Single buffer in PSRAM
 *
 * @return ESP_OK on success
 */
esp_err_t camera_init(void);

/**
 * Capture a JPEG image.
 *
 * @param out_buf Pointer to receive image data pointer
 * @param out_len Pointer to receive image size in bytes
 * @return ESP_OK on success
 *
 * IMPORTANT: Caller must call camera_return_fb() when done!
 */
esp_err_t camera_capture(uint8_t **out_buf, size_t *out_len);

/**
 * Return frame buffer to camera driver.
 * Must be called after camera_capture() to release memory.
 */
void camera_return_fb(void);

/**
 * Control LED flash.
 * @param on true to turn on, false to turn off
 */
void camera_set_flash(bool on);

/**
 * Deinitialize camera.
 * Releases all camera resources.
 */
void camera_deinit(void);

#endif // CAMERA_H
```

---

## MPU-9250 Sensor Reading

### I2C Communication

The MPU-9250 communicates via I2C (Inter-Integrated Circuit) protocol:

```c
// I2C Configuration Constants
#define MPU_ADDR            0x68      // 7-bit I2C address (AD0 pin low)
#define I2C_MASTER_FREQ_HZ  400000    // 400 kHz (Fast Mode)
#define I2C_TIMEOUT_MS      1000      // 1 second timeout
```

### Register Map (Key Registers)

```c
// MPU-9250 Register Addresses
#define REG_WHO_AM_I        0x75  // Device ID register (read: 0x71 or 0x70)
#define REG_PWR_MGMT_1      0x6B  // Power management 1
#define REG_PWR_MGMT_2      0x6C  // Power management 2 (enable/disable axes)
#define REG_ACCEL_CONFIG    0x1C  // Accelerometer configuration
#define REG_ACCEL_CONFIG2   0x1D  // Accelerometer configuration 2
#define REG_INT_PIN_CFG     0x37  // Interrupt pin configuration
#define REG_INT_ENABLE      0x38  // Interrupt enable
#define REG_INT_STATUS      0x3A  // Interrupt status (read to clear)
#define REG_ACCEL_XOUT_H    0x3B  // Accelerometer X high byte
#define REG_WOM_THR         0x1F  // Wake-on-Motion threshold
#define REG_LP_ACCEL_ODR    0x1E  // Low-power accelerometer ODR
#define REG_ACCEL_INTEL_CTRL 0x69 // Accelerometer intelligence control
```

### Configuration Bit Definitions

```c
// PWR_MGMT_1 (0x6B) bits
#define PWR_MGMT_1_RESET        0x80  // Bit 7: Device reset
#define PWR_MGMT_1_SLEEP        0x40  // Bit 6: Sleep mode
#define PWR_MGMT_1_CYCLE        0x20  // Bit 5: Cycle mode (low power)
#define PWR_MGMT_1_CLKSEL_AUTO  0x01  // Bits 0-2: Auto clock select

// PWR_MGMT_2 (0x6C) bits
#define PWR_MGMT_2_DISABLE_GYRO 0x07  // Bits 0-2: Disable all gyro axes

// INT_PIN_CFG (0x37) bits
#define INT_PIN_CFG_ACTIVE_LOW  0x80  // Bit 7: INT pin active low
#define INT_PIN_CFG_OPEN_DRAIN  0x40  // Bit 6: INT pin open-drain
#define INT_PIN_CFG_LATCH       0x20  // Bit 5: Latch INT until cleared

// INT_ENABLE (0x38) bits
#define INT_ENABLE_WOM          0x40  // Bit 6: Wake-on-Motion enable

// INT_STATUS (0x3A) bits - Read to clear
#define INT_STATUS_WOM          0x40  // Bit 6: WoM interrupt occurred

// ACCEL_INTEL_CTRL (0x69) bits
#define ACCEL_INTEL_EN          0x80  // Bit 7: Enable intelligence
#define ACCEL_INTEL_MODE        0x40  // Bit 6: Compare mode
```

### Reading Accelerometer Data

```c
esp_err_t mpu9250_read_accel(int16_t *x, int16_t *y, int16_t *z)
{
    // Read 6 consecutive bytes starting at ACCEL_XOUT_H (0x3B)
    uint8_t data[6];
    esp_err_t err = mpu9250_read_regs(REG_ACCEL_XOUT_H, data, 6);
    if (err != ESP_OK) {
        return err;
    }

    // Data format is big-endian (MSB first)
    // Register layout:
    //   0x3B: ACCEL_XOUT_H (high byte of X)
    //   0x3C: ACCEL_XOUT_L (low byte of X)
    //   0x3D: ACCEL_YOUT_H (high byte of Y)
    //   0x3E: ACCEL_YOUT_L (low byte of Y)
    //   0x3F: ACCEL_ZOUT_H (high byte of Z)
    //   0x40: ACCEL_ZOUT_L (low byte of Z)

    int16_t raw_x = (data[0] << 8) | data[1];  // Combine MSB and LSB
    int16_t raw_y = (data[2] << 8) | data[3];
    int16_t raw_z = (data[4] << 8) | data[5];

    // Convert raw values to milli-g (mg)
    // For +/-2g range: sensitivity = 16384 LSB/g
    // Formula: acceleration_mg = raw_value * 1000 / 16384
    *x = (raw_x * 1000) / 16384;
    *y = (raw_y * 1000) / 16384;
    *z = (raw_z * 1000) / 16384;

    return ESP_OK;
}
```

### Wake-on-Motion Configuration

```c
esp_err_t mpu9250_enable_wom_polling(uint16_t threshold_mg)
{
    esp_err_t err;

    // Convert threshold from mg to register value (4mg per LSB)
    // Example: 100mg threshold → register value = 100/4 = 25
    uint8_t wom_thr = threshold_mg / 4;
    if (wom_thr < 1) wom_thr = 1;
    if (wom_thr > 255) wom_thr = 255;

    // Step 1: Configure interrupt pin (latch until read)
    err = mpu9250_write_reg(REG_INT_PIN_CFG, INT_PIN_CFG_LATCH);
    if (err != ESP_OK) return err;

    // Step 2: Set Wake-on-Motion threshold
    err = mpu9250_write_reg(REG_WOM_THR, wom_thr);
    if (err != ESP_OK) return err;

    // Step 3: Enable accelerometer intelligence
    // This compares current sample with previous to detect motion
    err = mpu9250_write_reg(REG_ACCEL_INTEL_CTRL,
                            ACCEL_INTEL_EN | ACCEL_INTEL_MODE);
    if (err != ESP_OK) return err;

    // Step 4: Set low-power ODR (Output Data Rate)
    // 0x06 = 15.63 Hz (64ms between samples)
    err = mpu9250_write_reg(REG_LP_ACCEL_ODR, 0x06);
    if (err != ESP_OK) return err;

    // Step 5: Disable gyroscope (saves power)
    err = mpu9250_write_reg(REG_PWR_MGMT_2, PWR_MGMT_2_DISABLE_GYRO);
    if (err != ESP_OK) return err;

    // Step 6: Enable cycle mode for low-power operation
    err = mpu9250_write_reg(REG_PWR_MGMT_1,
                            PWR_MGMT_1_CLKSEL_AUTO | PWR_MGMT_1_CYCLE);
    if (err != ESP_OK) return err;

    // Step 7: Clear any pending interrupt
    uint8_t status;
    mpu9250_read_reg(REG_INT_STATUS, &status);

    // Step 8: Enable WoM interrupt flag
    err = mpu9250_write_reg(REG_INT_ENABLE, INT_ENABLE_WOM);
    if (err != ESP_OK) return err;

    return ESP_OK;
}
```

---

## Build and Flash Process

### Prerequisites

1. **Docker** - For ESP-IDF build environment
2. **esptool.py** - For flashing (installed via pip)

```bash
pip3 install esptool
```

### Build Process

The build uses Docker with the official Espressif ESP-IDF image:

```bash
# scripts/build.sh
#!/bin/bash
docker run --rm \
    -v "$(pwd)":/project \
    -w /project \
    espressif/idf:latest \
    idf.py build
```

**What happens during build:**

1. **Kconfig Processing**: `sdkconfig` generated from `sdkconfig.defaults`
2. **CMake Configuration**: Builds dependency graph
3. **Compilation**: C/C++ → object files
4. **Linking**: Creates ELF executable
5. **Binary Generation**: ELF → bootloader.bin, partition-table.bin, app.bin

```bash
# Run the build
./scripts/build.sh

# Output:
# build/bootloader/bootloader.bin    - Second-stage bootloader
# build/partition_table/partition-table.bin - Flash partition layout
# build/m5_timer_camera.bin          - Main application
```

### Flash Process

```bash
# scripts/flash.sh
#!/bin/bash

# Kill any running monitor sessions (they hold the serial port)
pkill -f "idf.py.*monitor" 2>/dev/null
pkill -f "idf_monitor" 2>/dev/null

# Flash using esptool
esptool.py --chip esp32 \
    --port /dev/ttyUSB0 \
    --baud 460800 \
    --before default-reset \
    --after hard-reset \
    write_flash \
    --flash_mode dio \
    --flash_size 4MB \
    --flash_freq 40m \
    0x1000 build/bootloader/bootloader.bin \
    0x8000 build/partition_table/partition-table.bin \
    0x10000 build/m5_timer_camera.bin
```

**Flash addresses:**
- `0x1000` - Bootloader (loads app from flash)
- `0x8000` - Partition table (defines flash layout)
- `0x10000` - Application (main firmware)

### Monitoring Serial Output

```bash
# Interactive monitor (Ctrl+] to exit)
./scripts/monitor.sh

# Non-interactive capture (10 seconds)
make monitor-log
```

### Complete Workflow

```bash
# 1. Clean build (if changing Kconfig options)
rm sdkconfig

# 2. Build
./scripts/build.sh

# 3. Flash
./scripts/flash.sh

# 4. Monitor output
make monitor-log
```

---

## Configuration Options

Configuration is done via Kconfig in `main/Kconfig.projbuild`:

### WiFi Configuration

```
CONFIG_WIFI_SSID="your_network_name"
CONFIG_WIFI_PASSWORD="your_password"
CONFIG_WIFI_MAXIMUM_RETRY=5
```

### Server Configuration

```
CONFIG_IMAGE_SERVER_URL="http://192.168.1.100:5176"
CONFIG_IMAGE_SERVER_API_KEY="your_api_key"
CONFIG_IMAGE_SERVER_CLIENT_ID="client_uuid"
```

### Motion Detection

```
# Motion threshold in milli-g (10-2000)
CONFIG_MOTION_THRESHOLD_MG=100

# Cooldown between captures (1-300 seconds)
CONFIG_MOTION_COOLDOWN_SEC=5

# Enable timer-based polling (recommended)
CONFIG_MOTION_USE_TIMER_POLLING=y

# Poll interval in milliseconds (500-30000)
CONFIG_MOTION_POLL_INTERVAL_MS=2000
```

### Hardware Pins

```
CONFIG_I2C_SDA_GPIO=4     # MPU-9250 SDA
CONFIG_I2C_SCL_GPIO=13    # MPU-9250 SCL
CONFIG_LED_GPIO=2         # LED flash
```

### Setting Configuration

```bash
# Option 1: Edit sdkconfig.defaults and rebuild
echo 'CONFIG_MOTION_THRESHOLD_MG=50' >> sdkconfig.defaults
rm sdkconfig
./scripts/build.sh

# Option 2: Use menuconfig (requires Docker)
docker run -it --rm \
    -v "$(pwd)":/project \
    -w /project \
    espressif/idf:latest \
    idf.py menuconfig
```

---

## Appendix A: Hardware Configuration

### M5Stack Timer Camera X Specifications

| Component | Specification |
|-----------|--------------|
| MCU | ESP32-D0WDQ6-V3 (dual-core, 240MHz) |
| Flash | 4MB SPI Flash |
| PSRAM | 8MB PSRAM |
| Camera | OV3660, 3MP, JPEG output |
| WiFi | 802.11 b/g/n |
| Power | 3.7V LiPo battery or USB |
| Deep Sleep Current | ~10μA (MCU only) |

### MPU-9250 9-DOF IMU

| Sensor | Range | Resolution |
|--------|-------|------------|
| Accelerometer | ±2g, ±4g, ±8g, ±16g | 16-bit |
| Gyroscope | ±250, ±500, ±1000, ±2000 °/s | 16-bit |
| Magnetometer | ±4800 μT | 14-bit |

### Pin Connections

```
ESP32 Timer Camera X          MPU-9250
─────────────────────        ─────────
GPIO 4  (SDA) ──────────────► SDA
GPIO 13 (SCL) ──────────────► SCL
GPIO 13 (SCL) ◄──────────────  INT (!)
3.3V ───────────────────────► VCC
GND ────────────────────────► GND
```

**⚠️ Note:** The INT pin is connected to SCL (GPIO 13), sharing the I2C clock line. This is a design limitation that causes I2C communication issues when the interrupt is active.

### I2C Bus Configuration

```
┌─────────┐     ┌─────────┐
│  ESP32  │     │ MPU-9250│
│         │     │         │
│   SDA ◄─┼─────┼─► SDA   │
│   SCL ◄─┼─────┼─► SCL   │
│         │     │ INT ────┼──┐
└─────────┘     └─────────┘  │
     │                       │
     └───────────────────────┘
         (GPIO 13 - shared!)
```

### Power Consumption

| Mode | Current | Notes |
|------|---------|-------|
| Active (WiFi + Camera) | ~200mA | During capture/upload |
| Deep Sleep (timer wake) | ~10μA | ESP32 only |
| Deep Sleep + MPU cycle | ~200μA | Average with 2s polling |
| Timer-only mode | ~200μA | Without motion detection |

### Battery Life Estimates (1000mAh)

| Mode | Standby Time | Captures/Day |
|------|--------------|--------------|
| 2s polling | ~208 days | 100+ |
| Timer-only (5min) | ~200 days | 288 |
| Active capturing | ~5 hours | N/A |

---

## Appendix B: Register Reference

### MPU-9250 Register Map (Relevant Subset)

| Address | Name | R/W | Default | Description |
|---------|------|-----|---------|-------------|
| 0x1C | ACCEL_CONFIG | R/W | 0x00 | Accelerometer range |
| 0x1D | ACCEL_CONFIG2 | R/W | 0x00 | Accelerometer filter |
| 0x1E | LP_ACCEL_ODR | R/W | 0x00 | Low-power ODR |
| 0x1F | WOM_THR | R/W | 0x00 | Wake-on-Motion threshold |
| 0x37 | INT_PIN_CFG | R/W | 0x00 | Interrupt pin config |
| 0x38 | INT_ENABLE | R/W | 0x00 | Interrupt enable |
| 0x3A | INT_STATUS | R | 0x00 | Interrupt status (read clears) |
| 0x3B | ACCEL_XOUT_H | R | - | Accel X high byte |
| 0x3C | ACCEL_XOUT_L | R | - | Accel X low byte |
| 0x3D | ACCEL_YOUT_H | R | - | Accel Y high byte |
| 0x3E | ACCEL_YOUT_L | R | - | Accel Y low byte |
| 0x3F | ACCEL_ZOUT_H | R | - | Accel Z high byte |
| 0x40 | ACCEL_ZOUT_L | R | - | Accel Z low byte |
| 0x69 | ACCEL_INTEL_CTRL | R/W | 0x00 | Motion intelligence |
| 0x6B | PWR_MGMT_1 | R/W | 0x00 | Power management 1 |
| 0x6C | PWR_MGMT_2 | R/W | 0x00 | Power management 2 |
| 0x75 | WHO_AM_I | R | 0x71 | Device ID |

### INT_STATUS Register (0x3A) Bits

| Bit | Name | Description |
|-----|------|-------------|
| 7 | Reserved | - |
| 6 | WOM_INT | Wake-on-Motion interrupt |
| 5 | Reserved | - |
| 4 | FIFO_OVRFLW_INT | FIFO overflow |
| 3 | FSYNC_INT | FSYNC interrupt |
| 2 | Reserved | - |
| 1 | Reserved | - |
| 0 | RAW_DATA_RDY_INT | Raw data ready |

### Accelerometer Sensitivity

| Range | Sensitivity | LSB Value |
|-------|-------------|-----------|
| ±2g | 16384 LSB/g | 0.061 mg/LSB |
| ±4g | 8192 LSB/g | 0.122 mg/LSB |
| ±8g | 4096 LSB/g | 0.244 mg/LSB |
| ±16g | 2048 LSB/g | 0.488 mg/LSB |

---

## Quick Reference

### Build Commands

```bash
./scripts/build.sh      # Compile project
./scripts/flash.sh      # Flash to device
./scripts/monitor.sh    # Interactive serial monitor
make monitor-log        # 10s log capture
```

### Common Errors

| Error | Cause | Solution |
|-------|-------|----------|
| "Invalid head of packet" | Monitor holding port | `pkill -f idf_monitor` |
| "I2C software timeout" | MPU not responding | Check wiring, power |
| "WiFi connection failed" | Wrong credentials | Update `sdkconfig.defaults` |

### Useful Log Messages

```
I (xxx) main: Motion threshold: 100 mg    # Configuration confirmed
I (xxx) main: Mode: Timer polling         # Operating mode
I (xxx) main: Timer-only wake #N          # Fallback mode active
I (xxx) mpu9250: WHO_AM_I: 0x70           # MPU detected
E (xxx) mpu9250: Failed to read WHO_AM_I  # MPU not responding
```

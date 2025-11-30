# M5 Timer Camera - Motion-Triggered Image Upload

This project implements a motion-triggered camera system using the M5Stack Timer Camera. When motion is detected by the MPU-9250 accelerometer, the camera wakes from deep sleep, captures an image, and uploads it to the image-server API.

## System Overview

```
┌─────────────────────────────────────────────────────────────────────────────┐
│                            NORMAL OPERATION                                  │
│                                                                             │
│  ┌─────────────┐     motion      ┌─────────────┐     POST      ┌─────────┐ │
│  │  MPU-9250   │ ──────────────► │ Timer Camera│ ────────────► │ Image   │ │
│  │ (sleeping)  │  wakes ESP32    │  (capture)  │   /api/images │ Server  │ │
│  └─────────────┘                 └─────────────┘    /upload    └─────────┘ │
│                                                                             │
│  The camera spends most of its time in deep sleep (~10µA).                 │
│  When the accelerometer detects motion, the ESP32 wakes up,                │
│  captures a JPEG image, uploads it via WiFi, then returns to sleep.        │
└─────────────────────────────────────────────────────────────────────────────┘
```

## Hardware Requirements

- **M5Stack Timer Camera** (ESP32-based with OV3660 sensor)
- **MPU-9250 IMU** connected via I2C:
  - SDA: GPIO 4
  - SCL: GPIO 13 (also serves as wake signal)
- **USB cable** for programming and serial monitor

## Software Requirements

- **Docker** with the Espressif IDF image
- **Linux** (for USB device passthrough to Docker)

### Installing Docker (if not already installed)

```bash
# Ubuntu/Debian
sudo apt update
sudo apt install docker.io
sudo usermod -aG docker $USER
# Log out and back in for group changes to take effect
```

### Pulling the ESP-IDF Docker Image

```bash
docker pull espressif/idf
```

This downloads the official Espressif development environment (~2GB). It includes all tools needed to build and flash ESP32 firmware.

---

## Quick Start Guide

### Step 1: Configure the Project

Before building, you need to set your WiFi credentials and image server details.

```bash
cd camera_max
./scripts/menuconfig.sh
```

This opens a text-based configuration menu. Navigate using arrow keys, Enter to select, and Escape to go back.

**Settings to configure:**

1. Go to `M5 Timer Camera Configuration` →

   - **WiFi Configuration**
     - `WiFi SSID`: Your WiFi network name
     - `WiFi Password`: Your WiFi password

   - **Image Server Configuration**
     - `Image Server URL`: The URL of your image-server (e.g., `http://192.168.1.100:5176`)
     - `API Key`: Your API key (e.g., `imgsvr_test123456789`)
     - `Client ID`: The UUID of the client in your image-server database

   - **Motion Detection Configuration**
     - `Motion threshold (mg)`: Sensitivity (lower = more sensitive, default 100)
     - `Cooldown period`: Seconds to wait between captures (default 5)

2. Press `S` to save, then `Q` to quit.

### Step 2: Build the Firmware

```bash
./scripts/build.sh
```

This compiles the firmware inside a Docker container. First build takes several minutes as it downloads dependencies. Subsequent builds are much faster.

**Expected output:**
```
...
[100%] Built target app
Project build complete. To flash, run:
 idf.py flash
```

### Step 3: Connect the Timer Camera

1. Connect the Timer Camera to your computer via USB
2. Find the device port:
   ```bash
   ls -la /dev/ttyUSB* /dev/ttyACM*
   ```
   Usually it's `/dev/ttyUSB0` or `/dev/ttyACM0`

3. Ensure you have permission to access the port:
   ```bash
   sudo usermod -aG dialout $USER
   # Log out and back in, or run:
   newgrp dialout
   ```

### Step 4: Flash the Firmware

```bash
./scripts/flash.sh /dev/ttyUSB0
```

Replace `/dev/ttyUSB0` with your actual device port.

**Note:** Some ESP32 boards require you to hold the BOOT button while starting the flash process. The Timer Camera usually auto-resets, but if flashing fails, try holding the button on the side of the camera while running the flash command.

### Step 5: Monitor Serial Output

```bash
./scripts/monitor.sh /dev/ttyUSB0
```

This shows the camera's debug output. Press `Ctrl+]` to exit.

**On first boot, you'll see:**
```
I (xxx) main: M5 Timer Camera - Motion Triggered Image Upload
I (xxx) main: Wake reason: Power-on or reset
I (xxx) main: === Power-on boot - Testing system ===
I (xxx) main: Testing MPU9250...
I (xxx) mpu9250: MPU-9250 detected (WHO_AM_I: 0x71)
I (xxx) main: MPU9250 OK - Accel: X=xxx, Y=xxx, Z=xxx mg
I (xxx) main: Testing WiFi...
I (xxx) wifi: Connecting to YourSSID...
I (xxx) wifi: Connected, IP: 192.168.1.xxx
I (xxx) main: WiFi OK - connected
I (xxx) main: Testing camera...
I (xxx) camera: Camera initialized (VGA, JPEG)
I (xxx) main: Camera OK - captured xxxxx bytes
I (xxx) main: Testing upload...
I (xxx) http_client: Uploading to http://xxx/api/images/upload
I (xxx) http_client: HTTP Status: 200
I (xxx) main: Upload OK
I (xxx) main: === Self-test complete, entering motion-detection mode ===
I (xxx) main: Entering deep sleep - waiting for motion on GPIO 13
```

The camera is now in deep sleep, waiting for motion!

### Step 6: Test Motion Detection

Shake or move the camera. You should see it wake up briefly (LED may flash), then the serial monitor will show:

```
I (xxx) main: Wake reason: EXT0 (motion detected on GPIO 13)
I (xxx) main: === Motion Detected - Starting capture sequence ===
...
I (xxx) main: Upload successful!
...
I (xxx) main: Entering deep sleep - waiting for motion on GPIO 13
```

Check your image-server - a new image should appear!

---

## Docker Scripts Reference

All scripts are in the `scripts/` directory and must be run from the `camera_max/` folder.

### `./scripts/build.sh`

Compiles the firmware.

**What it does:**
```bash
docker run --rm \
  -v "$PWD":/project \
  -w /project \
  -u $UID \
  -e HOME=/tmp \
  -e IDF_GIT_SAFE_DIR='/project' \
  espressif/idf \
  idf.py build
```

- `-v "$PWD":/project` - Mounts current directory into container
- `-u $UID` - Runs as your user (so files aren't owned by root)
- `idf.py build` - ESP-IDF build command

### `./scripts/flash.sh [device]`

Flashes firmware to the connected device.

```bash
./scripts/flash.sh              # Uses /dev/ttyUSB0 by default
./scripts/flash.sh /dev/ttyACM0 # Specify different port
```

**What it does:**
```bash
docker run --rm \
  -v "$PWD":/project \
  -w /project \
  -u $UID \
  -e HOME=/tmp \
  -e IDF_GIT_SAFE_DIR='/project' \
  --device=/dev/ttyUSB0 \
  espressif/idf \
  idf.py -p /dev/ttyUSB0 flash
```

- `--device=/dev/ttyUSB0` - Passes USB device into container

### `./scripts/monitor.sh [device]`

Opens serial monitor to see debug output.

```bash
./scripts/monitor.sh              # Uses /dev/ttyUSB0 by default
./scripts/monitor.sh /dev/ttyACM0 # Specify different port
```

Press `Ctrl+]` to exit the monitor.

### `./scripts/menuconfig.sh`

Opens the configuration menu to change settings.

```bash
./scripts/menuconfig.sh
```

After changing settings, rebuild with `./scripts/build.sh`.

---

## Image Server Integration

The camera uploads images to your existing image-server using its REST API.

### API Endpoint

```
POST /api/images/upload
```

### Request Format

```http
POST /api/images/upload HTTP/1.1
Host: 192.168.1.100:5176
Content-Type: multipart/form-data; boundary=----ESP32CameraBoundary
X-API-Key: imgsvr_test123456789

------ESP32CameraBoundary
Content-Disposition: form-data; name="client_id"

your-client-uuid-here
------ESP32CameraBoundary
Content-Disposition: form-data; name="image"; filename="capture.jpg"
Content-Type: image/jpeg

<binary JPEG data>
------ESP32CameraBoundary--
```

### Required Configuration

Before the camera can upload, you need:

1. **A running image-server** at an accessible URL
2. **An API key** with write permissions
3. **A client ID** (UUID) registered in the image-server

#### Getting a Client ID

If you need to create a client in the image-server:

```bash
cd ../image-server
node scripts/create-client.js "Camera Test Client"
# Returns: Created client with ID: xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx
```

Use this UUID in the camera's `Client ID` configuration.

#### Getting an API Key

Check if a test API key exists, or create one:

```bash
cd ../image-server
node scripts/create-api-key.js
```

### Response Format

**Success (HTTP 200):**
```json
{
  "success": true,
  "message": "Successfully uploaded 1 image(s)",
  "images": [{
    "filename": "abc123.jpg",
    "thumbnailFilename": "abc123_thumb.jpg",
    "originalFilename": "capture.jpg",
    "width": 640,
    "height": 480,
    "size": 45678
  }]
}
```

**Error (HTTP 4xx/5xx):**
```json
{
  "error": "Description of the error"
}
```

---

## Troubleshooting

### "Device /dev/ttyUSB0 not found"

1. Check if the camera is connected: `ls /dev/ttyUSB* /dev/ttyACM*`
2. Try a different USB cable (some are charge-only)
3. Check `dmesg | tail` for USB connection errors

### "Permission denied" on /dev/ttyUSB0

```bash
sudo usermod -aG dialout $USER
# Then log out and back in
```

Or temporarily:
```bash
sudo chmod 666 /dev/ttyUSB0
```

### Flash fails / times out

1. Hold the BOOT button on the camera while starting flash
2. Try a lower baud rate by editing `flash.sh`:
   ```bash
   idf.py -p $DEVICE -b 115200 flash
   ```

### "WiFi connection failed"

- Check SSID and password in menuconfig
- Ensure the camera is in range of your WiFi
- The camera only supports 2.4GHz WiFi (not 5GHz)

### "Upload failed" / HTTP errors

- Verify the image-server is running and accessible
- Check the server URL includes the port (e.g., `http://192.168.1.100:5176`)
- Verify the API key is correct
- Verify the client ID exists in the database
- Check image-server logs for errors

### Camera not waking on motion

- Check MPU-9250 connections (SDA=GPIO4, SCL=GPIO13)
- Lower the motion threshold in menuconfig (try 50mg)
- Verify I2C address (default 0x68, some boards use 0x69)

### Build errors

```bash
# Clean build directory and retry
docker run --rm -v "$PWD":/project -w /project espressif/idf idf.py fullclean
./scripts/build.sh
```

---

## Power Consumption

| State | Current Draw |
|-------|-------------|
| Deep sleep | ~10 µA |
| WiFi active | ~80-150 mA |
| Camera capture | ~200-300 mA |

With the built-in 270mAh battery, expect:
- Deep sleep standby: Several weeks
- Active captures: ~100-200 captures per charge (depending on upload time)

---

## Advanced: Manual Docker Commands

If you prefer running commands directly:

```bash
# Start interactive shell in IDF container
docker run -it --rm \
  -v "$PWD":/project \
  -w /project \
  -u $UID \
  -e HOME=/tmp \
  --device=/dev/ttyUSB0 \
  espressif/idf \
  bash

# Inside container, you can run:
idf.py build
idf.py flash
idf.py monitor
idf.py menuconfig
idf.py size          # Show firmware size breakdown
idf.py size-files    # Show per-file sizes
```

### Combined flash and monitor

```bash
docker run -it --rm \
  -v "$PWD":/project \
  -w /project \
  -u $UID \
  -e HOME=/tmp \
  --device=/dev/ttyUSB0 \
  espressif/idf \
  idf.py -p /dev/ttyUSB0 flash monitor
```

---

## License

This project is provided as-is for educational and personal use.

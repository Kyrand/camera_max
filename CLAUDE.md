# Camera Max Project - Claude Code Notes

## Hardware Setup

**Camera:** M5Stack Timer Camera X (ESP32-based with OV3660 sensor)

**IMU:** External Invensense MPU-9250 9-DOF sensor board (NOT built-in to camera)
- Connected via I2C bus
- I2C Address: 0x68
- **SDA:** GPIO 4
- **SCL:** GPIO 13
- **INT:** Connected to GPIO 13 (SCL) - required for wake trick

**Observed WHO_AM_I:** 0x70 (expected 0x71 for genuine MPU-9250 - may be clone/variant)

## Known Hardware Issue

**CRITICAL: The MPU I2C is currently not working due to a hardware design conflict.**

The MPU's INT pin (connected to GPIO 13) defaults to push-pull mode, actively driving GPIO 13 LOW. This conflicts with using GPIO 13 as I2C SCL, preventing any I2C communication with the MPU.

Attempted solutions that did NOT work:
1. Bus recovery with clock pulses - SCL stuck low
2. Push-pull override with max drive strength - Bit-bang I2C gets no ACK
3. Configuring INT as open-drain via bit-bang I2C - MPU doesn't respond

**Current Workaround: Timer-Only Capture Mode**

When the MPU is unavailable, the camera automatically switches to timer-only mode:
- Wakes every 2 seconds (for quick response to button press)
- Captures photos every 5 minutes (150 wakes * 2s = 300s)
- No motion detection, just periodic capture

This provides useful functionality until the hardware issue is resolved.

**To fix properly:** The INT pin should NOT be connected to SCL. Use a separate GPIO for the interrupt signal.

## Motion Detection Modes

### Timer Polling Mode (Default, Recommended)

The default mode uses timer-based polling to check for motion:

1. ESP32 enters deep sleep with timer wake (default: 2 seconds)
2. On timer wake: Quick I2C read of MPU's INT_STATUS register (~30ms)
3. If WOM flag (0x40) is set: Motion detected, take photo
4. If no motion: Return to deep sleep immediately

**Why polling mode?** The original "SCL Trick" has a fundamental GPIO conflict - when the MPU pulls the interrupt line LOW, it also holds SCL LOW, preventing I2C communication needed to clear the interrupt. This creates a deadlock that causes fallback to 60-second timer sleep.

**Power consumption** (2-second poll interval):
- Average current: ~200μA
- Battery life on 1000mAh: ~208 days standby
- Response latency: 0-2 seconds

**Configuration** (via menuconfig):
- `CONFIG_MOTION_USE_TIMER_POLLING=y` (default)
- `CONFIG_MOTION_POLL_INTERVAL_MS=2000` (default, range 500-30000)

### EXT0 Wake Mode (Legacy, Unreliable)

The original design reuses GPIO 13 (SCL) for both I2C clock and wake signal:

1. Before sleep: Enable MPU-9250 Wake-on-Motion (WoM) interrupt, configured as open-drain active-low
2. During sleep: ESP32 in deep sleep with GPIO13 as ext0 wake source (trigger on low)
3. Motion detected: MPU-9250 pulls its INT pin (connected to SCL) low
4. ESP32 wakes: ext0 triggered by GPIO13 going low
5. Immediately on wake: Disable WoM interrupt so SCL can function as I2C clock again

**Known issues:**
- GPIO conflict causes deadlock when interrupt isn't properly cleared
- Clone MPU chips (WHO_AM_I=0x70) may not support open-drain/active-low properly
- Falls back to 60-second timer sleep, making device unresponsive

To use EXT0 mode: Set `CONFIG_MOTION_USE_TIMER_POLLING=n` in menuconfig.

## Key Configuration

- Motion threshold: 100 mg (configurable in menuconfig)
- Poll interval: 2000 ms (configurable, polling mode only)
- I2C speed: 400 kHz
- Accelerometer range: +/- 2g
- Low power ODR: 15.63 Hz in cycle mode

## Build & Flash

**IMPORTANT: Always kill monitor sessions before flashing!**
```bash
# Kill any running monitor sessions first (Docker-based monitors hold the port)
pkill -f "idf.py.*monitor"; pkill -f "idf_monitor"; pkill -f "esp_idf_monitor"
docker ps -q --filter ancestor=espressif/idf | xargs -r docker stop

# Then build/flash
./scripts/build.sh    # Build with Docker
./scripts/flash.sh    # Flash (has auto-kill but Docker monitors may persist)
./scripts/monitor.sh  # Serial monitor (interactive)
make monitor-log      # Capture 10s of logs (non-interactive, for debugging)
```

If flashing fails with "device reports readiness to read but returned no data" or "Invalid head of packet", there's likely a stale monitor session holding the serial port.

### Clean Rebuild (when changing Kconfig options)

If you modify Kconfig options in `sdkconfig.defaults`, you need to delete the existing `sdkconfig` and rebuild:
```bash
rm sdkconfig
./scripts/build.sh
./scripts/flash.sh
```

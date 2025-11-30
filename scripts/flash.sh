#!/bin/bash
# Flash the ESP-IDF project using Docker
# Usage: ./scripts/flash.sh [device]
# Example: ./scripts/flash.sh /dev/ttyUSB0

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(dirname "$SCRIPT_DIR")"
DEVICE=${1:-/dev/ttyUSB0}

cd "$PROJECT_DIR" || exit 1

if [ ! -e "$DEVICE" ]; then
    echo "Error: Device $DEVICE not found"
    echo "Available devices:"
    ls -la /dev/ttyUSB* /dev/ttyACM* 2>/dev/null || echo "  No USB serial devices found"
    exit 1
fi

# Kill any processes using the serial port (e.g., stale monitor sessions)
if pids=$(lsof -t "$DEVICE" 2>/dev/null); then
    echo "Killing processes using $DEVICE: $pids"
    kill $pids 2>/dev/null
    sleep 1
fi

# Stop any Docker containers using espressif/idf (likely monitor sessions)
echo "Stopping any espressif/idf Docker containers..."
docker ps -q --filter ancestor=espressif/idf 2>/dev/null | xargs -r docker stop 2>/dev/null
sleep 1

docker run --rm \
  -v "$PROJECT_DIR":/project \
  -w /project \
  -u $UID \
  -e HOME=/tmp \
  -e IDF_GIT_SAFE_DIR='/project' \
  --device="$DEVICE" \
  espressif/idf \
  idf.py -p "$DEVICE" -b 115200 flash

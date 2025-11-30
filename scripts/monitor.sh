#!/bin/bash
# Monitor serial output using Docker
# Usage: ./scripts/monitor.sh [device]
# Example: ./scripts/monitor.sh /dev/ttyUSB0
# Press Ctrl+] to exit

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

echo "Starting monitor on $DEVICE (press Ctrl+] to exit)"

docker run --rm -it \
  -v "$PROJECT_DIR":/project \
  -w /project \
  -u $UID \
  -e HOME=/tmp \
  --device="$DEVICE" \
  espressif/idf \
  idf.py -p "$DEVICE" monitor

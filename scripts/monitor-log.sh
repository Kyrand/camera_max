#!/bin/bash
# Capture serial monitor output for a fixed duration
# Usage: ./scripts/monitor-log.sh [seconds] [device]
# Example: ./scripts/monitor-log.sh 10 /dev/ttyUSB0

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(dirname "$SCRIPT_DIR")"
DURATION=${1:-10}
DEVICE=${2:-/dev/ttyUSB0}

cd "$PROJECT_DIR" || exit 1

# Kill any existing monitor sessions first
"$SCRIPT_DIR/kill-monitor.sh" >/dev/null 2>&1

if [ ! -e "$DEVICE" ]; then
    echo "Error: Device $DEVICE not found" >&2
    exit 1
fi

echo "Capturing serial output for ${DURATION}s from $DEVICE..." >&2

# Use timeout with stty to read raw serial data
stty -F "$DEVICE" 115200 raw -echo -echoe -echok
timeout "$DURATION" cat "$DEVICE" 2>/dev/null | tr -d '\r'

echo "" >&2
echo "Done" >&2

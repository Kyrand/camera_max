#!/bin/bash
# Kill any running monitor sessions that might be holding the serial port

echo "Killing monitor processes..."

# Kill native monitor processes
pkill -f "idf.py.*monitor" 2>/dev/null
pkill -f "idf_monitor" 2>/dev/null
pkill -f "esp_idf_monitor" 2>/dev/null

# Stop Docker containers running espressif/idf (likely monitor sessions)
CONTAINERS=$(docker ps -q --filter ancestor=espressif/idf 2>/dev/null)
if [ -n "$CONTAINERS" ]; then
    echo "Stopping Docker containers: $CONTAINERS"
    echo "$CONTAINERS" | xargs -r docker stop 2>/dev/null
fi

echo "Done"

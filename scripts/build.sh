#!/bin/bash
# Build the ESP-IDF project using Docker
# Usage: ./scripts/build.sh

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(dirname "$SCRIPT_DIR")"

cd "$PROJECT_DIR" || exit 1

docker run --rm \
  -v "$PROJECT_DIR":/project \
  -w /project \
  -u $UID \
  -e HOME=/tmp \
  -e IDF_GIT_SAFE_DIR='/project' \
  espressif/idf \
  idf.py build

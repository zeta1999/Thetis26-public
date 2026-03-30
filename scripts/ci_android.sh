#!/usr/bin/env bash
# Thetis Android CI — build the Android app (no device needed).
#
# Validates that the JNI bridge, C++ code, and Gradle project compile
# successfully for arm64-v8a. Does NOT require a connected device.
#
# Usage:
#   scripts/ci_android.sh           # build debug APK
#   scripts/ci_android.sh --lint    # build + lint (slower)
#
# Prerequisites:
#   - Android SDK with NDK 27 and platform 34
#   - Java 17
#   - ANDROID_HOME set (or ~/Library/Android/sdk auto-detected)
#
# Exit codes:
#   0 = success
#   1 = build failure
#   2 = lint failure (--lint mode only)

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
ANDROID_DIR="$PROJECT_DIR/android"

RED='\033[0;31m'
GREEN='\033[0;32m'
NC='\033[0m'

# Auto-detect ANDROID_HOME
if [ -z "${ANDROID_HOME:-}" ]; then
    if [ -d "$HOME/Library/Android/sdk" ]; then
        export ANDROID_HOME="$HOME/Library/Android/sdk"
    elif [ -d "/usr/local/lib/android/sdk" ]; then
        export ANDROID_HOME="/usr/local/lib/android/sdk"
    else
        echo -e "${RED}ERROR: ANDROID_HOME not set${NC}"
        exit 1
    fi
fi

echo "=== Thetis Android CI ==="
echo "  ANDROID_HOME: $ANDROID_HOME"

# Ensure local.properties
if [ ! -f "$ANDROID_DIR/local.properties" ]; then
    echo "sdk.dir=$ANDROID_HOME" > "$ANDROID_DIR/local.properties"
fi

cd "$ANDROID_DIR"

# Check for gradlew
if [ ! -f gradlew ]; then
    echo -e "${RED}ERROR: gradlew not found. Run scripts/build-android.sh first.${NC}"
    exit 1
fi

# Build
echo "==> Building debug APK (arm64-v8a)..."
START=$(date +%s)

./gradlew assembleDebug --no-daemon --console=plain 2>&1

END=$(date +%s)
ELAPSED=$((END - START))

APK=$(find app/build/outputs/apk/debug -name '*.apk' 2>/dev/null | head -1)
if [ -z "$APK" ]; then
    echo -e "${RED}BUILD FAILED: no APK produced${NC}"
    exit 1
fi

APK_SIZE=$(du -h "$APK" | cut -f1)
echo -e "${GREEN}BUILD OK${NC} ($ELAPSED s, APK: $APK_SIZE)"

# Optional lint
if [ "${1:-}" = "--lint" ]; then
    echo "==> Running lint..."
    if ./gradlew lint --no-daemon --console=plain 2>&1; then
        echo -e "${GREEN}LINT OK${NC}"
    else
        echo -e "${RED}LINT FAILED${NC}"
        exit 2
    fi
fi

echo -e "${GREEN}=== Android CI passed ===${NC}"

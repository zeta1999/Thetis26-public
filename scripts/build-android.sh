#!/usr/bin/env bash
# Build the Thetis sensor Android app.
#
# Usage:
#   scripts/build-android.sh          # build debug APK
#   scripts/build-android.sh install  # build + install on connected device
#   scripts/build-android.sh clean    # clean build artifacts
#
# Prerequisites:
#   - Android SDK with NDK 27 and platform 34
#   - Java 17
#   - ANDROID_HOME set (or ~/Library/Android/sdk exists)

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
ANDROID_DIR="$PROJECT_DIR/android"

# Auto-detect ANDROID_HOME
if [ -z "${ANDROID_HOME:-}" ]; then
    if [ -d "$HOME/Library/Android/sdk" ]; then
        export ANDROID_HOME="$HOME/Library/Android/sdk"
    else
        echo "ERROR: ANDROID_HOME not set and ~/Library/Android/sdk not found"
        exit 1
    fi
fi

echo "=== Thetis Sensor Android Build ==="
echo "  ANDROID_HOME: $ANDROID_HOME"
echo "  Project: $PROJECT_DIR"

# Ensure local.properties exists
if [ ! -f "$ANDROID_DIR/local.properties" ]; then
    echo "sdk.dir=$ANDROID_HOME" > "$ANDROID_DIR/local.properties"
fi

# Download Gradle wrapper if missing
if [ ! -f "$ANDROID_DIR/gradlew" ]; then
    echo "==> Downloading Gradle wrapper..."
    cd "$ANDROID_DIR"
    # Use gradle init to create wrapper, or download directly
    if command -v gradle &>/dev/null; then
        gradle wrapper --gradle-version 8.5
    else
        echo "ERROR: gradlew not found and 'gradle' not installed."
        echo "Install via: brew install gradle"
        exit 1
    fi
fi

cd "$ANDROID_DIR"

case "${1:-build}" in
    build)
        echo "==> Building debug APK..."
        ./gradlew assembleDebug --no-daemon
        APK=$(find app/build/outputs/apk/debug -name '*.apk' 2>/dev/null | head -1)
        if [ -n "$APK" ]; then
            echo "==> APK: $APK ($(du -h "$APK" | cut -f1))"
        fi
        ;;
    install)
        echo "==> Building + installing..."
        ./gradlew assembleDebug --no-daemon
        APK=$(find app/build/outputs/apk/debug -name '*.apk' 2>/dev/null | head -1)
        if [ -z "$APK" ]; then
            echo "ERROR: APK not found"
            exit 1
        fi
        adb install -r "$APK"
        echo "==> Launching..."
        adb shell am start -n com.thetis.sensor/.MainActivity
        ;;
    clean)
        echo "==> Cleaning..."
        ./gradlew clean --no-daemon
        ;;
    *)
        echo "Usage: $0 [build|install|clean]"
        exit 1
        ;;
esac

echo "=== Done ==="

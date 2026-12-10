#!/usr/bin/env bash
set -euo pipefail

# Build cpptrader on macOS with Apple Clang and Homebrew dependencies.
# Required packages and setup are documented in README_MACOS.md.
cd "$(dirname "$0")"

BUILD_DIR="${BUILD_DIR:-build-macos}"
if command -v sysctl >/dev/null 2>&1; then
    JOBS="${JOBS:-$(sysctl -n hw.ncpu)}"
else
    JOBS="${JOBS:-4}"
fi

# Help CMake and pkg-config find Homebrew packages on both Apple Silicon
# (/opt/homebrew) and Intel (/usr/local) installations.
if command -v brew >/dev/null 2>&1; then
    BREW_PREFIX="$(brew --prefix)"
    export CMAKE_PREFIX_PATH="${BREW_PREFIX}${CMAKE_PREFIX_PATH:+:$CMAKE_PREFIX_PATH}"
    export PKG_CONFIG_PATH="${BREW_PREFIX}/lib/pkgconfig:${PKG_CONFIG_PATH:-}"
fi

cmake -S . -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release
cmake --build "$BUILD_DIR" -j"$JOBS"
ctest --test-dir "$BUILD_DIR" --output-on-failure

echo
echo "Built binaries:"
echo "  $BUILD_DIR/cpptrader"
echo "  $BUILD_DIR/cpptrader_tests"
echo "  $BUILD_DIR/cleanup_alpaca_duplicates"

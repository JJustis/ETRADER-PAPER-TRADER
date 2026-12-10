#!/usr/bin/env bash
set -euo pipefail

# Build the Linux x86_64 binaries from the complete source tree.
# Required Debian/Ubuntu packages are documented in README_LINUX.md.
cd "$(dirname "$0")"

BUILD_DIR="${BUILD_DIR:-build-linux}"
JOBS="${JOBS:-$(nproc)}"

cmake -S . -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release
cmake --build "$BUILD_DIR" -j"$JOBS"
ctest --test-dir "$BUILD_DIR" --output-on-failure

echo
echo "Built binaries:"
echo "  $BUILD_DIR/cpptrader"
echo "  $BUILD_DIR/cpptrader_tests"
echo "  $BUILD_DIR/cleanup_alpaca_duplicates"

#!/usr/bin/env bash
# Cross-compiles cpptrader.exe for Windows x86_64 using MinGW-w64,
# linking against the prebuilt win-deps/ libraries (GLFW, cURL,
# OpenSSL) brought over from the VoxelGame project's Windows build
# setup, plus a vendored nlohmann/json.hpp (header-only).
#
# Produces dist/windows/cpptrader.exe plus the DLLs it needs alongside
# it, ready to zip up and hand to a Windows user.
set -euo pipefail
cd "$(dirname "$0")"

CXX=x86_64-w64-mingw32-g++
OUT_DIR=dist/windows
mkdir -p "$OUT_DIR"

IMGUI_DIR=third_party/imgui
WIN_DEPS=win-deps

INCLUDES=(
    -Isrc
    -I"$IMGUI_DIR"
    -I"$IMGUI_DIR/backends"
    -I"$WIN_DEPS/include"
    -Ithird_party
)

# GLFW/OpenGL/cURL/OpenSSL static libs from win-deps, plus the Windows
# system libs GLFW/cURL/OpenSSL themselves need when statically linked
# (winsock, crypto providers, etc.) -- same shape as the VoxelGame
# Windows link line.
LIBS=(
    -L"$WIN_DEPS/lib"
    -lglfw3
    -lcurl
    -lssl
    -lcrypto
    -lz
    -lopengl32
    -lgdi32
    -lws2_32
    -lcrypt32
    -lwinmm
    -lole32
    -lbcrypt
    -lwldap32
    -static-libgcc
    -static-libstdc++
    -static
    -lpthread
)

CXXFLAGS=(-std=c++20 -O2 -DCURL_STATICLIB -mwindows)

SRCS=(
    src/main.cpp
    src/market/MarketData.cpp
    src/brokers/PaperBroker.cpp
    src/autotrader_bot.cpp
    src/strategies/GeneticTuner.cpp
    src/strategies/ClassicSwingBot.cpp
    src/strategies/VolAdaptiveBot.cpp
    src/ui/UiApp.cpp
    src/brokers/OAuth1.cpp
    src/brokers/EtradeBroker.cpp
    src/brokers/AlpacaBroker.cpp
    src/core/PersistenceStore.cpp
    src/core/AlpacaCredentials.cpp
    src/risk/AccountRiskManager.cpp
    "$IMGUI_DIR/imgui.cpp"
    "$IMGUI_DIR/imgui_draw.cpp"
    "$IMGUI_DIR/imgui_tables.cpp"
    "$IMGUI_DIR/imgui_widgets.cpp"
    "$IMGUI_DIR/imgui_demo.cpp"
    "$IMGUI_DIR/backends/imgui_impl_glfw.cpp"
    "$IMGUI_DIR/backends/imgui_impl_opengl3.cpp"
)

echo "Compiling cpptrader.exe for Windows x86_64..."
"$CXX" "${CXXFLAGS[@]}" "${INCLUDES[@]}" "${SRCS[@]}" "${LIBS[@]}" -o "$OUT_DIR/cpptrader.exe"

echo "Done: $OUT_DIR/cpptrader.exe"
echo "(statically linked -- no runtime DLLs needed, just standard Windows system DLLs)"
ls -la "$OUT_DIR"

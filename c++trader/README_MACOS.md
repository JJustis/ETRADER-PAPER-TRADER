# C++ Trader on macOS

This is a source build. No macOS executable is included because macOS
binaries must be compiled on macOS for the target architecture.

## Requirements

Install Xcode Command Line Tools, then install the third-party dependencies
with Homebrew:

```bash
xcode-select --install
brew install cmake pkg-config glfw curl openssl nlohmann-json
```

The project uses GLFW/OpenGL for its desktop UI, libcurl for HTTP, OpenSSL
for OAuth/crypto support, and nlohmann-json for JSON parsing. Dear ImGui is
included in `third_party/imgui`, so it does not need a separate install.

## Build and test

From the project root:

```bash
./build_macos.sh
./build-macos/cpptrader
```

The script configures CMake, builds the application/tests/cleanup utility,
and runs the complete test suite. Override the output directory or parallelism
with `BUILD_DIR=...` and `JOBS=...`.

## Configuration

At runtime, credentials and saved state are read from the current user's home:

- `~/.cpptrader_alpaca.json` — Alpaca `api_key` and `api_secret`
- `~/.cpptrader_state.json` — saved account/bot/UI state

No credentials or account state are included in this source package.

When Alpaca credentials are configured, the broker dropdown includes
`Alpaca Paper (v3 - Paper clone)`. It uses the local Paper broker's cash/share
reservation and average-cost rules while Alpaca remains the real execution
venue.

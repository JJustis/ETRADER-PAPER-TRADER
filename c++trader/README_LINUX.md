# C++ Trader on Linux

## Install build dependencies (Debian/Ubuntu)

```bash
sudo apt install build-essential cmake pkg-config \
  libglfw3-dev libcurl4-openssl-dev nlohmann-json3-dev \
  libgl1-mesa-dev libssl-dev
```

## Build from source

```bash
./build_linux.sh
./build-linux/cpptrader
```

The script builds the application, tests, and the Alpaca cleanup utility,
then runs the complete test suite. Set `BUILD_DIR` or `JOBS` to override
the defaults.

## Runtime requirements

The Linux executable is dynamically linked. The target machine needs the
packages above, or their equivalent shared libraries, plus an active
graphical session with OpenGL/GLFW support.

Runtime configuration is read from:

- `~/.cpptrader_alpaca.json` for Alpaca credentials (`api_key` and `api_secret`)
- `~/.cpptrader_state.json` for saved bot/account UI state

Use the local Paper broker for a fully local simulation. Alpaca Paper is a
remote paper account and follows Alpaca's market hours and executable quotes.
The broker dropdown also includes `Alpaca Paper (v3 - Paper clone)`. v3 uses
the local Paper broker's submission-time cash/share reservations and
average-cost bookkeeping while sending the actual orders to Alpaca.

# pcmon

[![CI](https://github.com/Selenyc/luckfox-pcmon/actions/workflows/ci.yml/badge.svg)](https://github.com/Selenyc/luckfox-pcmon/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/Selenyc/luckfox-pcmon)](https://github.com/Selenyc/luckfox-pcmon/releases/latest)

[English](README.md) | [简体中文](README.zh-CN.md)

pcmon puts your PC's hardware status on a small screen. A Python script on the PC samples
CPU, memory, GPU, VRAM and network throughput once a second and sends it over the USB
virtual network adapter (RNDIS) to a Luckfox Pico Mini B, where a C program draws it on a
2.4" ST7789 display.

It also exposes a local HTTP endpoint on the PC, so another program on the same machine can
push a full-screen image to the display for a few seconds.

## What the screen shows

- CPU and GPU: usage, temperature, power, clock, fan speed, with a usage bar
- Memory and VRAM usage
- Download and upload throughput
- The last 60 seconds of CPU/GPU usage and temperature as two line charts
- Temperature turns yellow above 75 °C and red above 85 °C (3 °C hysteresis, so it does not flicker)
- A status line with the frame sequence number, lost frames and CRC errors. When no valid
  frame arrives for 3 seconds the screen goes grey and shows `DISCONNECTED`

Values the PC cannot read are shown as `--` instead of a stale number.

## What you need

- A Luckfox Pico Mini B (RV1103) running the stock firmware, reachable over USB RNDIS.
  Its default address is `172.32.0.93`.
- A 2.4" ST7789 display, 240x320, SPI.
- A PC. Windows gets everything; Linux and macOS work with a few values missing, see
  [Platform notes](#platform-notes).

### Wiring

The pin names below are the silkscreen labels on the Luckfox Pico Mini B.

| Display pin | Board pin |
|---|---|
| SCL | GPIO1_C1 (SPI0_CLK) |
| SDA | GPIO1_C2 (SPI0_MOSI) |
| CS | GPIO1_C0 (SPI0_CS0) |
| DC | GPIO1_C4 (gpio52) |
| RES | GPIO1_C5 (gpio53) |
| BLK | GPIO1_D0 (gpio56) |

## Install from Releases

Download the files for your version from [GitHub Releases](https://github.com/Selenyc/luckfox-pcmon/releases).
`SHA256SUMS.txt` lists the SHA-256 of both archives. Use `sha256sum -c SHA256SUMS.txt`
on Linux, or compare `Get-FileHash -Algorithm SHA256` output with the matching entry on Windows.

### Luckfox board (`.tar.gz`)

`luckfox-pcmon-v1.0.0-luckfox-armhf-board.tar.gz` contains a static ARM hard-float
executable built on Ubuntu with `gcc-arm-linux-gnueabihf` (`arm-linux-gnueabihf-gcc -static`).
Use it on the Luckfox Pico Mini B (RV1103). Connect the board over USB RNDIS and verify that
its stock address `172.32.0.93` is reachable. If you set a static IPv4 address on the PC's
RNDIS adapter, `172.32.0.100` with mask `255.255.255.0` is an example. Use an unused address
in the board's subnet.

Enable SPI0 in the board firmware before starting pcmon. Copy the archive to the board,
SSH in as root, and run these commands from the directory containing the archive. The
SPI backend needs `/dev/spidev0.0` and sysfs GPIO support.

```sh
tar -xzf luckfox-pcmon-v1.0.0-luckfox-armhf-board.tar.gz
if [ -x /etc/init.d/S99pcmon ]; then /etc/init.d/S99pcmon stop; fi
mkdir -p /etc/pcmon
cp pcmon /usr/bin/pcmon
cp scripts/S99pcmon scripts/S99overlay /etc/init.d/
cp board/dts/st7789-fbtft.dts /etc/pcmon/
chmod 755 /usr/bin/pcmon /etc/init.d/S99pcmon /etc/init.d/S99overlay
```

For the framebuffer backend, your firmware needs fbtft/ST7789 support, the Luckfox
configfs overlay interface, and the GPIO1 phandle expected by the included DTS. With
`dtc` installed on the board, compile and load the overlay before starting the service:

```sh
dtc -q -I dts -O dtb -o /etc/pcmon/st7789-fbtft.dtbo /etc/pcmon/st7789-fbtft.dts &&
  /etc/init.d/S99overlay start && /etc/init.d/S99pcmon start
```

For SPI, leave the DTBO absent. To switch back from framebuffer, stop pcmon, unload the
overlay, and move the DTBO aside so it will not load on the next boot:

```sh
/etc/init.d/S99pcmon stop && /etc/init.d/S99overlay stop &&
  mv /etc/pcmon/st7789-fbtft.dtbo /etc/pcmon/st7789-fbtft.dtbo.disabled
```

Once `/dev/spidev0.0` is available, run `/etc/init.d/S99pcmon start` to start with SPI.
If you changed the board's RNDIS IPv4 address, put the new address on one line in
`/etc/pcmon/listen-ip` before starting the service. A manual start can also pass `pcmon -a <board-ip>`.

### Windows PC (`.zip`)

Extract `luckfox-pcmon-v1.0.0-windows-pc.zip`, install Python 3.11 or later, and follow
[Run the PC side](#run-the-pc-side) to install dependencies and start the sender. If the
board uses a custom address, set `--host` or `PCMON_HOST` to that address.
Without MSI Afterburner readings, CPU temperature, power and clock show `--`. Without
working NVML, GPU and VRAM readings show `--`. CPU usage, memory and network readings
are still available through psutil.

See [CHANGELOG.md](CHANGELOG.md) for release changes.

## How it works

```
pc/sender.py ──TCP 9000──▶ board/pcmon ──SPI or /dev/fb0──▶ ST7789
```

The board is the server and serves one connection at a time; a new connection replaces the
old one, which is what makes unplugging and replugging the USB cable work without a restart.
The main loop uses `poll()` with a 1 second timeout and a monotonic clock.

Frames are binary, big-endian, and carry a CRC-16/CCITT-FALSE checksum:

```
| A5 5A | version(1) | type(1) | seq(2) | len(2) | payload(len) | crc16(2) |
```

There are five frame types: hardware status (26 byte payload), sensors (power, clock, fan),
image chunk, image commit, and display mode. Unknown types with a valid CRC are skipped
rather than treated as errors, so the PC side can grow new frame types without breaking an
old board binary. The full field tables are in [docs/design.md](https://github.com/Selenyc/luckfox-pcmon/blob/main/docs/design.md).

The display has two backends, selected with `-b`:

- `fb` (used at boot when available): a device tree overlay hands the panel to the kernel
  `fbtft` driver, and the program just writes pixels into `/dev/fb0`
- `spi`: the program drives the panel itself through sysfs GPIO and spidev

## Build and deploy the board side

The board binary is cross-compiled and statically linked. Use `arm-linux-gnueabihf-gcc`
on Linux or WSL, as in the release build, or set `CROSS` to your compatible SDK toolchain
prefix. `make test` uses the host GCC with ASan and UBSan.

```bash
cd board
make test        # host unit tests, with ASan and UBSan
make             # cross-compile board/pcmon
make deploy      # copy binary, init scripts and overlay source to the board, then restart
```

`make deploy` defaults to `root@172.32.0.93`. For a custom address, configure
`/etc/pcmon/listen-ip` on the board and override the SSH target:

```bash
make deploy BOARD=root@<ip>
```

On the board:

```sh
/etc/init.d/S99pcmon {start|stop|restart|status}     # pcmon with a supervisor loop
/etc/init.d/S99overlay {start|stop|status}           # load or unload the fbtft overlay
cat /tmp/pcmon.log                                   # supervisor and per-minute statistics

pcmon -b fb -p 9000 -t 3       # run by hand: backend, port, disconnect timeout in seconds
pcmon -b spi -s 10000000       # SPI backend only: bus speed in Hz
pcmon -b fb -B 100             # benchmark: draw 100 frames of fake data, print timings, exit
```

The supervisor restarts pcmon after 2 seconds if it exits. The SPI fallback steps are in
[Install from Releases](#install-from-releases).

## Run the PC side

```powershell
cd pc
python -m venv .venv
.venv\Scripts\python.exe -m pip install -r requirements.txt

.venv\Scripts\python.exe sender.py -v          # foreground, logs to the console
powershell -File install_autostart.ps1         # start at logon, no window, logs to ..\logs\sender.log
powershell -File install_autostart.ps1 -Uninstall
```

`sender.py` options:

| Option | Environment variable | Default | Meaning |
|---|---|---|---|
| `--host` | `PCMON_HOST` | `172.32.0.93` | Board address (the stock RNDIS address) |
| `--port` | | `9000` | TCP port on the board |
| `--bind` | `PCMON_BIND` | not bound | Local source address |
| `--interval` | | `1.0` | Seconds between samples |
| `--api-port` | | `9001` | Local HTTP port, `0` disables it |
| `--api-token` | `PCMON_API_TOKEN` | empty | Token required by the local HTTP endpoint |
| `--log` | | console | Log file path |
| `-v` | | off | Log every frame |

About `--bind`: the sender leaves the source address unset by default. `172.32.0.100`
is an example PC RNDIS address. Binding to an address your adapter does not have fails
immediately with WinError 10049. If your network has a transparent proxy, it will happily
accept connections to `172.32.x.x` and throw the data away, so the program would look
connected while the board shows nothing. Set `--bind` to your own USB adapter address in
that case: when the adapter is gone the connection fails fast instead of hanging.

Reconnection backs off 5, 10, 20, 40, 60 seconds (60 is the cap). The same connection error
is logged in full once and then summarised every 10 minutes, so a long outage does not
rotate away the start of the outage in the log.

## Local HTTP push API

`sender.py` listens on `127.0.0.1:9001` only. Nothing outside the machine can reach it.

| Method | Path | Body / query |
|---|---|---|
| GET | `/health` | returns `{"ok": true, "connected": bool}` |
| GET | `/metrics` | returns the most recent sample as JSON |
| POST | `/image?hold=15` | body is exactly 153600 bytes: 240x320 big-endian RGB565 |
| POST | `/mode?mode=0` or `1` | no body; `0` returns to the monitor page, `1` shows the last image |

```powershell
# push a raw frame and show it for 10 seconds
Invoke-WebRequest -Uri "http://127.0.0.1:9001/image?hold=10" -Method Post -InFile frame.rgb565
# back to the monitor page
Invoke-WebRequest -Uri "http://127.0.0.1:9001/mode?mode=0" -Method Post
```

Security boundary:

- The socket is bound to `127.0.0.1`, so other machines on the LAN cannot connect.
- With `--api-token` / `PCMON_API_TOKEN` set, every request must carry `X-API-Token: <token>`
  or `Authorization: Bearer <token>`; anything else gets 401. Tokens are compared in
  constant time.
- Without a token, any program on the machine can push images. That is the default.
- A non-integer `Content-Length`, `hold` or `mode` gets a 400 and never reaches the send queue.

The push queue holds 4 items and drops the oldest when full, so the display always ends up
showing the newest frame. A push wakes the send loop immediately instead of waiting for the
next 1 second sample tick.

## Platform notes

Windows is the fully supported platform:

- CPU, memory and network come from psutil
- GPU usage, temperature, VRAM, power, clock and fan come from NVML (`nvidia-ml-py`)
- CPU temperature, power and clock come from MSI Afterburner's shared memory
  (`afterburner.py`). Reading CPU temperature on Windows otherwise needs a kernel driver.
  If Afterburner is not running, these three values are sent as "no data"
- `install_autostart.ps1` registers a scheduled task that starts the sender 15 seconds after
  logon, plus a 1 minute watchdog trigger

Linux and macOS run the same `sender.py`, with these differences:

- `afterburner.py` returns nothing outside Windows, so CPU temperature, power and clock
  show `--`
- NVML works if you have an NVIDIA driver and `nvidia-ml-py` installed; without it the GPU
  fields show `--`
- There is no autostart helper script; use systemd, launchd or whatever you prefer
- The board side needs the cross toolchain; the host unit tests need plain gcc

## Font and licenses

The code is MIT licensed, see [LICENSE](LICENSE).

`board/src/font.h` is generated, not hand written. `pc/gen_font.py` renders ASCII 32-126
from an open source monospaced font into two bitmap sets, 8x16 and 16x32. The checked-in
file was generated from **Cascadia Mono**, which is licensed under the SIL Open Font
License 1.1. The board archive includes `THIRD_PARTY_NOTICES.md` with the copyright and
license text. [Third-party notices](https://github.com/Selenyc/luckfox-pcmon/blob/main/THIRD_PARTY_NOTICES.md)

To regenerate the header with another font:

```bash
cd pc
python -m pip install -r requirements-dev.txt   # Pillow
python gen_font.py                              # pick the first candidate that is installed
python gen_font.py --font /path/to/SomeMono.ttf # or name the file yourself
```

The script looks for Cascadia Mono, DejaVu Sans Mono, Liberation Mono and JetBrains Mono in
the usual system locations. The pixel size is chosen automatically so the widest glyph fits
the cell, and the header records which font and license were used.

## Tests

```bash
cd pc
python -m unittest discover -v     # protocol, backoff and log throttling, local HTTP API

cd ../board
make test                          # host C tests with ASan and UBSan
```

## Layout

```
board/    board side C program
  src/      main.c lcd.c ui.c protocol.c history.c alarm.c, generated font.h
  tests/    host unit tests and the checked-in test vectors
  dts/      st7789-fbtft.dts, the device tree overlay for the fb backend
pc/       PC side Python
  sender.py            sampling, sending, local push API, single instance
  protocol.py          frame format, same as board/src/protocol.c
  afterburner.py       MSI Afterburner shared memory reader
  fault_inject.py      sends malformed data to the board on purpose
  gen_font.py          generates board/src/font.h
  gen_vectors.py       generates board/tests/vectors.bin
  run_hidden.py        starts sender.py without a console window
  install_autostart.ps1  Windows scheduled task
scripts/  S99overlay and S99pcmon, installed to /etc/init.d on the board
docs/     design.md
```

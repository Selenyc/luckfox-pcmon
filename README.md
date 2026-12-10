# pcmon

[![CI](https://github.com/Selenyc/luckfox-pcmon/actions/workflows/ci.yml/badge.svg)](https://github.com/Selenyc/luckfox-pcmon/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/Selenyc/luckfox-pcmon)](https://github.com/Selenyc/luckfox-pcmon/releases/latest)

[English](README.md) | [简体中文](README.zh-CN.md)

pcmon puts your PC's hardware status on a small screen. A Python script on the PC samples
CPU, memory, GPU, VRAM and network throughput once a second and sends it over the USB
virtual network adapter (RNDIS) to a Luckfox Pico Mini B, where a C program draws it on a
2.4" ST7789 display.

It can also expose a local HTTP endpoint on the PC, so another program on the same machine
can push a full-screen image to the display for a few seconds. That endpoint is off by
default and has to be turned on explicitly.

## What the screen shows

- CPU and GPU: usage, temperature, power, clock, fan speed, with a usage bar
- Memory and VRAM usage
- Download and upload throughput
- The last 60 seconds of CPU/GPU usage and temperature as two line charts
- Temperature turns yellow above 75 °C and red above 85 °C (3 °C hysteresis, so it does not flicker)
- A status line with the frame sequence number, lost frames and CRC errors. When no valid
  frame arrives for 3 seconds the screen goes grey and shows `DISCONNECTED`. That means
  the telemetry timed out: it usually is a dropped or stalled link, but the TCP connection
  can still be open while the PC sends nothing usable

Values the PC cannot read are shown as `--` instead of a stale number.

## What you need

- A Luckfox Pico Mini B (RV1103) running the stock firmware, reachable over USB RNDIS.
  Its default address is `172.32.0.93`.
- A 2.4" ST7789 display, 240x320, SPI.
- A PC with Python 3.11 or later. The sender runs on Windows, Linux and macOS, but what
  it can read depends on what is installed:
  - CPU usage, memory and network need only `psutil`
  - GPU usage, temperature, VRAM, power, clock and fan need an NVIDIA GPU with a working
    driver and NVML (`nvidia-ml-py`)
  - CPU temperature, power and clock are read from MSI Afterburner's shared memory, so
    they need MSI Afterburner running on Windows; without it these three values show `--`

  See [Platform notes](#platform-notes).

### Wiring

The pin names below are the silkscreen labels on the Luckfox Pico Mini B. The board is
3.3 V only: connect the display's VCC to a 3.3 V pin and its GND to a board GND, and do
not feed it 5 V. All signal pins are 3.3 V CMOS; the display's inputs are 3.3 V tolerant
in the common ST7789 modules, so wire them straight through, no level shifter.

| Display pin | Board pin |
|---|---|
| VCC | 3.3 V |
| GND | GND |
| SCL | GPIO1_C1 (SPI0_CLK) |
| SDA | GPIO1_C2 (SPI0_MOSI) |
| CS | GPIO1_C0 (SPI0_CS0) |
| DC | GPIO1_C4 (gpio52) |
| RES | GPIO1_C5 (gpio53) |
| BLK | GPIO1_D0 (gpio56) |

## Install from Releases

Download the files for your version from [GitHub Releases](https://github.com/Selenyc/luckfox-pcmon/releases).
A release contains two files:

- `luckfox-pcmon-v1.0.1-windows-pc.zip` — the PC side
- `SHA256SUMS.txt` — the SHA-256 of that archive

Use `sha256sum -c SHA256SUMS.txt` on Linux, or compare `Get-FileHash -Algorithm SHA256`
output with the matching entry on Windows.

**There is no prebuilt board binary in the release.** The ARM executable is statically
linked against Ubuntu's glibc, and redistributing such a binary would mean shipping the
complete corresponding LGPL 2.1 source material for glibc. So the release ships the PC
side pre-packaged and the rest as source: build the board binary yourself with
`make -C board`, see [Build and deploy the board side](#build-and-deploy-the-board-side).
The source archives GitHub attaches to every release contain everything needed for that.

### Windows PC (`.zip`)

Extract `luckfox-pcmon-v1.0.1-windows-pc.zip`, install Python 3.11 or later, and follow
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
on Linux or WSL (`apt install gcc-arm-linux-gnueabihf`), or set `CROSS` to your
compatible SDK toolchain prefix. `make test` uses the host GCC with ASan and UBSan.

```bash
cd board
make test        # host unit tests, with ASan and UBSan
make             # cross-compile board/pcmon
make deploy      # copy binary, init scripts and overlay source to the board, then restart
```

`make deploy` compiles first, backs the old `/usr/bin/pcmon` up to `/usr/bin/pcmon.bak`,
uploads the new binary as `/usr/bin/pcmon.new` and swaps it in only after the overlay
compiles; if the services fail to start it restores the backup. It defaults to
`root@172.32.0.93`. For a custom address, configure `/etc/pcmon/listen-ip` on the board
and override the SSH target:

```bash
make deploy BOARD=root@<ip>
```

To install by hand instead, copy `board/pcmon`, `scripts/S99pcmon`, `scripts/S99overlay`
and `board/dts/st7789-fbtft.dts` to the board and run this as root:

```sh
if [ -x /etc/init.d/S99pcmon ]; then /etc/init.d/S99pcmon stop; fi
mkdir -p /etc/pcmon /var/log/pcmon && chmod 700 /var/log/pcmon
cp pcmon /usr/bin/pcmon
cp S99pcmon S99overlay /etc/init.d/
cp st7789-fbtft.dts /etc/pcmon/
chmod 755 /usr/bin/pcmon /etc/init.d/S99pcmon /etc/init.d/S99overlay
```

Enable SPI0 in the board firmware before starting pcmon. The SPI backend needs
`/dev/spidev0.0` and sysfs GPIO support.

For the framebuffer backend, your firmware needs fbtft/ST7789 support, the Luckfox
configfs overlay interface, and the GPIO1 phandle expected by the included DTS. With
`dtc` installed on the board, compile and load the overlay before starting the service.
`S99overlay` refuses to load when `/dev/fb0` already exists, so that another display is
not mistaken for the panel:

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
`/etc/pcmon/listen-ip` before starting the service. A manual start can also pass
`pcmon -a <board-ip>`.

On the board:

```sh
/etc/init.d/S99pcmon {start|stop|restart|status}     # pcmon with a supervisor loop
/etc/init.d/S99overlay {start|stop|status}           # load or unload the fbtft overlay
cat /var/log/pcmon/pcmon.log                        # supervisor and per-minute statistics
cat /var/log/pcmon/overlay.log                      # overlay load and unload

pcmon -b fb -p 9000 -t 3       # run by hand: backend, port, disconnect timeout in seconds
pcmon -b spi -s 10000000       # SPI backend only: bus speed in Hz
pcmon -b fb -B 100             # benchmark: draw 100 frames of fake data, print timings, exit
```

The supervisor restarts pcmon after 2 seconds if it exits, and `stop` ends the process
recorded in `/var/run/pcmon.pid` instead of killing every process of that name. Logs go
to `/var/log/pcmon` (mode 700, root only).

### Network

The board listens on TCP port 9000 with no authentication: anything that can reach that
address can draw on the screen. Use it only over the isolated point-to-point USB RNDIS
link between the PC and the board, and do not expose it on a shared network.

`172.32.0.93` is the stock RNDIS address of the Luckfox Pico firmware. It is not an
RFC 1918 private address, so routers and proxies do not treat it as one: configure it
only on the RNDIS adapter, never as a general route. If you set a static IPv4 address on
the PC's RNDIS adapter, `172.32.0.100` with mask `255.255.255.0` is an example; use an
unused address in the board's subnet.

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
| `--enable-http` | `PCMON_ENABLE_HTTP` | off | Turn the local HTTP push endpoint on |
| `--api-port` | | `9001` | Local HTTP port; only used when the endpoint is on, `0` keeps it off |
| `--api-token` | `PCMON_API_TOKEN` | empty | Token required by the local HTTP endpoint |
| `--log` | | console | Log file path |
| `-v` | | off | Log every frame |

By default the sender only samples and sends: it opens no local HTTP port at all.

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

This endpoint is **off by default**. Start the sender with `--enable-http` (or
`PCMON_ENABLE_HTTP=1`) to turn it on. When it is on it listens on `127.0.0.1:9001` only,
so nothing outside the machine can reach it. If the sender runs from the scheduled task
created by `install_autostart.ps1`, set the user environment variable
`PCMON_ENABLE_HTTP=1` or add `--enable-http` to the task's arguments.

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

- Nothing listens until you pass `--enable-http` / `PCMON_ENABLE_HTTP=1`.
- The socket is bound to `127.0.0.1`, so other machines on the LAN cannot connect.
- With `--api-token` / `PCMON_API_TOKEN` set, every request must carry `X-API-Token: <token>`
  or `Authorization: Bearer <token>`; anything else gets 401. Tokens are compared in
  constant time.
- Without a token, any program on the machine can push images.
- A `Content-Length` over 2 MB gets a 413 and the connection is closed; the body is never
  read into memory.
- Every connection has a 5 second socket timeout, so a client that opens a connection and
  sends nothing cannot pin a request thread.
- A non-integer `Content-Length`, `hold` or `mode` gets a 400 and never reaches the send queue.

The push queue holds 4 items and drops the oldest when full, so the display always ends up
showing the newest frame. A push wakes the send loop immediately instead of waiting for the
next 1 second sample tick.

## Platform notes

`sender.py` is the same on every platform; what differs is which sensors it can read.

Windows:

- CPU, memory and network come from psutil
- GPU usage, temperature, VRAM, power, clock and fan come from NVML (`nvidia-ml-py`), which
  needs an NVIDIA GPU and driver
- CPU temperature, power and clock come from MSI Afterburner's shared memory
  (`afterburner.py`). Reading CPU temperature on Windows otherwise needs a kernel driver.
  If Afterburner is not running, these three values are sent as "no data" and the screen
  shows `--`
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
License 1.1. The Windows PC archive includes `THIRD_PARTY_NOTICES.md` with the copyright
and license text. [Third-party notices](https://github.com/Selenyc/luckfox-pcmon/blob/main/THIRD_PARTY_NOTICES.md)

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
                                   # (off by default, 2 MB body limit, 5 s socket timeout)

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

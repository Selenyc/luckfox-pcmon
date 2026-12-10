# Changelog

## v1.0.1

- Releases no longer ship a prebuilt board binary. The ARM executable is statically
  linked against Ubuntu's glibc, and redistributing it would mean shipping the complete
  corresponding LGPL 2.1 source material for glibc. Build it yourself with
  `make -C board` (see README); the source archives GitHub attaches to every release
  cover everything else. A release now contains only the Windows PC archive and
  `SHA256SUMS.txt`.
- The board init scripts log to `/var/log/pcmon` (mode 700) instead of a fixed `/tmp`
  path, and `S99pcmon stop` stops the process recorded in `/var/run/pcmon.pid` instead of
  calling `killall`.
- `S99overlay` refuses to load when `/dev/fb0` already exists, so another display is not
  mistaken for the ST7789 panel, and it tries to rebind the text console on `stop`.
- `make deploy` compiles first, backs up the old binary and restores it if the service
  fails to start.
- The local HTTP push endpoint on the PC is off by default; start it with `--enable-http`
  or `PCMON_ENABLE_HTTP=1`. When it is on, request bodies over 2 MB are rejected and every
  connection has a 5 second socket timeout.
- Docs: platform requirements now state the MSI Afterburner and NVML dependencies up
  front, `DISCONNECTED` is described as a telemetry timeout, the wiring table lists
  VCC/GND, and the unauthenticated board port is documented as USB RNDIS link only.
- The v1.0.0 draft release was deleted before it was ever published.

Verified environment: PC unit tests on Python 3.11 (Windows) and the board host unit
tests with ASan and UBSan on gcc 13 (Ubuntu 24.04 under WSL2); the ARM cross-compile and
the `dtc` overlay build run in CI. The init script, overlay and `make deploy` changes in
this release were not run on a physical Luckfox Pico Mini B.

## v1.0.0

- First public release for Luckfox Pico Mini B and Windows: the board displays PC
  telemetry and supports local full-screen image pushes from the PC.
- The board listens on its USB RNDIS IPv4 address by default. The wire protocol stays
  at version 1.
- Board deployment stops on overlay failure, and an overlay that fails to produce
  `/dev/fb0` is unloaded again so SPI can be used. The unload is attempted: if the
  configfs directory cannot be removed, the script says so and leaves the overlay loaded.
- Windows autostart can be uninstalled even after the Python virtual environment is removed.
- Added release archives, SHA-256 checksums, CI and font attribution.

# Changelog

## v1.0.0

- First stable open-source release for Luckfox Pico Mini B and Windows. The board
  displays PC telemetry and supports local full-screen image pushes from the PC.
- The board listens on its USB RNDIS IPv4 address by default. The wire protocol
  stays at version 1.
- Board deployment stops on overlay failure. An overlay that fails to produce
  `/dev/fb0` is rolled back so SPI can be used again.
- Windows autostart can be uninstalled even after the Python virtual environment is removed.
- Added board and Windows release archives, SHA-256 checksums, CI and font attribution.

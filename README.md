# DriveStarOS

ESP32-S3 automotive telemetry project using **ESP-IDF** and **FreeRTOS**. The planned device reads OBD-II through an ELM327 BLE adapter and GPS, records telemetry on SD, and controls a two-digit segment display, addressable RGB strip, 20×4 I²C LCD, ambient-light sensor, two direct buttons, and a local settings page.

**Start here for future work:** [architecture and decisions](docs/ARCHITECTURE.md) and [provisional GPIO plan](docs/PINOUT.md). [AGENTS.md](AGENTS.md) summarizes the rules for future coding work.

## Current state

The firmware is in early development. `main/hello_world_main.c` still prints the ESP-IDF chip diagnostic. Startup creates an `app_core` supervisor, a `telemetry_model` aggregator, a local Wi-Fi access point and a page with OBD address settings, live OBD readings, and system metrics. The `obd_ble` component scans for an ELM327 BLE adapter, discovers its GATT service, initializes ELM, probes supported PIDs, and publishes RPM, OBD speed, coolant temperature, and ambient temperature. GPS, SD recording, other outputs, and the rest of the settings page are pending. The development setup uses ESP-IDF v6.1.1 with target `esp32s3`.

The [previous Arduino project](https://github.com/Guilherme077/OBDII_Esp32) is a behavioral reference for the existing BLE adapter and interfaces, not the architecture for this repository.

## OBD adapter setup

Build with `idf.py build`, then flash and monitor with `idf.py -p COM4 flash monitor` (replace the port if needed). Connect to the local access point and open `http://192.168.4.1/`. Enter the adapter's BLE MAC address in the form and save. The value is stored in NVS and triggers a reconnect without reflashing. Leave it empty to scan for advertised names containing `OBD` or `ELM`. The page source is `components/web_config/index.html`, embedded into the firmware at build time; `web_config.c` fills the `{{OBD_MAC}}` placeholder from NVS. Set the ELM protocol number in `idf.py menuconfig` under **DriveStarOS OBD BLE** if the vehicle does not use the earlier project's `ATSP6` protocol. The user has reported successful OBD readings with the current adapter and vehicle.

Technical artifacts are in English. User-facing UI text is in Brazilian Portuguese (`pt-BR`); default measurements use `km/h`, `km/L`, `°C`, and related metric units.

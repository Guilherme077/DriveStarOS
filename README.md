# DriveStarOS

ESP32-S3 automotive telemetry project using **ESP-IDF** and **FreeRTOS**. The planned device reads OBD-II through an ELM327 BLE adapter and GPS, records telemetry on SD, and controls a two-digit segment display, addressable RGB strip, 20×4 I²C LCD, ambient-light sensor, two direct buttons, and a local settings page.

**Start here for future work:** [architecture and decisions](docs/ARCHITECTURE.md) and [provisional GPIO plan](docs/PINOUT.md). [AGENTS.md](AGENTS.md) summarizes the rules for future coding work.

## Current state

The product firmware has **not** been implemented. `main/hello_world_main.c` and `main/CMakeLists.txt` are still the ESP-IDF hello-world example; it prints chip information and restarts after ten seconds. The root CMake project is already named `DriveStarOS`. Local VS Code settings select ESP-IDF v6.1.1 and the ESP32-S3 target, subject to verification on the development machine.

The [previous Arduino project](https://github.com/Guilherme077/OBDII_Esp32) is a behavioral reference for the existing BLE adapter and interfaces, not the architecture for this repository.

Technical artifacts are in English. User-facing UI text is in Brazilian Portuguese (`pt-BR`); default measurements use `km/h`, `km/L`, `°C`, and related metric units.

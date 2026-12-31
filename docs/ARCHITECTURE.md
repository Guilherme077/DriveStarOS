# DriveStarOS architecture plan

This is the canonical handoff document for future work. It records user decisions, the proposed ESP-IDF structure, and open hardware questions. **The firmware foundation is being implemented; the full product is not complete.** Update this document whenever a decision changes. The provisional GPIO assignment is in [PINOUT.md](PINOUT.md).

## Repository and platform

- Target: **ESP32-S3**, **ESP-IDF**, and **FreeRTOS**. Use `app_main()` to initialize components and start tasks. Keep application modules under `components/`, registered with `idf_component_register()`. Do not convert the product to an Arduino sketch.
- `main/hello_world_main.c` retains the ESP-IDF chip diagnostic and starts `app_core`. The core supervisor, telemetry aggregation, Wi-Fi AP, initial BLE/OBD producer, and a page with OBD MAC settings, live OBD readings, and system metrics are implemented. GPS, SD recording, outputs, and other page settings remain pending.
- Local VS Code settings select `C:\esp\v6.1.1\esp-idf`, target `esp32s3`, and built-in USB JTAG. Treat this as the current development setup; verify the installed tools and module variant before implementation.
- The [previous Arduino project](https://github.com/Guilherme077/OBDII_Esp32), is a functional reference for the ELM327 BLE adapter. It uses GATT service `FFF0`, notifications on `FFF1`, writes on `FFF2`, and `ATSP6` for its vehicle. Verify these with the actual device. Its blocking reconnect and single-`NO DATA` reset behavior are not used.

## Language, units, and dates

- **All code-related artifacts are in English:** source and file names, components, symbols, API names, configuration keys, serialized field names, comments, diagnostic logs, tests, and technical documentation.
- **Only text shown to the end user is in Brazilian Portuguese (`pt-BR`):** LCD, web page, display legends, errors, and operating instructions. Keep UI strings separate from internal status identifiers.
- Internal and default presented measurements use Brazilian metric conventions: `km/h`, `km/L`, `km`, `L`, `°C`, and RPM. No implicit mph, mpg, or °F. Preserve explicit unit metadata in exports; any optional conversion must be labeled.
- Store a locale-independent UTC instant for telemetry synchronization (for example, Unix milliseconds plus GPS time-valid status). When a **formatted date** is needed in a file/API, use the requested US order `MM/DD/YYYY`; render dates to users as `DD/MM/YYYY`. Use 24-hour time in the Brazilian UI. Do not use a formatted date as the sole ordering key.

## Confirmed product behavior

| Subsystem | Behavior |
| --- | --- |
| OBD-II | Connect to the existing ELM327 over BLE. Poll configured standard PIDs. Connection and data failures must never stop unrelated functions. |
| GPS | Provide UTC, position, speed, and fix validity/quality. |
| SD | Hold readable configuration and versioned telemetry sessions for a later graph/map viewer. |
| Two-digit display | **Two CD4511B decoders**, one per digit, with four shared ESP BCD outputs and separate latch-enable outputs. Their fourteen segment outputs drive the existing transistor control paths, subject to electrical validation. |
| LED strip | Independently powered, addressable RGB, with one data pin. Its effect/mode changes only through the local web page. |
| 20×4 LCD | Planned I²C status display. The configured backpack type/address/pin mapping must match a driver implemented in firmware. |
| Ambient light | Two-terminal LDR in a resistor divider, read by an ESP ADC input. Independently adjust strip brightness in its LED data and numeric-display brightness by shared PWM on both CD4511B blanking inputs. |
| Buttons | Two physical buttons connect directly to ESP GPIOs, with no I²C expander. Button 1 toggles the strip without changing its selected effect; button 2 starts/stops recording. Numeric-display mode is selected on the local page. |
| Power | ESP and SD run from a separate battery. Ignition-off is sensed; the firmware closes the session and then enters deep sleep or releases a hardware power latch, as the final circuit permits. Display and strip have independent supplies. |

Recording is **off at boot** and starts manually with the telemetry button or a command on the local page. The normal stop is manual through the same controls. Ignition-off is a safety stop if recording is still active. The LCD should distinguish `idle`, `recording`, `finalizing`, and `SD error`; show user-facing equivalents in pt-BR. Do not report `idle` before the storage task acknowledges successful sync and close. If the exact board lacks pins, omit the telemetry button first and retain page control; if another pin is still needed, omit the LED button and retain page control for the strip.

Numeric-display modes can include GPS/OBD speed, coolant temperature, and ambient temperature. A configuration option chooses whether values above 99 clamp to `99` or show the last two decimal digits (`123` → `23`). Representation of negative and unavailable values remains open. The LCD can show complete values.

## Component boundaries

Keep `main/` small. Proposed ESP-IDF components:

| Component | Responsibility |
| --- | --- |
| `app_core` | Startup, system states, commands, supervision, and ordered shutdown. |
| `telemetry_model` | Observation types, time validity, freshness, aggregation, and immutable snapshots. No peripheral access. |
| `obd_ble` | BLE GATT, ELM AT protocol, PID discovery/scheduling, response parsing, and recovery. |
| `gps` | GPS UART and parser; publish position, speed, UTC, and fix status. |
| `storage` | Sole SD/filesystem owner: configuration, sessions, sync, close, and recovery. |
| `display7` | Mode selection, decimal formatting, four shared BCD outputs, two latch-enable outputs, and one shared blanking PWM output for the two decoders. |
| `led_strip` | Effects, enable override, freshness fallback, and automatic brightness. |
| `lcd_status` | I²C backpack driver and status screens. |
| `inputs` | Debounce two direct button GPIOs and sample/filter the LDR. |
| `web_config` | Wi-Fi AP and local settings page; validate commands, never write SD from an HTTP handler. |
| `power` | Ignition input, battery/power-hold interface, shutdown request, and wake strategy. |

A component does not necessarily require a dedicated task. Avoid circular dependencies: producers publish observations to `telemetry_model`; UI/storage consume snapshots; `app_core` coordinates lifecycle and commands.

## FreeRTOS tasks and resource ownership

| Logical task | Owned resource and work |
| --- | --- |
| Supervisor | System state, input/power events, errors, start/stop and shutdown ordering. |
| OBD | One ELM session and one outstanding OBD command at a time; publish observations/status. BLE stack may create its own internal tasks. |
| GPS | UART input and parser; publish GPS observations/status. |
| Aggregator | Sole writer of current measurements; publish coherent immutable snapshots. |
| Recorder | Sole owner of SD mount, configuration files, and session files; serialize all file requests. |
| Numeric display | Sequentially latch each digit's BCD value from the most recent snapshot/mode and control shared LEDC blanking PWM. |
| LED strip | Refresh strip from snapshot/mode/enable/brightness. |
| LCD | Refresh status/data at a modest rate; a failed LCD must not stop other tasks. |
| Input/power | Sample buttons, LDR, ignition, and optional battery monitor; publish debounced events. |
| Web | Serve the page and pass validated configuration requests to the supervisor/storage queue. |

Simple input/LCD work may later share a task while retaining component boundaries. Set core affinity, priorities, stack sizes, and queue depths after measuring the integrated system. Tasks block on queues, notifications, or timers instead of busy waiting. BLE callbacks copy bytes/events to a bounded queue and return promptly; they do not wait for ELM, write SD, or update displays.

## Data synchronization contract

1. Timestamp each observation at acquisition with a monotonic clock. Add GPS-derived UTC only when valid; never fabricate a UTC date before a fix. Keep the mapping between monotonic and UTC time explicit.
2. Each signal has a stable ID, canonical-unit value, source, acquisition time, and status (`valid`, `missing`, `invalid`, `stale`, `unsupported`). A failed OBD query never becomes numeric zero or a sentinel interpreted as data.
3. The aggregator is the sole writer of the live model. It publishes complete, versioned snapshots. Consumers never read a partially updated state. Reject observations with a negative monotonic acquisition time or a time older than the stored observation for the same signal; equal times are accepted. Prefer queues or a buffer swap; hold any mutex briefly and never across BLE, UART, HTTP, or SD I/O.
4. Define a freshness limit per signal. Stale RPM/speed must not leave a frozen reactive LED bar or a plausible-looking display value. Connection state and sample freshness are separate. The initial provisional limits are 3 seconds for RPM and GPS/OBD speed, and 15 seconds for ambient/coolant temperature. The aggregator checks every 250 ms even when no observations arrive, marks expired valid values `stale`, and publishes a new complete snapshot when an observation is accepted or a status changes. Tune these limits after measuring actual producer intervals.
5. All queues are bounded. Presentation may replace old frames; producers must not wait forever; the recorder reports dropped samples. Record queue depth, drop counts, last-valid time, and connection reasons for diagnosis.
6. A CSV row is a snapshot, not a claim that every PID was measured simultaneously. Record status and age/timestamp of values. Also record transition events such as BLE loss, GPS fix loss, SD error, and session start/stop.

## OBD configuration and failure recovery

Follow standard service `01` and the [referenced PID table](https://www.csselectronics.com/pages/obd2-pid-table-on-board-diagnostics-j1979). Initial candidates are `0105` (coolant temperature), `010C` (RPM), `010D` (vehicle speed), and `0146` (ambient temperature), subject to vehicle support. Store speed in `km/h`; any mph view is an explicitly labeled optional conversion, not the default.

The SD configuration maps stable function names (`rpm`, `obd_speed`, `coolant_temperature`, etc.) to `enabled`, availability policy (`auto`, `force`, `disabled`), and query interval/priority. Probe support bitmaps `0100`, `0120`, `0140`, and later blocks as needed. The web page shows **reported support** separately from **user selection**. `force` permits a trial query but does not mean the PID is verified. Standard decoders are implemented in firmware; do not execute arbitrary formulas from the config file.

The OBD scheduler prioritizes RPM/speed over temperatures and sends only one ELM request at a time. Every stage has a deadline and can receive a shutdown command. Proposed states: `disconnected → scanning_ble → connecting_ble → initializing_elm → probing_obd → operational`, with `degraded` and `reconnect_wait` on failure. Differentiate BLE absence/disconnect, missing GATT service, ELM timeout/error, vehicle bus failure, unsupported PID, and isolated invalid/`NO DATA` responses.

The initial `obd_ble` implementation runs as a dedicated FreeRTOS task with bounded NimBLE callback events. It scans by user-saved BLE MAC or advertised `OBD`/`ELM` name, discovers `FFF0`/`FFF1`/`FFF2`, subscribes to notifications, sends one CR-terminated ELM command at a time, and waits for the `>` prompt. It uses the earlier project's `ATSP6` by default, configurable at build time. It probes `0100`, `0120`, and `0140` where supported, then polls RPM and speed more often than temperatures. MAC is a runtime setting stored in NVS through the local page. Three consecutive PID failures cause ELM reinitialization; further failure rebuilds BLE after bounded backoff. Physical adapter, vehicle protocol, polling rate, and Wi-Fi/BLE coexistence need on-device validation.

A single bad sample is discarded and counted. Retry later. Consecutive failures trigger **layered recovery**: retry a PID, reinitialize the vehicle/ELM layer when warranted, and rebuild GATT/BLE only if necessary. Use bounded exponential backoff with jitter and no unbounded loop or long blocking delay. If ELM is absent at boot, GPS, SD, buttons, LCD, and web remain usable while BLE retries in the background. On reconnect, reinitialize and republish support/status. The previous project's full reset after isolated `NO DATA` must not be copied.

## Files, configuration, and power-loss handling

Select SDMMC or SDSPI after the actual card module and pin budget are known. Proposed export: versioned CSV per session plus metadata for schema, units, signal columns, and session ID. Freeze columns for each session; configuration changes apply to the next one. Each row includes sequence, monotonic time, valid UTC instant if available, GPS/OBD data, and status/age. Missing values are empty with explicit status, never fabricated zero. Formatted date fields, if exported, use `MM/DD/YYYY`; UI uses `DD/MM/YYYY`.

Keep human-readable settings on SD with a schema version and range/type validation. Separate board-fixed pin configuration from user settings. Preserve a previously valid settings copy; a partial web update must not erase the only good config. Only the recorder/storage owner performs filesystem operations. Starting a session checks card mount, free space, and successful file creation before UI confirmation. Stopping rejects new session samples, drains within a bounded time, syncs, closes, and then acknowledges. A card error is visible while live telemetry continues.

Sync periodically during recording so an unexpected loss has bounded exposure. Determine sync period by measured SD latency and acceptable loss. Recover/flag an unclosed session and trailing incomplete record on next boot. FAT is weak under sudden power loss; the battery, orderly stop, and recovery tests are all needed.

Ignition-off requests stop even if the user forgot. Battery must keep ESP and SD powered through worst-case measured sync/close time. Monitor voltage if the circuit supports it. To **physically cut power**, provide a hardware latch/load switch the ESP can release after confirmation, with an ignition wake path. If the battery remains connected, use deep sleep with ignition wake; deep sleep reduces consumption but is not physical power-off. Isolate independently powered display/strip signals to avoid backfeeding when their supplies fall.

## Outputs and UI

The selected numeric-display interface uses two CD4511B devices, one for each digit, with **four shared ESP BCD GPIOs**, **two independent latch-enable GPIOs**, and **one shared LEDC blanking PWM GPIO**: seven display GPIOs total. The display task formats the latest immutable snapshot into two decimal digits. It holds both LE inputs high, places one digit on the BCD bus, pulses only that digit's LE low then high, and repeats for the other digit; the unselected chip retains its previous value. The task owns all BCD, LE, and BL updates. Keep BL low at boot, default both LE inputs high, load initial values before enabling BL, and observe decoder timing requirements. LT stays inactive. Define a blank/fallback state for stale, missing, or negative values. The existing transistors remain between the decoder outputs and the independently powered 12 V segment circuits; verify logic polarity, drive and resistor/segment current before wiring. The CD4511B provides digits 0–9, not arbitrary symbols.

The strip receives brightness in code from a filtered LDR reading. A stale reactive OBD input triggers a defined fallback rather than freezing a bar. The 20×4 LCD backlight is **outside this PWM change**; the LCD prioritizes recording/SD/GPS/OBD status, and its backpack address/type is configurable only among supported drivers. Two physical buttons enter directly through ESP GPIOs; button events need debounce and visible confirmation. The local page selects numeric-display modes and can start/stop recording or toggle the strip. Decide whether stop-recording requires a long press. Keep all user-facing strings in pt-BR. See the [pinout and electrical validation list](PINOUT.md).

The `web_config` component starts a WPA2-PSK local AP with build-time SSID and password set through Kconfig and an HTTP page at `http://192.168.4.1/` for the ELM adapter's BLE MAC, live OBD readings, and system metrics. Its HTML lives in `components/web_config/index.html` and is embedded into the firmware with `EMBED_TXTFILES`; the handler substitutes the `{{OBD_MAC}}` placeholder with the NVS value when serving the page. The page requests `/api/telemetry` repeatedly without reloading the MAC form and renders a value only for a valid observation. It requests `/api/system` every five seconds for internal heap capacity/free space, PSRAM heap (zero when disabled), main flash capacity, running app image/partition sizes, configured CPU frequency, uptime, and approximate per-core CPU busy time derived from FreeRTOS idle counters. CPU run-time stats use the ESP timer and 64-bit counters; the first CPU sample has no percentage. Internal heap is dynamic allocatable memory, not the chip's total physical RAM. App-partition free space is not general file storage. The page does not depend on SD availability. Change the development password before regular use. Wi-Fi configuration is kept in RAM; the OBD MAC is saved in NVS. NVS initialization errors are reported without erasing NVS. An AP startup failure is reported to `app_core` and does not stop existing tasks. Other page controls and SD-backed user settings remain pending.


## Delivery sequence and acceptance

1. Confirm board/module and electrical schematic; finalize [PINOUT.md](PINOUT.md), including CD4511B-to-transistor drive, blanking PWM, power latch, wake, and level translation.
2. Replace the restarting hello-world behavior with nonblocking ESP-IDF startup, components, event contracts, queues, and supervisor.
3. Add controls, outputs, web settings, and configuration validation.
4. Add GPS and BLE/OBD with fault injection: adapter absent at boot, transient bad response, sustained bus error, link loss/recovery during a drive.
5. Add SD sessions, manual start/stop, ignition safety stop, battery-backed close, and recovery.
6. Test Wi-Fi + BLE coexistence, queue saturation, stale data, stack/CPU use, SD removal, abrupt resets, flush timing, and import by the future viewer.

**Required outcome:** Without ELM at boot, the device still operates its buttons, GPS, LCD, SD, and page. It reconnects when ELM becomes available without reboot. One invalid response does not become a false measurement or cause a long reset. Ignition-off finishes an active session and reports whether close succeeded.

## Open decisions

- Exact ESP32-S3 board/module and exposed GPIOs; GPS/SD/LCD/LED models; electrical schematic of the fourteen transistor outputs.
- Electrical compatibility of CD4511B outputs and blanking PWM with the existing transistor/resistor/12 V segment stage, and negative/missing-value display patterns.
- Battery chemistry/charging, ignition sense, power hold/cut and ignition wake circuitry.
- Actual supported vehicle PIDs/protocol and achievable poll rates.
- Sample and sync cadence, allowed data-loss interval, and record-button press behavior.

## Technical references

- [ESP-IDF components and CMake](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-guides/build-system.html)
- [ESP-IDF FreeRTOS](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/system/freertos.html)
- [ESP32-S3 BLE](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-guides/ble/overview.html)
- [ESP-IDF filesystem considerations](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-guides/file-system-considerations.html)
- [ESP-IDF FatFS synchronization](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/storage/fatfs.html)
- [ESP32-S3 sleep and wake](https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/api-reference/system/sleep_modes.html)
- [TI CD4511B datasheet](https://www.ti.com/lit/ds/symlink/cd4511b.pdf)
- [ESP32-S3 GPIO control](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/peripherals/gpio.html)
- [ESP32-S3 LEDC channel count](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/peripherals/ledc.html)

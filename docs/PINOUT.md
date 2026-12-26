# ESP32-S3 GPIO planning

**Status: selected architecture, provisional GPIO assignment.** The exact board/module marking and peripheral modules are not yet known. This assignment assumes an **ESP32-S3-DevKitC-1 v1.1 style header with Octal PSRAM**, retains native USB on GPIO19/20, and uses **two CD4511B decoders with four shared BCD lines and separate latches**. Verify the actual schematic and module variant before building or setting `gpio_num_t` constants. Board pin labels must be checked against **GPIO numbers**, not physical header position.

## Constraints that drive the plan

- The S3 exposes GPIO0–21 and GPIO26–48, with a GPIO matrix for many digital peripheral signals. GPIO22–25 do not exist. GPIO26–32 are normally occupied by flash/PSRAM. Octal flash/PSRAM can also occupy GPIO33–37; on DevKitC-1 headers, GPIO33/34 are not broken out and GPIO35–37 can be unavailable on Octal variants. Do not allocate them without checking the exact module.
- Avoid strapping GPIO0, GPIO3, GPIO45 and GPIO46 in the first design; external circuits on these can alter boot behavior.
- Keep GPIO19/20 for native USB Serial/JTAG, as selected in the current VS Code debug configuration. Keep GPIO43/44 for the board's default UART0 TX/RX; this assignment does not use them for accessories.
- GPIO39–42 are also external JTAG signals. Using them for two button inputs, blanking PWM, and power hold precludes that external JTAG wiring, while native USB JTAG remains on GPIO19/20.
- On DevKitC-1 **v1.1**, GPIO38 drives the onboard addressable RGB LED; on some **v1.0** boards the onboard LED uses GPIO48. This assignment leaves both unassigned. Revise the map for a different board revision.
- The module variant also sets GPIO voltage. On modules built with the **ESP32-S3R16V**, GPIO47/48 operate in a **1.8 V domain**; this assignment avoids both. Confirm the exact module marking before allocating any spare pins.
- Use **ADC1** for analog signals where possible. This map uses GPIO1 for the LDR and GPIO2 for battery measurement; other ADC1-capable pins serve digital functions. ADC2 has interaction with Wi-Fi; the local AP makes ADC1 the simpler choice. GPIO4 is an RTC-capable input appropriate to investigate for ignition wake from deep sleep after conditioning to 3.3 V.
- The two CD4511B devices share **four BCD lines**. Each has its own ESP-controlled latch-enable input so the two digits retain different values. Both active-low blanking inputs share one ESP LEDC PWM output for numeric-display brightness. The 20×4 LCD backlight is outside this brightness plan.

Sources: [ESP32-S3 GPIO reference](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/peripherals/gpio.html), [Espressif hardware schematic checklist](https://docs.espressif.com/projects/esp-hardware-design-guidelines/en/latest/esp32s3/schematic-checklist.html), [DevKitC-1 v1.1 pinout](https://docs.espressif.com/projects/esp-dev-kits/en/latest/esp32s3/esp32-s3-devkitc-1/user_guide_v1.1.html), [WROOM-1 module pin voltages](https://documentation.espressif.com/esp32-s3-wroom-1_wroom-1u_datasheet_en.pdf), [LEDC capabilities](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/peripherals/ledc.html), [ADC oneshot limitations](https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/api-reference/peripherals/adc/adc_oneshot.html), [TI CD4511B datasheet](https://www.ti.com/lit/ds/symlink/cd4511b.pdf).

## Provisional full assignment for the reference board

| Function | GPIO | Peripheral/circuit note |
| --- | --- | --- |
| LDR divider | 1 | ADC1; divider voltage must stay in the ADC input range. |
| Battery measurement | 2 | ADC1; conditioned battery voltage, never direct vehicle/battery voltage. |
| Ignition sense/wake | 4 | RTC-capable input; condition and isolate vehicle voltage. |
| Shared BCD A, B, C, D | 5, 6, 7, 14 | The same four ESP outputs connect to the BCD inputs of both CD4511B devices. |
| I²C SDA, SCL | 8, 9 | 20×4 LCD; safe logic-level pull-ups. No button expander. |
| SD SPI CS, MOSI, SCLK, MISO | 10, 11, 12, 13 | SDSPI; CS pulled inactive through reset and boot. |
| Digit 1 LE; digit 2 LE | 15, 16 | Separate latch-enable outputs; each digit retains its own BCD value. |
| GPS TX → ESP RX; ESP TX → GPS RX | 17, 18 | Full UART, subject to the GPS module's voltage levels. |
| Addressable strip data | 21 | RMT-capable digital output; strip has its own supply. |
| LED strip toggle button | 39 | Direct digital input, active low with suitable pull-up and debounce. |
| Telemetry start/stop button | 40 | Direct digital input, active low with suitable pull-up and debounce. |
| Both decoders' BL (blanking/PWM) | 41 | One LEDC output shared only for brightness; hold blanked at startup. |
| Power hold/release | 42 | Output to external latch/load-switch; safe default before firmware starts. |

This assignment uses **22 ESP GPIOs**: 4 shared BCD + 2 latch enables + 1 display PWM + 4 SD SPI + 2 GPS UART + 2 I²C + 1 strip + 2 direct buttons + 1 LDR ADC + 1 battery ADC + 1 ignition input + 1 power-hold output. GPIO38, GPIO43/44 and GPIO47/48 remain unallocated by this plan; availability of any of them depends on the actual board/module. Neither default UART0 nor native USB is sacrificed. There is no I²C GPIO expander.

## CD4511B wiring and behavior

Each digit has its **own** CD4511B. Connect the same four ESP BCD lines to both chips, but connect each LE to a **separate ESP GPIO**. Hold both LE inputs high to retain their last values. To update one digit, set the shared BCD lines to its value, pulse only that chip's LE low and back high, then repeat for the other digit. The other chip stays latched while the shared BCD lines change. Tie LT high for inactive lamp test and connect both active-low BL inputs to the shared PWM signal. Provide default-high bias for both LE inputs and default-low bias for BL so the digits stay dark during reset and boot until both values are initialized. Observe the datasheet's setup/hold and pulse-width timing. The fourteen segment outputs from the two decoders feed the existing transistor control paths; neither CD4511B carries the display's 12 V segment supply.

Keep the unselected LE high while changing the BCD bus; pulse the selected LE only after all four BCD bits are stable. This avoids showing intermediate codes and uses **seven ESP GPIOs** for the numeric display. **BL low blanks and BL high enables the segment outputs**; an LEDC high-time duty between 0% and 100% therefore controls average brightness of **both digits together**. The LDR sets that duty through a configurable brightness curve, while 100% means the maximum available from the decoder/transistor stage, subject to electrical validation. The fourteen segment-control lines are now outputs of the decoders rather than ESP GPIOs. The display task alone owns BCD, LE, and BL commands; no other task may write those pins directly.

The CD4511B's standard outputs are active high and encode decimal digits 0–9. Firmware still implements clamp-to-99 or last-two-digits behavior. Negative, unavailable, and custom glyphs require a defined blank/fallback display policy; full text belongs on the LCD. [TI CD4511B datasheet](https://www.ti.com/lit/ds/symlink/cd4511b.pdf)

## Electrical interface to the existing 12 V transistor stage

The user reports one transistor per segment, with the segment supply taken from the car's 12 V line and the transistor activated by a resistor-conditioned Arduino/ESP control signal. Keep that stage conceptually: each CD4511B segment output replaces one microcontroller control output, **not** the transistor or the 12 V power path. The verbal description does not yet establish transistor type, high-/low-side topology, active polarity, resistor placement/value, common-anode/cathode wiring, or current limiting of the illuminated segments. Record these from the actual schematic before approving connections.

Power both decoders from a regulated logic supply compatible with the ESP, provisionally 3.3 V, with a common signal reference and local decoupling. A decoder powered at 5 V may require input level translation because the datasheet's guaranteed input-high threshold at 5 V exceeds an ESP 3.3 V high. A decoder powered at 3.3 V can receive ESP logic directly, but its loaded high-level voltage and output current may differ from the ESP's; the existing calibrated control resistors are **not guaranteed** to preserve brightness. Verify transistor drive/current, segment current limiting, and worst-case behavior with the vehicle supply running above nominal 12 V. Protect the automotive supply from transients and ensure the independently powered display cannot backfeed the decoder or ESP when either side is off.

## Options if the assumptions change

| Condition | Pin-budget response |
| --- | --- |
| Actual board has fewer usable pins than this reference | Remove the telemetry button first and control sessions through the local page. If still required, remove the LED toggle button and control it through the page. Keep ignition sensing, safe shutdown, GPS UART, and display control. |
| SD module supports native 1-bit SDMMC | CLK/CMD/D0 can recover one GPIO versus four-wire SPI; check module wiring and required pull-ups. |
| Latch pulses or BCD bus changes cause visible artifacts | Verify LE polarity and timing, pin default bias, and the update sequence; briefly blank via BL during an update if required. |
| SD card detect or another direct input is required | Recheck the exact board for a free safe pin, or reconsider an expander as a separate hardware decision; keep ignition wake direct. |

## Electrical checks before finalizing

1. Identify the board revision, module marking (flash/PSRAM type), onboard peripherals, USB/UART bridge, and exposed pins.
2. Record the display's actual 12 V wiring, transistor part numbers and topology, resistor placements/values, current per segment and current-limiting elements. Confirm the CD4511B's active-high outputs can reproduce the old ESP control signal at the required drive current and that shared BL PWM produces acceptable brightness. Display supply voltage must not reach either decoder or ESP logic pins.
3. Confirm the SD interface supported by the actual breakout, GPS UART direction/voltage, LCD backpack I²C voltage and pull-ups, and any level shifters. An I²C LCD backpack powered at 5 V must not pull the ESP pins above their allowed voltage.
4. Confirm that ignition and battery/power-hold circuits use safe 3.3 V control levels, can wake/start the board, and cannot backfeed when strip/display supplies are off.
5. Record the final map in this file, then encode it in one board-specific header/Kconfig profile in English. Do not make physical pin numbers a normal user-editable SD setting.

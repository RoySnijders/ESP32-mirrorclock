# Development notes

Last updated: 2026-12-26

This is a short handoff for future development, not a complete chat transcript.
For setup, current firmware behavior, and build commands, see [`README.md`](../README.md).

## Last recorded hardware validation

The latest hardware results recorded in the December 25, 2026 development
session are:

- Wi-Fi connected and SNTP synchronized.
- The mirror BLE connection failed on all three attempts. The clock was not
  updated, and no `mirrorclock/sync` event was sent.
- A later flash/test reported retained telemetry on
  `mirrorclock/wifi_rssi` (-86 dBm) and `mirror/temperature` (53.3 °C,
  approximate ESP32 chip temperature).
- BLE RSSI reporting was implemented but not verified because the mirror did
  not connect during those tests.
- Telemetry topics have since been normalized to `mirrorclock/ble_rssi` and
  `mirrorclock/temperature`; the old topic names may still have retained
  values at the broker.

The firmware now configures the BOOT button on GPIO0 as a deep-sleep wake
source for manual sync; this change has not yet been flashed or verified on
hardware. The red LED is likely the board's power indicator. If it is wired
directly to the supply, firmware cannot turn it off in deep sleep.

These are historical results, not a claim about the device's current state.
The MQTT sync event means the BLE write was acknowledged; independently verify
that the mirror actually displays the new time.

## Next useful hardware check

1. Power the mirror and ensure no phone or other central is connected to it.
2. Put the ESP32 close to the mirror and trigger a sync.
3. Capture the serial log through the BLE connection, GATT write, and sleep.
4. Confirm the displayed clock time, then check MQTT telemetry and the
   `mirrorclock/sync` event separately.
5. Record the date, firmware/build used, result, and any relevant log details
   here. Do not include Wi-Fi credentials or other secrets.

## Build and test history

The December 25 session reported passing host tests and ESP-IDF builds with
versions 5.4.2 and 6.0. Re-run the README's focused host test commands and the
relevant ESP-IDF build when changing code; those historical results do not
validate later changes.

## 2026-12-26 flash result

Built with ESP-IDF 5.4.2 and flashed `/dev/ttyUSB0` at 115200 baud; esptool
verified the image hashes. Boot succeeded. Wi-Fi and SNTP succeeded, and the
broker acknowledged publishes to `mirrorclock/wifi_rssi` and
`mirrorclock/temperature`. BLE still disconnected on all three attempts, so
the mirror was not updated and no clock-sync event was published.

After deep sleep, the UART monitor observed an `ESP_SLEEP_WAKEUP_EXT0` boot
and the firmware logged a manual-sync request. Opening the serial monitor can
toggle the adapter's control lines, so this confirms the GPIO0 wake path but
does not independently verify a physical BOOT-button press. Test that button
after the current wake attempt returns to deep sleep.

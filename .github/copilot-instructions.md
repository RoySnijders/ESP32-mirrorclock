# Workspace guidance

## Project

This ESP-IDF project syncs a YMIOT-BT mirror clock from network time using an
ESP32-WROOM-32, NimBLE, Wi-Fi, and MQTT. The setup, schedule, protocol, build,
and Home Assistant details are documented in [`README.md`](../README.md).

## Development invariants

- Preserve the Amsterdam timezone and DST scheduling behavior described in the
  README. Keep the BLE payload framing, zero-padded fields, and Monday=1 through
  Sunday=7 weekday convention compatible with the working nRF52 client.
- Discover the BLE service and characteristic handles at connection time. Keep
  GATT operations single-flight, bounded by the wake deadline, and preserve the
  documented retry behavior.
- Treat a BLE write acknowledgement as evidence only that the ATT write
  completed; it does not prove the mirror applied or displayed the time.
- Keep Wi-Fi credentials out of source, documentation, logs, and commits. Do
  not edit the managed MQTT component to implement project behavior.
- Preserve host tests and ESP-IDF v5.x/v6.x compatibility. Run the focused
  host tests documented in the README after changes to schedule or MQTT code.
- Update [`docs/development-notes.md`](../docs/development-notes.md) when
  hardware validation changes or a new important limitation is discovered.

## Continuity

The development notes are a dated snapshot, not a substitute for checking the
current source, README, test results, or hardware logs. Refresh the snapshot
when new work changes what is known or verified.

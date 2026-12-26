# ESP32 mirror clock synchronizer

ESP-IDF project for the original ESP32-WROOM-32. It synchronizes the
YMIOT-BT clock at `6E:63:7A:B7:DC:F5` (public address), then deep-sleeps.
The host is a NimBLE central; it discovers the service and handles on every
connection, so changed handles cannot silently redirect a write.

## Configure and build

Use an ESP-IDF v5.x or v6.x environment with the ESP32 target installed
(builds tested with v5.4.2 and v6.0). In the VS Code ESP-IDF extension, select
the ESP-IDF environment, then open its ESP-IDF terminal. From this folder:

```sh
idf.py set-target esp32
idf.py menuconfig
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor
```

Before the first build, edit `sdkconfig.defaults` and fill in your Wi-Fi
credentials:

```text
CONFIG_MIRROR_WIFI_SSID="your-wifi-ssid"
CONFIG_MIRROR_WIFI_PASSWORD="your-wifi-password"
```

You can also set the SSID, password and two NTP servers in **Mirror clock**
using `idf.py menuconfig`. An existing `sdkconfig` takes precedence over
`sdkconfig.defaults`, so use `menuconfig` to update credentials if you have
already configured or built this project. Replace the port with the CP2102's
port and exit the monitor with Ctrl-]. `sdkconfig` and
`sdkconfig.defaults` can contain credentials; protect them and do not commit
or share credential-filled copies. No Wi-Fi credentials are logged.

ESP-IDF creates symlinks in its build directory. If this workspace is on a
filesystem that does not support them, use a local build directory instead,
for example `idf.py -B /tmp/mirrorclock-build build` and use the same `-B`
option when flashing.

## Schedule and behavior

* The timezone is `CET-1CEST,M3.5.0,M10.5.0/3`. On ordinary days the
  scheduled wake is 03:15 local time.
* On the last Sunday of March and October, the wakes are instead 01:45 local
  and the transition instant: 03:00 CEST in spring, 02:00 CET (the **second**
  02:00) in autumn. This aims to update within one minute after the transition.
  The original spring 02:02 is nonexistent, and autumn 03:02 is not at the
  transition. Wi-Fi/SNTP/BLE delays, failures and ESP32 RTC drift mean this
  deadline cannot be guaranteed; an external accurate RTC or earlier wake
  and a maintained connection would be needed for tighter guarantees.
* A cold boot and a button wake also attempt synchronization immediately.
  The ESP32's system clock is retained in deep sleep. If no valid time has
  ever been obtained, the device retries after 15 minutes; otherwise a failed
  wake sleeps until the next scheduled slot. RTC slow memory retains the last
  successful epoch/date and retry counters over deep sleep, not power loss.
* Time and BLE synchronization have a 55-second software budget. Wi-Fi and
  SNTP must succeed before BLE starts, and Wi-Fi is stopped and deinitialized
  first. BLE makes at most
  three connection attempts with backoff; GATT procedures are single-flight.
  ATT error `0x0e` is retried once after 1200 ms per operation. The CCCD is
  written with bytes `01 00` (notifications enabled), read after 120 ms, and
  the time is written 150 ms after the read, matching the nRF52 sequence.
  After a successful write or a BLE connection with an RSSI reading, the
  device reconnects Wi-Fi and has up to 20 additional seconds for MQTT.
* The complete payload is generated at the time of writing, without a NUL
  terminator or trailing comma. Month, day, hour, minute and second have two
  digits; weekdays use Monday=1 through Sunday=7, matching the nRF52 client.
  The client negotiates the ATT MTU and uses a GATT long write if the payload
  does not fit a single write request. If the clock rejects long writes and
  negotiates an insufficient MTU, synchronization fails rather than sending a
  truncated payload. A successful ATT write is not proof that the clock applied
  the value; confirm the peripheral's behavior on hardware.

## MQTT and Home Assistant

After the mirror acknowledges a time write, the ESP32 reconnects Wi-Fi and
publishes to `mirrorclock/sync` on `mqtt://192.168.2.130:1883`. The broker URI
and sync topic are configurable in **Mirror clock**. The broker connection uses
plain TCP without authentication or encryption; protect the local network.

The following fixed topics contain retained QoS 1 numeric values:

| Topic | Value | Update |
| --- | --- | --- |
| `mirrorclock/wifi_rssi` | Wi-Fi RSSI in dBm | Each successful Wi-Fi connection, when available |
| `mirrorclock/ble_rssi` | Mirror BLE RSSI in dBm | Each available reading after connecting to BLE; sent after Wi-Fi reconnects |
| `mirrorclock/temperature` | ESP32 chip temperature in °C, one decimal | Each successful Wi-Fi connection |

The ESP32 temperature reading uses an undocumented, uncalibrated interface.
It is approximate **chip temperature**, not mirror or room temperature, and
is affected by radio activity and self-heating. RSSI and temperature values
remain retained when the device sleeps or cannot reconnect, so they may be
stale. If the mirror connects but the time write fails, the ESP32 still tries
to report the BLE signal readings; it does not send a clock-update event.
Initial telemetry is best effort, with up to four seconds of the wake budget.

The clock-update QoS 1 message is not retained and looks like:

```json
{"status":"write_acknowledged","timestamp":"2026-12-25T12:00:00Z","epoch":1798200000}
```

The timestamp is UTC. The event means the BLE write was acknowledged, not
that the clock independently confirmed the displayed time. No event is sent
when SNTP or BLE fails. MQTT delivery is best effort: broker or Wi-Fi failures
are logged, and missed events are not queued across sleep. QoS 1 can deliver
duplicates; Home Assistant must be connected and subscribed when the event is
published.

To add a Home Assistant logbook entry, configure its MQTT integration and add
this automation:

```yaml
alias: Mirror clock updated
triggers:
  - trigger: mqtt
    topic: mirrorclock/sync
actions:
  - action: logbook.log
    data:
      name: Mirror clock
      message: "Time write acknowledged at {{ trigger.payload_json.timestamp }}"
```

This automation uses the default topic; update it if the MQTT topic is changed.
The single-app partition is enlarged to 1500 KiB for the MQTT-enabled firmware;
the NVS partition keeps its existing offset and size.

## BOOT button and power

On the classic ESP32 target, the firmware enables deep-sleep wake from the
active-low BOOT button on GPIO0. Tap BOOT to wake and start an immediate
synchronization. If the button is held when the ESP32 enters deep sleep, that
wake source is not armed until the next timer wake, avoiding an immediate wake
loop. GPIO0 is also a strapping pin: release BOOT promptly after tapping it;
holding it low while the ESP32 restarts can select the ROM serial download
mode. This wake feature assumes the board's BOOT button is wired from GPIO0 to
GND. It does not queue a synchronization when pressed while the device is
already awake.

The CP2102, AMS1117, power LED and board circuitry can dominate deep-sleep
current even when the ESP32 is asleep. USB power is assumed; this project makes
no battery-runtime claim. On common CP2102/AMS1117 boards, the red power LED is
wired directly to the 3.3 V supply and cannot be switched off by firmware; it
stays lit during deep sleep. A separate GPIO-driven status LED could indicate
when the ESP32 is awake, but its pin and polarity depend on the board. Never
connect GPIO0 to 5 V.

## Host-side checks

```sh
gcc -std=gnu11 -Wall -Wextra -Werror -I main main/schedule.c tests/test_schedule.c -o /tmp/mirror-schedule-test
/tmp/mirror-schedule-test
gcc -std=gnu11 -Wall -Wextra -Werror -I tests/mqtt_stubs -I main main/mqtt_report.c tests/test_mqtt_report.c -o /tmp/mirror-mqtt-test
/tmp/mirror-mqtt-test
```

# ESPHome MIDI BLE (`midi_ble`)

BLE-MIDI 1.0 (MMA M1-2017-11-01) transport component for the [ESPHome MIDI](https://github.com/open-show-rig/esphome-midi)
component suite, supporting both **BLE-MIDI server (peripheral)** and **BLE-MIDI client (central)** roles on ESPHome's
`esp32_ble_server` and `ble_client` stacks with no Arduino dependencies.

This repository also includes a **deprecated** Python-only `ble_midi` compatibility wrapper to ease migrating existing
configurations from ESPHome Core's built-in `ble_midi` component to `midi_ble` (`type: client`). See
[Transitioning from ESPHome Core `ble_midi`](#transitioning-from-esphome-core-ble_midi-deprecated-wrapper).

## Features

- **BLE-MIDI 1.0 peripheral (`type: server`):** Exposes the standard BLE-MIDI GATT service
  (`03B80E5A-EDE8-4B33-A751-6CE34EC4C700`) and MIDI I/O characteristic (`7772E5DB-3868-4112-A1A9-F2669D106BF3`) so
  iPads, iPhones, Macs, Windows, Android, and BLE-MIDI centrals can connect directly to your ESP32.
- **BLE-MIDI 1.0 central (`type: client`):** Connects through ESPHome's `ble_client` to wireless MIDI keyboards,
  controllers, pedals, synthesizers, or other BLE-MIDI peripherals (including multiple simultaneous clients and
  simultaneous server + client hubs).
- **Unified server/client schema:** Accepts an optional `type:` (`server` or `client`, defaulting to `client` when
  `ble_client_id` is set and `server` otherwise) and auto-loads only the BLE backend needed by your config.
- **Full BLE-MIDI 1.0 codec:** Handles multi-message packets, running status (with and without timestamps),
  interleaved real-time bytes, empty SysEx (`F0 F7`), and multi-packet SysEx RX reassembly and TX fragmentation across
  arbitrary negotiated ATT MTUs (from 23 bytes up to 517 bytes).
- **Zero-allocation hot paths & backpressure:** Pre-allocated TX packet ring with automatic short-message coalescing
  within the negotiated ATT MTU, Bluedroid congestion backpressure (`ESP_GATTS_CONGEST_EVT` / `ESP_GATTC_CONGEST_EVT`),
  and automatic Write-Without-Response / Write-With-Response handling on clients; GATT Read on servers always returns an
  empty payload per MMA BLE-MIDI §3.
- **iOS / iPadOS / macOS ready:** Optional GATT encryption (`security: encrypted` / `encrypted_mitm`) on both the MIDI
  characteristic and its CCCD (`0x2902`), primary-packet 128-bit MIDI service UUID advertising (`priority_advertising`),
  client-side pairing initiation (`pair: true`), and low-latency connection interval requests (7.5–15 ms,
  `request_low_latency`).
- **Full `midi` integration:** Inherits every trigger, action, condition (`midi.is_connected`), `direction`,
  `sysex_max_length`, `allow_thru_echo`, and `thru` routing option from `midi` (bridge BLE ↔ DIN UART ↔ USB-MIDI in
  one line of YAML).

## Requirements / Compatibility

- **ESPHome:** Developed and tested against ESPHome 2026.11.0 (and expected to work on newer releases).
  ESPHome 2026.11.0+ is required for `esp32_ble` security options, `esp32_ble_server` pairing support,
  `ble_client` GATT notify registration tracking, and the ESP-IDF 5.5.6 Bluedroid bonded-key retention fix.
- **Hardware-tested:** ESP32-S3 with ESP-IDF — LilyGO T-Embed
- **Compile-tested (no hardware):** ESP32, ESP32-C3, ESP32-C6 and ESP32-H2 with ESP-IDF.
- **Supported chips (v1):** Any ESP32 variant with Bluetooth supported by `esp32_ble` / `esp32_ble_server` /
  `ble_client` (ESP32, ESP32-C2, ESP32-C3, ESP32-C5, ESP32-C6, ESP32-H2, ESP32-S3, and ESP32-P4 with `esp32_hosted`;
  not ESP32-S2). Non-ESP platforms (Zephyr/nRF52, RP2040, LibreTiny) do not yet share a platform-neutral GATT
  abstraction in ESPHome `2026.11.0`; `ble_midi_codec.h/.cpp` is kept framework-free so additional backends can be
  added cleanly later.
- **Home Assistant:** Not required. Works fully standalone or alongside Home Assistant.

## Installation

Include both `esphome-midi` and `esphome-midi-ble` in `external_components`:

```yaml
external_components:
  - source: github://open-show-rig/esphome-midi
    components: [midi]
  - source: github://open-show-rig/esphome-midi-ble
    components: [midi_ble]
```

## Minimal Configurations

### Server — Unencrypted (quick bench / Android / open central)

```yaml
midi_ble:
  - id: ble
    type: server
    on_note_on:
      - logger.log:
          format: "BLE Note On ch=%u note=%u vel=%u"
          args: [channel, note, velocity]
```

### Server — Encrypted + Bonded (recommended for iPad / iPhone / macOS CoreMIDI)

Apple's CoreMIDI BLE-MIDI stack expects encrypted bonding (Just Works LE Secure Connections):

```yaml
esp32_ble:
  name: "ESPHome MIDI"
  auth_req_mode: sc_bond

midi_ble:
  - id: ble
    type: server
    security: encrypted
    on_connect:
      - logger.log: "BLE-MIDI client subscribed"
    on_disconnect:
      - logger.log: "BLE-MIDI client disconnected"
    on_note_on:
      - logger.log:
          format: "BLE Note On ch=%u note=%u vel=%u"
          args: [channel, note, velocity]
```

### Client — Connecting to a BLE-MIDI Keyboard / Controller

```yaml
esp32_ble_tracker:

ble_client:
  - id: keyboard_ble
    mac_address: AA:BB:CC:DD:EE:FF

midi_ble:
  - id: keyboard
    type: client
    ble_client_id: keyboard_ble
    pair: false  # set true if the peripheral requires pairing/encryption on connect
    on_connect:
      - logger.log: "BLE-MIDI keyboard connected"
    on_note_on:
      - logger.log:
          format: "Keyboard Note On ch=%u note=%u vel=%u"
          args: [channel, note, velocity]
```

## Configuration Variables

All common [MIDI port options, triggers, actions, and conditions](https://github.com/open-show-rig/esphome-midi/blob/main/README.md)
are supported (`id`, `direction`, `thru`, `sysex_max_length`, `note_on_velocity_zero_as_note_off`, `allow_thru_echo`,
`on_connect`, `on_disconnect`, `on_message`, `on_note_on`, `on_note_off`, `on_control_change`, `on_program_change`,
`on_pitch_bend`, `on_channel_pressure`, `on_poly_pressure`, `on_sysex`, `on_realtime`).

### Role & Common BLE Options

- **`type`** (*Optional*, enum): `server` or `client`. If omitted, defaults to `client` when `ble_client_id` is set,
  otherwise defaults to `server` (emitting a validation warning unless `ble_server_id` is set, so the role is explicit).
  At most one `type: server` entry is allowed per device; multiple `type: client` entries (each bound to a distinct
  `ble_client_id`) are supported.
- **`tx_buffer_bytes`** (*Optional*, int, `64–8192`): Pre-allocated TX packet queue capacity in bytes. When omitted,
  auto-sized to hold a worst-case `sysex_max_length` message at minimum MTU plus headroom (or `0` when
  `direction: input`).
- **`max_packets_per_loop`** (*Optional*, int, `1–64`, default `8`): Maximum BLE-MIDI packets flushed per `loop()`
  iteration.
- **`request_low_latency`** (*Optional*, bool, default `true`): Once MIDI notifications are enabled on the link,
  requests Apple-recommended low-latency BLE connection parameters (7.5–15 ms interval, 0 latency, 4 s supervision
  timeout).
- **`ble_id`** (*Optional*, ID): ID of the `esp32_ble` component (auto-resolved).

### Server Options (`type: server`)

- **`security`** (*Optional*, enum, default `none`): GATT encryption requirement applied to both the MIDI I/O
  characteristic and its CCCD (`0x2902`):
  - `none`: Unencrypted read/write/notify (no pairing required).
  - `encrypted`: Requires an encrypted link (Just Works bonding; requires `esp32_ble.auth_req_mode`, e.g. `sc_bond`).
  - `encrypted_mitm`: Requires an authenticated MITM-protected link (requires an MITM `esp32_ble.auth_req_mode` such as
    `sc_mitm_bond` plus either `esp32_ble.io_capability` != `none` or `esp32_ble_server.passkey`).
- **`mtu`** (*Optional*, int, `23–517`, default `247`): Local ATT MTU advertised during MTU exchange (`247` is the BLE
  Data Length Extension single-PDU sweet spot). Actual TX packet sizes automatically adapt to each subscribed peer's
  negotiated MTU (`mtu - 3`, minimum 20 bytes).
- **`priority_advertising`** (*Optional*, bool, default `true`): Sets the 128-bit BLE-MIDI service UUID as ESPHome's
  priority advertising UUID so it is placed in the primary advertisement packet (required by iOS/iPadOS/macOS CoreMIDI
  discovery).
- **`ble_server_id`** (*Optional*, ID): ID of the `esp32_ble_server` component (auto-resolved).

### Client Options (`type: client`)

- **`ble_client_id`** (*Required*, ID): ID of the `ble_client` entry managing the connection to the remote BLE-MIDI
  peripheral (auto-resolved if there is only one `ble_client`). At most one BLE-MIDI client port may attach to a given
  `ble_client_id`.
- **`pair`** (*Optional*, bool, default `false`): Initiate BLE pairing/encryption immediately upon opening the GATT
  connection. For MITM pairing (passkey / numeric comparison), configure `esp32_ble.auth_req_mode` / `io_capability`
  and the pairing triggers/actions on `ble_client:`.

## Examples

### BLE-MIDI Server ↔ DIN UART Bridge

```yaml
esp32_ble:
  name: "MIDI Bridge"
  auth_req_mode: sc_bond

uart:
  - id: uart_midi
    rx_pin: GPIO43
    tx_pin: GPIO44
    baud_rate: 31250
    rx_buffer_size: 1024

midi_uart:
  - id: din
    uart_id: uart_midi
    thru: [ble]

midi_ble:
  - id: ble
    type: server
    security: encrypted
    thru: [din]
```

### Simultaneous BLE-MIDI Server + Client Hub

```yaml
esp32_ble:
  name: "MIDI Hub"
  auth_req_mode: sc_bond

esp32_ble_tracker:

ble_client:
  - id: remote_controller
    mac_address: AA:BB:CC:DD:EE:FF

midi_ble:
  - id: host_ble
    type: server
    security: encrypted
    thru: [controller_ble]
  - id: controller_ble
    type: client
    ble_client_id: remote_controller
    pair: true
    thru: [host_ble]
```

## Transitioning from ESPHome Core `ble_midi` (Deprecated Wrapper)

> **Deprecated:** The `ble_midi` component in this repository is **deprecated** and exists **only** as a temporary
> drop-in replacement to help users transition from ESPHome Core's built-in `ble_midi` component to `midi_ble`
> (`type: client`). Do not use `ble_midi` for new configurations; use `midi_ble` (`type: client`) instead.

`midi_ble` (`type: client`) is a **superset** of ESPHome Core's `ble_midi` component — adding multi-packet SysEx TX
fragmentation, TX packet coalescing and congestion backpressure, low-latency connection interval negotiation,
`thru:` routing to UART/USB/virtual/server ports, `direction` control, polyphonic/channel aftertouch and real-time
triggers/actions, trigger filters, and trigger-context action defaults.

To migrate an existing `ble_midi:` configuration incrementally, you can temporarily override ESPHome Core's `ble_midi`
with this repository's Python-only `ble_midi` wrapper (which runs directly on `midi_ble`'s `MidiBleClientPort` C++
class without duplicating any C++ code):

```yaml
external_components:
  - source: github://open-show-rig/esphome-midi
    components: [midi]
  - source: github://open-show-rig/esphome-midi-ble
    components: [midi_ble, ble_midi]
```

Running `esphome config` or `esphome compile` with `ble_midi:` emits a deprecation warning reminding you to migrate to
`midi_ble`.

### Migration Checklist (`ble_midi` → `midi_ble` with `type: client`)

| ESPHome Core `ble_midi` | `midi_ble` (`type: client`) |
|---|---|
| `ble_midi:` | `midi_ble:` with `type: client` |
| Channels `0–15` (default `0`) | Channels `1–16` (default `1`) |
| `max_sysex_size` (default `256`) | `sysex_max_length` (default `128`) |
| `on_note_on` / `on_note_off`: `(note, velocity, channel)` | `(channel, note, velocity)` (plus optional `channel` / `note` filters) |
| `on_control_change`: `(control_number, value, channel)` | `(channel, control, value)` (plus optional `channel` / `control` filters) |
| `on_program_change`: `(program, channel)` | `(channel, program)` |
| `on_pitch_bend`: `(value, channel)` | `(channel, value)` |
| `on_message`: `(std::span<const uint8_t> data)` | `(const MidiMessage &msg)` |
| `ble_midi.send_note_on` / `send_note_off` (default `velocity: 64`) | `midi.send_note_on` (default `127`) / `midi.send_note_off` (default `0`) |
| `ble_midi.send_control_change` (`control_number:`) | `midi.send_control_change` (`control:`) |
| `ble_midi.send_sysex` (`payload:`) | `midi.send_sysex` (`data:`) |
| `ble_midi.send_program_change` / `send_pitch_bend` / `send_raw` | `midi.send_program_change` / `send_pitch_bend` / `send_raw` |
| `ble_midi.connected` | `midi.is_connected` |

## Notes & Limitations

- **Connection state (`midi.is_connected` / `on_connect` / `on_disconnect`):**
  - On `type: server`: transitions to connected when the first client subscribes to notifications on the MIDI CCCD
    (`0x2902`), and to disconnected when the last subscribed client unsubscribes or disconnects.
  - On `type: client`: transitions to connected once service discovery finds the BLE-MIDI characteristic and the
    peripheral accepts the CCCD notification subscription (`ESP_GATTC_WRITE_DESCR_EVT`), and to disconnected on link
    loss, disconnect, or BLE disable.
  - Messages sent while disconnected are dropped and counted in `tx_dropped`.
- **Multi-client servers:** `esp32_ble_server.max_clients` (default `1`, up to `9`) is supported. Outgoing notifications
  are sized to the minimum negotiated MTU across subscribed clients and broadcast to all subscribed clients.
- **Client write mode:** Prefers GATT Write Without Response (`ESP_GATT_WRITE_TYPE_NO_RSP`) per the BLE-MIDI 1.0 spec
  and automatically falls back to serialized Write With Response (`ESP_GATT_WRITE_TYPE_RSP`) if a peripheral does not
  advertise `WRITE_NR`.
- **Self-thru warning:** `thru: [ble]` emits a validation warning because BLE TX and RX talk to the same remote peer.

## License

Dual-licensed like ESPHome: C++ sources under GPL-3.0-only, Python and documentation under MIT. See `LICENSE`.

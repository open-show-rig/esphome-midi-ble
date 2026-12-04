# ESPHome MIDI BLE (`midi_ble`)

BLE-MIDI 1.0 (MMA M1-2017-11-01) transport component for the [ESPHome MIDI](https://github.com/open-show-rig/esphome-midi)
component suite, built on ESPHome's `esp32_ble_server` stack with no Arduino dependencies.

## Features

- **BLE-MIDI 1.0 peripheral (`type: server`):** Exposes the standard BLE-MIDI GATT service
  (`03B80E5A-EDE8-4B33-A751-6CE34EC4C700`) and MIDI I/O characteristic (`7772E5DB-3868-4112-A1A9-F2669D106BF3`) so
  iPads, iPhones, Macs, Windows, Android, and BLE-MIDI centrals can connect directly to your ESP32.
- **Unified server/client schema:** Accepts an optional `type:` (`server` or `client`, defaulting to `client` when
  `ble_client_id` is set and `server` otherwise) and auto-loads only the BLE backend needed by your config.
  (`type: client` is currently reserved as a skeleton and not yet implemented.)
- **Full BLE-MIDI 1.0 codec:** Handles multi-message packets, running status (with and without timestamps),
  interleaved real-time bytes, empty SysEx (`F0 F7`), and multi-packet SysEx RX reassembly and TX fragmentation across
  arbitrary negotiated ATT MTUs (from 23 bytes up to 517 bytes).
- **Zero-allocation hot paths & backpressure:** Pre-allocated TX packet ring with automatic short-message coalescing
  within the negotiated ATT MTU and Bluedroid `ESP_GATTS_CONGEST_EVT` flow control; GATT Read always returns an empty
  payload per MMA BLE-MIDI §3.
- **iOS / iPadOS / macOS ready:** Optional GATT encryption (`security: encrypted` / `encrypted_mitm`) on both the MIDI
  characteristic and its CCCD (`0x2902`), primary-packet 128-bit MIDI service UUID advertising (`priority_advertising`),
  and low-latency connection interval requests (7.5–15 ms, `request_low_latency`).
- **Full `midi` integration:** Inherits every trigger, action, condition (`midi.is_connected`), `direction`,
  `sysex_max_length`, `allow_thru_echo`, and `thru` routing option from `midi` (bridge BLE ↔ DIN UART ↔ USB-MIDI in
  one line of YAML).

## Requirements

- **ESPHome 2026.11.0+** (for `esp32_ble` security options, `esp32_ble_server` pairing support, and the ESP-IDF 5.5.6
  Bluedroid bonded-key retention fix).
- **Supported targets (v1):** Any ESP32 variant with Bluetooth supported by `esp32_ble` / `esp32_ble_server`
  (ESP32, ESP32-C2, ESP32-C3, ESP32-C5, ESP32-C6, ESP32-H2, ESP32-S3, and ESP32-P4 with `esp32_hosted`; not ESP32-S2).
  Non-ESP platforms (Zephyr/nRF52, RP2040, LibreTiny) do not yet share a platform-neutral GATT server abstraction in
  ESPHome `2026.11.0`; `ble_midi_codec.h/.cpp` is kept framework-free so additional backends can be added cleanly later.

## Installation

Include both `esphome-midi` and `esphome-midi-ble` in `external_components`:

```yaml
external_components:
  - source: github://open-show-rig/esphome-midi
    components: [midi]
  - source: github://open-show-rig/esphome-midi-ble
    components: [midi_ble]
```

## Minimal Configuration

### Unencrypted (quick bench / Android / open central)

```yaml
midi_ble:
  - id: ble
    type: server
    on_note_on:
      - logger.log:
          format: "BLE Note On ch=%u note=%u vel=%u"
          args: [channel, note, velocity]
```

### Encrypted + Bonded (recommended for iPad / iPhone / macOS CoreMIDI)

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

## Configuration Variables

All common [MIDI port options, triggers, actions, and conditions](https://github.com/open-show-rig/esphome-midi/blob/main/README.md)
are supported (`id`, `direction`, `thru`, `sysex_max_length`, `note_on_velocity_zero_as_note_off`, `allow_thru_echo`,
`on_connect`, `on_disconnect`, `on_message`, `on_note_on`, `on_note_off`, `on_control_change`, `on_program_change`,
`on_pitch_bend`, `on_channel_pressure`, `on_poly_pressure`, `on_sysex`, `on_realtime`).

### Role & Common BLE Options

- **`type`** (*Optional*, enum): `server` or `client`. If omitted, defaults to `client` when `ble_client_id` is set,
  otherwise defaults to `server` (with a validation warning so the role is explicit). Only `type: server` is currently
  implemented; at most one `type: server` entry is allowed per device.
- **`tx_buffer_bytes`** (*Optional*, int, `64–8192`): Pre-allocated TX packet queue capacity in bytes. When omitted,
  auto-sized to hold a worst-case `sysex_max_length` message at minimum MTU plus headroom (or `0` when
  `direction: input`).
- **`max_packets_per_loop`** (*Optional*, int, `1–64`, default `8`): Maximum BLE-MIDI notification packets flushed per
  `loop()` iteration.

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
- **`request_low_latency`** (*Optional*, bool, default `true`): Once a client subscribes to the MIDI characteristic,
  requests Apple-recommended low-latency BLE connection parameters (7.5–15 ms interval, 0 latency, 4 s supervision
  timeout).
- **`priority_advertising`** (*Optional*, bool, default `true`): Sets the 128-bit BLE-MIDI service UUID as ESPHome's
  priority advertising UUID so it is placed in the primary advertisement packet (required by iOS/iPadOS/macOS CoreMIDI
  discovery).
- **`ble_id`** (*Optional*, ID): ID of the `esp32_ble` component (auto-resolved).
- **`ble_server_id`** (*Optional*, ID): ID of the `esp32_ble_server` component (auto-resolved).

## Example: BLE-MIDI ↔ DIN UART Bridge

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

## Notes & Limitations

- **Connection state (`midi.is_connected` / `on_connect` / `on_disconnect`):** Transitions to connected when the first
  client subscribes to notifications on the MIDI CCCD (`0x2902`), and to disconnected when the last subscribed client
  unsubscribes or disconnects. Messages sent while disconnected are dropped and counted in `tx_dropped`.
- **Multi-client servers:** `esp32_ble_server.max_clients` (default `1`, up to `9`) is supported. Outgoing notifications
  are sized to the minimum negotiated MTU across subscribed clients and broadcast to all subscribed clients.
- **Self-thru warning:** `thru: [ble]` emits a validation warning because BLE TX and RX talk to the same remote peer.
- **BLE-MIDI client (`type: client`):** Reserved in the schema and C++ skeleton (`MidiBleClientPort`); use ESPHome's
  built-in `ble_midi` component if you need a BLE-MIDI client today.

## License

Dual-licensed like ESPHome: C++ sources under GPL-3.0-only, Python and documentation under MIT. See `LICENSE`.

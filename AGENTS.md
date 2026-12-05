# `esphome-midi-ble` — Agent Guide

BLE-MIDI 1.0 (MMA M1-2017-11-01) transport component (`midi_ble`) — plus the deprecated Python-only `ble_midi`
drop-in transition wrapper — for the ESPHome MIDI component suite.

## Architecture

- **`components/midi_ble/ble_midi_codec.h/.cpp`** — Pure C++ (standard headers + `midi/midi_message.h` only; no
  ESPHome or ESP-IDF headers):
  - `BleMidiDecoder`: stateful 2-state BLE-MIDI packet decoder stripping header/timestamp bytes and feeding plain
    MIDI 1.0 byte chunks into `MidiPort::receive_bytes_()` (reusing `esphome-midi`'s `MidiParser`). Tracks `in_sysex_`
    across packet boundaries and rejects malformed packets and orphaned SysEx continuations.
  - `ble_midi_packet_count()` / `ble_midi_encode_each()`: stateless zero-allocation BLE-MIDI 1.0 encoder handling
    1–3 byte short messages, empty SysEx (`F0 F7`), single-packet SysEx, and multi-packet SysEx fragmentation across
    arbitrary negotiated ATT payloads (`20..512` bytes).
  - `BleMidiTxQueue`: pre-allocated circular byte ring supporting atomic all-or-nothing SysEx fragment enqueuing and
    in-place short-message coalescing for back-to-back short messages sharing the same upper-6-bit timestamp header.
- **`components/midi_ble/midi_ble_server.h/.cpp`** (guarded by `USE_ESP32 && USE_MIDI_BLE_SERVER`):
  - `MidiBleServerPort : public Component, public midi::MidiPort` built on `esp32_ble` + `esp32_ble_server`.
  - Creates the BLE-MIDI service (`03B80E5A-...`), MIDI I/O characteristic (`7772E5DB-...`), CCCD (`0x2902`, with
    encryption permissions matching `security`), and CUD (`0x2901`, `"MIDI"`).
  - Keeps `characteristic->value_` empty (empty GATT Read per MMA §3) and sends notifications directly via
    `esp_ble_gatts_send_indicate(..., need_confirm=false)` using per-client negotiated ATT MTU (`ESP_GATTS_MTU_EVT`)
    and congestion backpressure (`ESP_GATTS_CONGEST_EVT`).
  - Sets `advertising_set_priority_uuid(MIDI_SERVICE_UUID)` (when `priority_advertising: true`), manages its own
    `advertising_start()` / `advertising_stop()` reference, defers low-latency connection param requests until first
    CCCD subscription, and survives BLE disable/re-enable cycles without leaking services.
- **`components/midi_ble/midi_ble_client.h/.cpp`** (guarded by `USE_ESP32 && USE_MIDI_BLE_CLIENT`):
  - `MidiBleClientPort : public Component, public ble_client::BLEClientNode, public midi::MidiPort` built on
    `ble_client` + `esp32_ble`, sharing `ble_midi_codec.h/.cpp`.
  - Discovers the BLE-MIDI service/characteristic and CCCD on `ESP_GATTC_SEARCH_CMPL_EVT`, calls
    `parent()->register_for_notify(...)`, and transitions to `ESTABLISHED` / `set_connected_(true)` on
    `ESP_GATTC_WRITE_DESCR_EVT` (deferring optional `request_low_latency` conn-param update until subscription
    succeeds).
  - Decodes incoming `ESP_GATTC_NOTIFY_EVT` payloads via `BleMidiDecoder` into `MidiPort::receive_bytes_()`.
  - Enqueues outgoing messages in `BleMidiTxQueue` (coalescing short messages within negotiated `ESP_GATTC_CFG_MTU_EVT`
    MTU and fragmenting multi-packet SysEx) and flushes via `esp_ble_gattc_write_char` in `loop()` (driven solely by
    `BLEClient::loop()` while connected, with `Component::loop()` disabled at `setup()` to avoid duplicate loop
    invocations). Prefers `ESP_GATT_WRITE_TYPE_NO_RSP` with `ESP_GATTC_CONGEST_EVT` backpressure and falls back to
    serialized `ESP_GATT_WRITE_TYPE_RSP` (waiting on `ESP_GATTC_WRITE_CHAR_EVT`) if the peripheral lacks `WRITE_NR`.
  - Handles `ble_before_disabled_event_handler()` so `on_disconnect` fires cleanly when BLE disables.
- **`components/midi_ble/__init__.py`**:
  - `MULTI_CONF = True` and `MULTI_CONF_NO_DEFAULT = True` (so auto-loading from `ble_midi` creates no default port).
  - Unified `midi_ble` schema with optional `type:` (`server` | `client`; defaults to `client` if `ble_client_id` is
    present, else `server` — emitting a warning unless `ble_server_id` is set).
  - Config-aware `AUTO_LOAD(config)` loads `midi` plus only the backend needed (`esp32_ble_server` for `server`,
    `ble_client` for `client`) using a platform-backend map (matching `improv_ble`) for future Zephyr/nRF52 expansion.
  - `FINAL_VALIDATE_SCHEMA` enforces at most one `type: server` port, unique `ble_client_id` across all `midi_ble`
    clients and `ble_midi` wrappers, `security: encrypted` / `encrypted_mitm` compatibility with `esp32_ble` and
    `esp32_ble_server`, and chains `midi.final_validate_midi_port()`.
- **`components/ble_midi/__init__.py`** (Python-only, deprecated):
  - Drop-in replacement for ESPHome Core's `ble_midi` component backed directly by `midi_ble::MidiBleClientPort`
    (`AUTO_LOAD = ["midi", "midi_ble"]`, `DEPENDENCIES = ["ble_client"]`, zero C++ files).
  - Emits a deprecation `_LOGGER.warning(...)` during config validation (`esphome config` / `esphome compile`).
  - Translates Core `ble_midi`'s 0–15 channels, trigger signatures (`on_note_on`, `on_note_off`, `on_control_change`,
    `on_program_change`, `on_pitch_bend`, `on_sysex`, `on_message` as `ByteSpan`, `on_connect`, `on_disconnect`),
    actions (`ble_midi.send_*` using `automation.apply_statements_action` / `ApplyBytes`), and `ble_midi.connected`
    condition onto `MidiBleClientPort` / `MidiPort`.

## Testing

- **Host codec unit tests** (ASan + UBSan, `-Wall -Wextra -Werror`):
  ```bash
  bash esphome-midi-ble/tests/unit/run.sh
  ```
- **ESPHome compile tests** (run from the workspace root; local relative `external_components` paths assume sibling
  `../esphome-midi` — CI would need git sources instead):
  ```bash
  esphome compile esphome-midi-ble/tests/esp32-s3-idf.yaml
  esphome compile esphome-midi-ble/tests/esp32-idf.yaml
  esphome compile esphome-midi-ble/tests/esp32-c3-idf.yaml
  esphome compile esphome-midi-ble/tests/esp32-c6-idf.yaml
  esphome compile esphome-midi-ble/tests/esp32-h2-idf.yaml
  esphome compile esphome-midi-ble/tests/esp32-s3-idf-no-midi.yaml
  esphome compile esphome-midi-ble/tests/esp32-s3-idf-mitm.yaml
  esphome compile esphome-midi-ble/tests/esp32-s3-idf-client.yaml
  esphome compile esphome-midi-ble/tests/esp32-s3-idf-dual.yaml
  esphome compile esphome-midi-ble/tests/esp32-s3-idf-ble-midi-compat.yaml
  ```

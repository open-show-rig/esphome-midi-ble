#pragma once

#include "esphome/core/defines.h"

#if defined(USE_ESP32) && defined(USE_MIDI_BLE_CLIENT)

#include <cstddef>
#include <cstdint>

#include <esp_gattc_api.h>

#include "esphome/components/ble_client/ble_client.h"
#include "esphome/components/midi/midi_port.h"
#include "esphome/core/component.h"

#include "ble_midi_codec.h"

namespace esphome::midi_ble {

/// Skeleton for future BLE-MIDI 1.0 central (GATT client) port on ESPHome's `ble_client`.
///
/// Shares `ble_midi_codec.h/.cpp` and `midi::MidiPort` with `MidiBleServerPort`.
class MidiBleClientPort : public Component, public ble_client::BLEClientNode, public midi::MidiPort {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::AFTER_BLUETOOTH; }

  void gattc_event_handler(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if,
                           esp_ble_gattc_cb_param_t *param) override;

  void set_pair(bool pair) { this->pair_ = pair; }
  void set_tx_buffer_bytes(size_t bytes) { this->tx_buffer_bytes_ = bytes; }
  void set_max_packets_per_loop(uint16_t max_packets) { this->max_packets_per_loop_ = max_packets; }

 protected:
  void send_message_(const midi::MidiMessage &msg) override;

  BleMidiDecoder decoder_{};
  BleMidiTxQueue tx_queue_{};
  size_t tx_buffer_bytes_{0};
  uint16_t max_packets_per_loop_{8};
  uint16_t char_handle_{0};
  uint16_t cccd_handle_{0};
  uint16_t mtu_{BLE_MIDI_MIN_ATT_MTU};
  bool pair_{false};
  bool write_without_response_{false};
};

}  // namespace esphome::midi_ble

#endif  // USE_ESP32 && USE_MIDI_BLE_CLIENT

#pragma once

#include "esphome/core/defines.h"

#if defined(USE_ESP32) && defined(USE_MIDI_BLE_SERVER)

#include <cstddef>
#include <cstdint>
#include <span>

#include <esp_gap_ble_api.h>
#include <esp_gatt_defs.h>
#include <esp_gatts_api.h>

#include "esphome/components/esp32_ble/ble.h"
#include "esphome/components/esp32_ble_server/ble_characteristic.h"
#include "esphome/components/esp32_ble_server/ble_descriptor.h"
#include "esphome/components/esp32_ble_server/ble_server.h"
#include "esphome/components/midi/midi_port.h"
#include "esphome/core/component.h"

#include "ble_midi_codec.h"

namespace esphome::midi_ble {

enum class BleSecurity : uint8_t {
  NONE = 0,
  ENCRYPTED = 1,
  ENCRYPTED_MITM = 2,
};

/// BLE-MIDI 1.0 peripheral (GATT server) port on ESPHome's `esp32_ble_server` stack.
class MidiBleServerPort : public Component, public midi::MidiPort {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::AFTER_BLUETOOTH; }

  void set_ble_server(esp32_ble_server::BLEServer *server) { this->server_ = server; }
  void set_security(BleSecurity security) { this->security_ = security; }
  void set_mtu(uint16_t mtu) { this->mtu_ = mtu; }
  void set_tx_buffer_bytes(size_t bytes) { this->tx_buffer_bytes_ = bytes; }
  void set_max_packets_per_loop(uint16_t max_packets) { this->max_packets_per_loop_ = max_packets; }
  void set_request_low_latency(bool enable) { this->request_low_latency_ = enable; }
  void set_priority_advertising(bool enable) { this->priority_advertising_ = enable; }

  /// Registered with `esp32_ble` to observe MTU, congestion, CCCD writes, and client lifecycle.
  void gatts_event_handler(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if, esp_ble_gatts_cb_param_t *param);
  /// Registered with `esp32_ble` to cleanly tear down advertising and client state when BLE disables.
  void ble_before_disabled_event_handler();

  uint32_t get_tx_dropped_disconnected() const { return this->tx_dropped_disconnected_; }
  uint32_t get_tx_dropped_full() const { return this->tx_dropped_full_; }
  uint32_t get_rx_malformed_packets() const { return this->rx_malformed_packets_; }
  uint32_t get_rx_sysex_collisions() const { return this->rx_sysex_collisions_; }
  uint8_t get_subscribed_client_count() const;

 protected:
  struct ClientSlot {
    BleMidiDecoder decoder{};
    uint16_t conn_id{0};
    uint16_t mtu{BLE_MIDI_MIN_ATT_MTU};
    bool active{false};
    bool subscribed{false};
    bool congested{false};
    bool low_latency_requested{false};
  };

  void send_message_(const midi::MidiMessage &msg) override;

  void create_service_();
  void start_advertising_();
  void stop_advertising_();
  void handle_write_(std::span<const uint8_t> data, uint16_t conn_id);
  void flush_tx_();
  void update_connected_state_();

  ClientSlot *find_client_(uint16_t conn_id);
  ClientSlot *find_or_add_client_(uint16_t conn_id);
  void remove_client_(uint16_t conn_id);
  size_t min_subscribed_payload_() const;
  bool any_subscribed_congested_() const;
  esp_gatt_perm_t characteristic_permissions_() const;
  esp_gatt_perm_t cccd_permissions_() const;

  esp32_ble_server::BLEServer *server_{nullptr};
  esp32_ble_server::BLEService *service_{nullptr};
  esp32_ble_server::BLECharacteristic *characteristic_{nullptr};

  ClientSlot clients_[USE_ESP32_BLE_MAX_CONNECTIONS]{};
  BleMidiTxQueue tx_queue_{};

  uint32_t tx_dropped_disconnected_{0};
  uint32_t tx_dropped_full_{0};
  uint32_t rx_malformed_packets_{0};
  uint32_t rx_sysex_collisions_{0};
  uint32_t last_tx_full_warn_ms_{0};
  size_t tx_buffer_bytes_{0};

  uint16_t mtu_{247};
  uint16_t max_packets_per_loop_{8};
  uint16_t char_handle_{0};
  uint16_t cccd_handle_{0};
  uint16_t active_sysex_conn_id_{0};

  BleSecurity security_{BleSecurity::NONE};
  bool request_low_latency_{true};
  bool priority_advertising_{true};
  bool service_created_{false};
  bool service_start_queued_{false};
  bool service_started_{false};
  bool advertising_requested_{false};
  bool has_active_sysex_{false};
};

}  // namespace esphome::midi_ble

#endif  // USE_ESP32 && USE_MIDI_BLE_SERVER

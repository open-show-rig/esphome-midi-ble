#include "midi_ble_client.h"

#if defined(USE_ESP32) && defined(USE_MIDI_BLE_CLIENT)

#include "esphome/core/log.h"

namespace esphome::midi_ble {

static const char *const TAG = "midi.ble.client";

void MidiBleClientPort::setup() {
  this->setup_midi_port_();
  if (this->tx_enabled_ && this->tx_buffer_bytes_ > 0) {
    this->tx_queue_.init(this->tx_buffer_bytes_);
  }
  this->disable_loop();
}

void MidiBleClientPort::loop() {
  // TODO: Drain queued BLE-MIDI TX packets when `MidiBleClientPort` is implemented.
  this->disable_loop();
}

void MidiBleClientPort::gattc_event_handler(esp_gattc_cb_event_t, esp_gatt_if_t, esp_ble_gattc_cb_param_t *) {
  // TODO: Service/characteristic discovery, CCCD subscription, MTU tracking, and RX decoding.
}

void MidiBleClientPort::send_message_(const midi::MidiMessage &) {
  // TODO: Encode and write BLE-MIDI packets to the remote MIDI characteristic.
  this->stats_.tx_dropped++;
}

void MidiBleClientPort::dump_config() {
  ESP_LOGCONFIG(TAG, "MIDI BLE client port:");
  this->dump_midi_port_config_(TAG);
  ESP_LOGCONFIG(TAG, "  Pair on connect: %s", YESNO(this->pair_));
}

}  // namespace esphome::midi_ble

#endif  // USE_ESP32 && USE_MIDI_BLE_CLIENT

#include "midi_ble_client.h"

#if defined(USE_ESP32) && defined(USE_MIDI_BLE_CLIENT)

#include <cinttypes>
#include <cstring>

#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

namespace esphome::midi_ble {

static const char *const TAG = "midi.ble.client";

static constexpr uint32_t TX_FULL_WARN_INTERVAL_MS = 5000;
static constexpr size_t LOG_MAX_BYTES = 32;
// Apple BLE-MIDI recommended low-latency connection parameters: 7.5-15 ms interval, 0 latency, 4 s timeout.
static constexpr uint16_t BLE_MIDI_CONN_MIN_INT = 0x06;  // 6 * 1.25 ms = 7.5 ms
static constexpr uint16_t BLE_MIDI_CONN_MAX_INT = 0x0C;  // 12 * 1.25 ms = 15.0 ms
static constexpr uint16_t BLE_MIDI_CONN_LATENCY = 0;
static constexpr uint16_t BLE_MIDI_CONN_TIMEOUT = 400;  // 400 * 10 ms = 4000 ms

void MidiBleClientPort::setup() {
  this->setup_midi_port_();
  if (this->tx_enabled_ && this->tx_buffer_bytes_ > 0) {
    this->tx_queue_.init(this->tx_buffer_bytes_);
  }
  // Disable our Component loop so `loop()` is driven solely by `BLEClient::loop()` while connected
  // (preventing duplicate `loop()` calls per main-loop iteration and respecting `max_packets_per_loop_`).
  this->disable_loop();
}

void MidiBleClientPort::loop() { this->flush_tx_(); }

void MidiBleClientPort::gattc_event_handler(esp_gattc_cb_event_t event, esp_gatt_if_t,
                                            esp_ble_gattc_cb_param_t *param) {
  switch (event) {
    case ESP_GATTC_OPEN_EVT: {
      if (param->open.status != ESP_GATT_OK && param->open.status != ESP_GATT_ALREADY_OPEN)
        break;
      this->status_clear_warning();
      this->decoder_.reset();
      this->rx_parser_.reset();
      this->tx_queue_.clear();
      this->congested_ = false;
      this->write_pending_ = false;
      this->low_latency_requested_ = false;
      if (this->pair_ && this->parent() != nullptr) {
        esp_err_t err = this->parent()->pair();
        if (err != ESP_OK) {
          ESP_LOGW(TAG, "Pairing failed, error=%d", err);
        }
      }
      break;
    }
    case ESP_GATTC_CFG_MTU_EVT: {
      if (param->cfg_mtu.status == ESP_GATT_OK) {
        this->mtu_ = param->cfg_mtu.mtu;
        ESP_LOGD(TAG, "Negotiated ATT MTU=%u (usable payload=%u)", static_cast<unsigned>(this->mtu_),
                 static_cast<unsigned>(ble_midi_usable_payload(this->mtu_)));
      }
      break;
    }
    case ESP_GATTC_CONGEST_EVT: {
      if (this->parent() != nullptr && param->congest.conn_id == this->parent()->get_conn_id()) {
        this->congested_ = param->congest.congested;
      }
      break;
    }
    case ESP_GATTC_DISCONNECT_EVT:
    case ESP_GATTC_CLOSE_EVT: {
      this->reset_session_();
      break;
    }
    case ESP_GATTC_SEARCH_CMPL_EVT: {
      if (param->search_cmpl.status != ESP_GATT_OK) {
        ESP_LOGW(TAG, "Service discovery failed, status=%d", param->search_cmpl.status);
        this->fail_session_();
        break;
      }
      if (this->parent() == nullptr)
        break;
      auto *characteristic = this->parent()->get_characteristic(
          esp32_ble_tracker::ESPBTUUID::from_raw(BLE_MIDI_SERVICE_UUID),
          esp32_ble_tracker::ESPBTUUID::from_raw(BLE_MIDI_CHARACTERISTIC_UUID));
      // Do not disconnect/reconnect in a loop if the remote device lacks the BLE-MIDI characteristic.
      if (characteristic == nullptr) {
        this->status_set_warning(LOG_STR("No BLE-MIDI characteristic found on remote device"));
        break;
      }
      this->char_handle_ = characteristic->handle;
      this->write_without_response_ = (characteristic->properties & ESP_GATT_CHAR_PROP_BIT_WRITE_NR) != 0;

      auto *cccd = characteristic->get_descriptor(ESP_GATT_UUID_CHAR_CLIENT_CONFIG);
      if (cccd == nullptr) {
        if (this->rx_enabled_) {
          this->status_set_warning(LOG_STR("BLE-MIDI characteristic has no notification descriptor"));
          this->char_handle_ = 0;
          break;
        }
        // Output-only port connected to a write-only peripheral without CCCD: ready immediately.
        this->cccd_handle_ = 0;
        this->mark_ready_();
        break;
      }

      this->cccd_handle_ = cccd->handle;
      // Subscribe even when direction is output-only: BLE-MIDI peripherals (including iOS/macOS and
      // MidiBleServerPort) treat CCCD subscription as the session-ready signal and trigger pairing on it.
      esp_err_t err = this->parent()->register_for_notify(characteristic->handle);
      if (err != ESP_OK) {
        ESP_LOGW(TAG, "register_for_notify failed, error=%d", err);
        this->fail_session_();
      }
      break;
    }
    case ESP_GATTC_REG_FOR_NOTIFY_EVT: {
      if (param->reg_for_notify.handle != this->char_handle_)
        break;
      if (param->reg_for_notify.status != ESP_GATT_OK) {
        ESP_LOGW(TAG, "Registering for notifications failed, status=%d", param->reg_for_notify.status);
        this->fail_session_();
      }
      // On success BLEClientBase writes 0x0001 to the CCCD; readiness is signaled by ESP_GATTC_WRITE_DESCR_EVT.
      break;
    }
    case ESP_GATTC_WRITE_DESCR_EVT: {
      if (this->cccd_handle_ == 0 || param->write.handle != this->cccd_handle_ || this->is_connected())
        break;
      if (param->write.status != ESP_GATT_OK) {
        ESP_LOGW(TAG, "Remote device refused MIDI notification subscription, status=%d", param->write.status);
        this->fail_session_();
        break;
      }
      this->mark_ready_();
      break;
    }
    case ESP_GATTC_WRITE_CHAR_EVT: {
      if (param->write.handle == this->char_handle_) {
        this->write_pending_ = false;
        if (param->write.status != ESP_GATT_OK) {
          ESP_LOGW(TAG, "BLE-MIDI write rejected, status=%d", param->write.status);
        }
      }
      break;
    }
    case ESP_GATTC_NOTIFY_EVT: {
      if (!this->rx_enabled_ || param->notify.handle != this->char_handle_ || param->notify.value_len == 0)
        break;
#if ESPHOME_LOG_LEVEL >= ESPHOME_LOG_LEVEL_VERBOSE
      char hex[format_hex_size(LOG_MAX_BYTES)];
      ESP_LOGV(TAG, "Received %u bytes: %s", static_cast<unsigned>(param->notify.value_len),
               format_hex_to(hex, param->notify.value, param->notify.value_len));
#endif
      const uint32_t malformed_before = this->decoder_.malformed_packets();
      this->decoder_.decode_packet(
          param->notify.value, param->notify.value_len,
          [this](const uint8_t *midi_bytes, size_t len) { this->receive_bytes_(midi_bytes, len); });
      const uint32_t malformed_delta = this->decoder_.malformed_packets() - malformed_before;
      if (malformed_delta > 0) {
        this->rx_malformed_packets_ += malformed_delta;
      }
      break;
    }
    default:
      break;
  }
}

void MidiBleClientPort::ble_before_disabled_event_handler() { this->reset_session_(); }

void MidiBleClientPort::mark_ready_() {
  this->node_state = esp32_ble_tracker::ClientState::ESTABLISHED;
  if (this->request_low_latency_ && !this->low_latency_requested_ && this->parent() != nullptr) {
    this->low_latency_requested_ = true;
    esp_ble_conn_update_params_t conn_params{};
    std::memcpy(conn_params.bda, this->parent()->get_remote_bda(), sizeof(esp_bd_addr_t));
    conn_params.min_int = BLE_MIDI_CONN_MIN_INT;
    conn_params.max_int = BLE_MIDI_CONN_MAX_INT;
    conn_params.latency = BLE_MIDI_CONN_LATENCY;
    conn_params.timeout = BLE_MIDI_CONN_TIMEOUT;
    esp_ble_gap_update_conn_params(&conn_params);
  }
  ESP_LOGI(TAG, "BLE-MIDI client ready (MTU=%u, write_nr=%s)", static_cast<unsigned>(this->mtu_),
           YESNO(this->write_without_response_));
  this->set_connected_(true);
}

void MidiBleClientPort::reset_session_() {
  this->decoder_.reset();
  this->rx_parser_.reset();
  this->tx_queue_.clear();
  this->char_handle_ = 0;
  this->cccd_handle_ = 0;
  this->mtu_ = BLE_MIDI_MIN_ATT_MTU;
  this->congested_ = false;
  this->write_pending_ = false;
  this->low_latency_requested_ = false;
  this->write_without_response_ = false;
  this->node_state = esp32_ble_tracker::ClientState::IDLE;
  this->set_connected_(false);
}

void MidiBleClientPort::fail_session_() {
  this->status_set_warning();
  if (this->parent() != nullptr) {
    this->parent()->disconnect();
  }
}

void MidiBleClientPort::send_message_(const midi::MidiMessage &msg) {
  if (!this->tx_enabled_)
    return;
  if (!this->is_connected() || this->char_handle_ == 0 || this->parent() == nullptr) {
    this->tx_dropped_disconnected_++;
    this->stats_.tx_dropped++;
    return;
  }

  const size_t max_payload = ble_midi_usable_payload(this->mtu_);
  const uint16_t ts = static_cast<uint16_t>(millis() & BLE_MIDI_TIMESTAMP_MASK);
  if (!this->tx_queue_.enqueue(msg, ts, max_payload)) {
    this->tx_dropped_full_++;
    this->stats_.tx_dropped++;
    const uint32_t now = millis();
    if (now - this->last_tx_full_warn_ms_ >= TX_FULL_WARN_INTERVAL_MS) {
      this->last_tx_full_warn_ms_ = now;
      ESP_LOGW(TAG, "BLE-MIDI TX queue full (capacity=%u B); dropped message (total=%" PRIu32 ")",
               static_cast<unsigned>(this->tx_queue_.capacity()), this->tx_dropped_full_);
    }
  }
}

void MidiBleClientPort::flush_tx_() {
  if (this->tx_queue_.empty() || !this->is_connected() || this->char_handle_ == 0 || this->parent() == nullptr ||
      this->congested_ || this->write_pending_) {
    return;
  }

  const esp_gatt_if_t gattc_if = static_cast<esp_gatt_if_t>(this->parent()->get_gattc_if());
  const uint16_t conn_id = this->parent()->get_conn_id();
  const esp_gatt_write_type_t write_type =
      this->write_without_response_ ? ESP_GATT_WRITE_TYPE_NO_RSP : ESP_GATT_WRITE_TYPE_RSP;
  uint8_t pkt[BLE_MIDI_MAX_PAYLOAD];
  uint16_t sent_packets = 0;

  while (sent_packets < this->max_packets_per_loop_ && !this->tx_queue_.empty()) {
    const size_t len = this->tx_queue_.peek(pkt, sizeof(pkt));
    if (len == 0) {
      this->tx_queue_.pop();
      continue;
    }

    esp_err_t err = esp_ble_gattc_write_char(gattc_if, conn_id, this->char_handle_, len, pkt, write_type,
                                             ESP_GATT_AUTH_REQ_NONE);
    if (err == ESP_OK) {
#if ESPHOME_LOG_LEVEL >= ESPHOME_LOG_LEVEL_VERBOSE
      char hex[format_hex_size(LOG_MAX_BYTES)];
      ESP_LOGV(TAG, "Sent %u bytes: %s", static_cast<unsigned>(len), format_hex_to(hex, pkt, len));
#endif
      this->tx_queue_.pop();
      sent_packets++;
      if (!this->write_without_response_) {
        this->write_pending_ = true;
        break;
      }
    } else if (err == ESP_GATT_CONGESTED) {
      this->congested_ = true;
      break;
    } else if (err == ESP_ERR_NO_MEM) {
      // Transient memory pressure: leave packet at queue head and retry on the next loop iteration.
      break;
    } else {
      ESP_LOGW(TAG, "esp_ble_gattc_write_char(len=%u) failed: %d", static_cast<unsigned>(len), err);
      this->tx_queue_.pop();
      this->stats_.tx_dropped++;
      sent_packets++;
    }
  }
}

void MidiBleClientPort::dump_config() {
  ESP_LOGCONFIG(TAG, "MIDI BLE client port:");
  this->dump_midi_port_config_(TAG);
  ESP_LOGCONFIG(TAG,
                "  MAC address: %s\n"
                "  Pair on connect: %s\n"
                "  TX buffer: %u bytes\n"
                "  Max packets per loop: %u\n"
                "  Request low latency: %s\n"
                "  Connected: %s (ATT MTU: %u)",
                this->parent() != nullptr ? this->parent()->address_str() : "<none>", YESNO(this->pair_),
                static_cast<unsigned>(this->tx_buffer_bytes_), static_cast<unsigned>(this->max_packets_per_loop_),
                YESNO(this->request_low_latency_), YESNO(this->is_connected()), static_cast<unsigned>(this->mtu_));
  if (this->tx_dropped_disconnected_ > 0 || this->tx_dropped_full_ > 0 || this->rx_malformed_packets_ > 0) {
    ESP_LOGCONFIG(TAG, "  BLE drops/errors: tx_disconnected=%" PRIu32 " tx_full=%" PRIu32 " rx_malformed=%" PRIu32,
                  this->tx_dropped_disconnected_, this->tx_dropped_full_, this->rx_malformed_packets_);
  }
}

}  // namespace esphome::midi_ble

#endif  // USE_ESP32 && USE_MIDI_BLE_CLIENT

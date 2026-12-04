#include "midi_ble_server.h"

#if defined(USE_ESP32) && defined(USE_MIDI_BLE_SERVER)

#include <algorithm>
#include <cinttypes>
#include <cstring>

#include <esp_gatt_common_api.h>

#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace esphome::midi_ble {

static const char *const TAG = "midi.ble.server";

static constexpr uint16_t BLE_MIDI_SERVICE_NUM_HANDLES = 6;
static constexpr uint32_t TX_FULL_WARN_INTERVAL_MS = 5000;
// Apple BLE-MIDI recommended low-latency connection parameters: 7.5-15 ms interval, 0 latency, 4 s timeout.
static constexpr uint16_t BLE_MIDI_CONN_MIN_INT = 0x06;  // 6 * 1.25 ms = 7.5 ms
static constexpr uint16_t BLE_MIDI_CONN_MAX_INT = 0x0C;  // 12 * 1.25 ms = 15.0 ms
static constexpr uint16_t BLE_MIDI_CONN_LATENCY = 0;
static constexpr uint16_t BLE_MIDI_CONN_TIMEOUT = 400;  // 400 * 10 ms = 4000 ms

static const char *security_to_str(BleSecurity sec) {
  switch (sec) {
    case BleSecurity::NONE:
      return "none";
    case BleSecurity::ENCRYPTED:
      return "encrypted";
    case BleSecurity::ENCRYPTED_MITM:
      return "encrypted_mitm";
    default:
      return "unknown";
  }
}

void MidiBleServerPort::setup() {
  this->setup_midi_port_();
  if (this->tx_enabled_ && this->tx_buffer_bytes_ > 0) {
    this->tx_queue_.init(this->tx_buffer_bytes_);
  }
}

esp_gatt_perm_t MidiBleServerPort::characteristic_permissions_() const {
  switch (this->security_) {
    case BleSecurity::ENCRYPTED:
      return static_cast<esp_gatt_perm_t>(ESP_GATT_PERM_READ_ENCRYPTED | ESP_GATT_PERM_WRITE_ENCRYPTED);
    case BleSecurity::ENCRYPTED_MITM:
      return static_cast<esp_gatt_perm_t>(ESP_GATT_PERM_READ_ENC_MITM | ESP_GATT_PERM_WRITE_ENC_MITM);
    case BleSecurity::NONE:
    default:
      return static_cast<esp_gatt_perm_t>(ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE);
  }
}

esp_gatt_perm_t MidiBleServerPort::cccd_permissions_() const {
  switch (this->security_) {
    case BleSecurity::ENCRYPTED:
      return static_cast<esp_gatt_perm_t>(ESP_GATT_PERM_READ_ENCRYPTED | ESP_GATT_PERM_WRITE_ENCRYPTED);
    case BleSecurity::ENCRYPTED_MITM:
      return static_cast<esp_gatt_perm_t>(ESP_GATT_PERM_READ_ENC_MITM | ESP_GATT_PERM_WRITE_ENC_MITM);
    case BleSecurity::NONE:
    default:
      return static_cast<esp_gatt_perm_t>(ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE);
  }
}

void MidiBleServerPort::create_service_() {
  esp_err_t mtu_err = esp_ble_gatt_set_local_mtu(this->mtu_);
  if (mtu_err != ESP_OK) {
    ESP_LOGW(TAG, "esp_ble_gatt_set_local_mtu(%u) failed: %d", static_cast<unsigned>(this->mtu_), mtu_err);
  }

  const auto service_uuid = esp32_ble::ESPBTUUID::from_raw(BLE_MIDI_SERVICE_UUID);
  this->service_ = this->server_->create_service(service_uuid, true, BLE_MIDI_SERVICE_NUM_HANDLES);
  if (this->service_ == nullptr) {
    ESP_LOGE(TAG, "Failed to create BLE-MIDI service");
    this->mark_failed();
    return;
  }

  const auto char_uuid = esp32_ble::ESPBTUUID::from_raw(BLE_MIDI_CHARACTERISTIC_UUID);
  const auto props = static_cast<esp_gatt_char_prop_t>(
      esp32_ble_server::BLECharacteristic::PROPERTY_READ | esp32_ble_server::BLECharacteristic::PROPERTY_WRITE |
      esp32_ble_server::BLECharacteristic::PROPERTY_WRITE_NR | esp32_ble_server::BLECharacteristic::PROPERTY_NOTIFY);
  this->characteristic_ = this->service_->create_characteristic(char_uuid, props, this->characteristic_permissions_());
  if (this->characteristic_ == nullptr) {
    ESP_LOGE(TAG, "Failed to create BLE-MIDI characteristic");
    this->mark_failed();
    return;
  }

  // Per MMA M1-2017-11-01 section 3, a GATT Read on the MIDI I/O characteristic must return an empty payload.
  this->characteristic_->on_read([this](uint16_t) {
    if (this->characteristic_ != nullptr)
      this->characteristic_->get_value().clear();
  });
  this->characteristic_->on_write(
      [this](std::span<const uint8_t> data, uint16_t conn_id) { this->handle_write_(data, conn_id); });

  // CCCD (0x2902) with permissions matching `security` so subscribing triggers pairing when encrypted.
  auto *cccd = new esp32_ble_server::BLEDescriptor(  // NOLINT(cppcoreguidelines-owning-memory)
      esp32_ble::ESPBTUUID::from_uint16(ESP_GATT_UUID_CHAR_CLIENT_CONFIG), 2, this->cccd_permissions_());
  cccd->set_value({0, 0});
  this->characteristic_->add_descriptor(cccd);

  // Characteristic User Description (0x2901) remains open-read per GATT conventions.
  auto *cud = new esp32_ble_server::BLEDescriptor(  // NOLINT(cppcoreguidelines-owning-memory)
      esp32_ble::ESPBTUUID::from_uint16(ESP_GATT_UUID_CHAR_DESCRIPTION), 4,
      static_cast<esp_gatt_perm_t>(ESP_GATT_PERM_READ));
  cud->set_value({'M', 'I', 'D', 'I'});
  this->characteristic_->add_descriptor(cud);

  this->service_created_ = true;
  this->service_start_queued_ = true;
  this->server_->enqueue_start_service(this->service_);
  ESP_LOGD(TAG, "Created BLE-MIDI GATT service (security=%s, mtu=%u)", security_to_str(this->security_),
           static_cast<unsigned>(this->mtu_));
}

void MidiBleServerPort::start_advertising_() {
  if (this->priority_advertising_) {
    esp32_ble::global_ble->advertising_set_priority_uuid(esp32_ble::ESPBTUUID::from_raw(BLE_MIDI_SERVICE_UUID));
  }
  if (!this->advertising_requested_) {
    this->advertising_requested_ = true;
    esp32_ble::global_ble->advertising_start();
  }
}

void MidiBleServerPort::stop_advertising_() {
  if (this->advertising_requested_) {
    this->advertising_requested_ = false;
    esp32_ble::global_ble->advertising_stop();
  }
}

void MidiBleServerPort::loop() {
  if (this->server_ == nullptr || !this->server_->is_running())
    return;

  if (!this->service_created_) {
    this->create_service_();
    return;
  }

  if (this->service_ == nullptr)
    return;

  if (!this->service_started_) {
    if (this->service_->is_running()) {
      this->service_started_ = true;
      this->start_advertising_();
      ESP_LOGD(TAG, "BLE-MIDI server running and advertising");
    } else if (!this->service_start_queued_ && this->service_->is_created()) {
      // Service was recreated after a BLE disable/re-enable cycle.
      this->service_start_queued_ = true;
      this->server_->enqueue_start_service(this->service_);
      return;
    } else {
      return;
    }
  }

  this->flush_tx_();

  if (this->tx_queue_.empty() || !this->is_connected() || this->any_subscribed_congested_()) {
    this->disable_loop();
  }
}

void MidiBleServerPort::gatts_event_handler(esp_gatts_cb_event_t event, esp_gatt_if_t,
                                            esp_ble_gatts_cb_param_t *param) {
  switch (event) {
    case ESP_GATTS_ADD_CHAR_EVT: {
      if (this->service_ != nullptr && param->add_char.service_handle == this->service_->get_handle() &&
          esp32_ble::ESPBTUUID::from_uuid(param->add_char.char_uuid) ==
              esp32_ble::ESPBTUUID::from_raw(BLE_MIDI_CHARACTERISTIC_UUID)) {
        this->char_handle_ = param->add_char.attr_handle;
      }
      break;
    }
    case ESP_GATTS_ADD_CHAR_DESCR_EVT: {
      if (this->service_ != nullptr && param->add_char_descr.service_handle == this->service_->get_handle() &&
          esp32_ble::ESPBTUUID::from_uuid(param->add_char_descr.descr_uuid) ==
              esp32_ble::ESPBTUUID::from_uint16(ESP_GATT_UUID_CHAR_CLIENT_CONFIG)) {
        this->cccd_handle_ = param->add_char_descr.attr_handle;
      }
      break;
    }
    case ESP_GATTS_CONNECT_EVT: {
      // Only handle peripheral links (link_role == 1); link_role == 0 belongs to ble_client.
      if (param->connect.link_role != 1)
        break;
      ClientSlot *slot = this->find_or_add_client_(param->connect.conn_id);
      if (slot != nullptr) {
        slot->mtu = BLE_MIDI_MIN_ATT_MTU;
        slot->subscribed = false;
        slot->congested = false;
        slot->low_latency_requested = false;
        slot->decoder.reset();
      }
      break;
    }
    case ESP_GATTS_MTU_EVT: {
      ClientSlot *slot = this->find_client_(param->mtu.conn_id);
      if (slot != nullptr) {
        slot->mtu = param->mtu.mtu;
        ESP_LOGD(TAG, "Client conn_id=%u negotiated ATT MTU=%u (usable payload=%u)",
                 static_cast<unsigned>(param->mtu.conn_id), static_cast<unsigned>(slot->mtu),
                 static_cast<unsigned>(ble_midi_usable_payload(slot->mtu)));
      }
      break;
    }
    case ESP_GATTS_CONGEST_EVT: {
      ClientSlot *slot = this->find_client_(param->congest.conn_id);
      if (slot != nullptr) {
        slot->congested = param->congest.congested;
        if (!slot->congested && !this->tx_queue_.empty()) {
          this->enable_loop();
        }
      }
      break;
    }
    case ESP_GATTS_WRITE_EVT: {
      if (this->cccd_handle_ != 0 && param->write.handle == this->cccd_handle_ && param->write.len == 2 &&
          !param->write.is_prep) {
        const uint16_t cccd =
            static_cast<uint16_t>(param->write.value[0]) | (static_cast<uint16_t>(param->write.value[1]) << 8);
        ClientSlot *slot = this->find_or_add_client_(param->write.conn_id);
        if (slot != nullptr) {
          slot->subscribed = (cccd & 0x0003) != 0;
          ESP_LOGD(TAG, "Client conn_id=%u MIDI CCCD=0x%04X (subscribed=%s)",
                   static_cast<unsigned>(param->write.conn_id), static_cast<unsigned>(cccd), YESNO(slot->subscribed));
          this->update_connected_state_();
          if (slot->subscribed) {
            // Defer low-latency connection parameter updates until CCCD subscription so the request does not
            // collide with SMP pairing/passkey entry on encrypted links.
            if (this->request_low_latency_ && !slot->low_latency_requested) {
              slot->low_latency_requested = true;
              esp_ble_conn_update_params_t conn_params{};
              std::memcpy(conn_params.bda, param->write.bda, sizeof(esp_bd_addr_t));
              conn_params.min_int = BLE_MIDI_CONN_MIN_INT;
              conn_params.max_int = BLE_MIDI_CONN_MAX_INT;
              conn_params.latency = BLE_MIDI_CONN_LATENCY;
              conn_params.timeout = BLE_MIDI_CONN_TIMEOUT;
              esp_ble_gap_update_conn_params(&conn_params);
            }
            if (!this->tx_queue_.empty()) {
              this->enable_loop();
            }
          }
        }
      }
      break;
    }
    case ESP_GATTS_DISCONNECT_EVT: {
      this->remove_client_(param->disconnect.conn_id);
      if (this->has_active_sysex_ && this->active_sysex_conn_id_ == param->disconnect.conn_id) {
        this->has_active_sysex_ = false;
        this->rx_parser_.reset();
      }
      this->update_connected_state_();
      break;
    }
    default:
      break;
  }
}

void MidiBleServerPort::ble_before_disabled_event_handler() {
  this->stop_advertising_();
  for (auto &slot : this->clients_) {
    slot = ClientSlot{};
  }
  this->char_handle_ = 0;
  this->cccd_handle_ = 0;
  this->service_start_queued_ = false;
  this->service_started_ = false;
  this->has_active_sysex_ = false;
  this->rx_parser_.reset();
  this->tx_queue_.clear();
  this->set_connected_(false);
  // Keep loop enabled so when BLE is re-enabled we restart the recreated service and advertising.
  this->enable_loop();
}

void MidiBleServerPort::handle_write_(std::span<const uint8_t> data, uint16_t conn_id) {
  if (!this->rx_enabled_ || data.empty())
    return;

  ClientSlot *slot = this->find_or_add_client_(conn_id);
  if (slot == nullptr)
    return;

  // Guard the shared RX parser against interleaved multi-packet SysEx from another client.
  if (this->has_active_sysex_ && this->active_sysex_conn_id_ != conn_id) {
    this->rx_sysex_collisions_++;
    ESP_LOGW(TAG, "Dropped packet from conn_id=%u while conn_id=%u has an open SysEx", static_cast<unsigned>(conn_id),
             static_cast<unsigned>(this->active_sysex_conn_id_));
    return;
  }

  const uint32_t malformed_before = slot->decoder.malformed_packets();
  slot->decoder.decode_packet(data.data(), data.size(),
                              [this](const uint8_t *midi_bytes, size_t len) { this->receive_bytes_(midi_bytes, len); });
  const uint32_t malformed_delta = slot->decoder.malformed_packets() - malformed_before;
  if (malformed_delta > 0) {
    this->rx_malformed_packets_ += malformed_delta;
  }

  if (slot->decoder.in_sysex()) {
    this->has_active_sysex_ = true;
    this->active_sysex_conn_id_ = conn_id;
  } else if (this->has_active_sysex_ && this->active_sysex_conn_id_ == conn_id) {
    this->has_active_sysex_ = false;
  }
}

void MidiBleServerPort::send_message_(const midi::MidiMessage &msg) {
  if (!this->tx_enabled_)
    return;
  if (!this->is_connected() || this->char_handle_ == 0 || this->server_ == nullptr || !this->server_->is_running()) {
    this->tx_dropped_disconnected_++;
    this->stats_.tx_dropped++;
    return;
  }

  const size_t max_payload = this->min_subscribed_payload_();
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
    return;
  }
  this->enable_loop();
}

void MidiBleServerPort::flush_tx_() {
  if (this->tx_queue_.empty() || this->char_handle_ == 0 || this->server_ == nullptr || !this->server_->is_running() ||
      !this->is_connected() || this->any_subscribed_congested_()) {
    return;
  }

  const esp_gatt_if_t gatts_if = this->server_->get_gatts_if();
  uint8_t pkt[BLE_MIDI_MAX_PAYLOAD];
  uint16_t sent_packets = 0;

  while (sent_packets < this->max_packets_per_loop_ && !this->tx_queue_.empty()) {
    const size_t len = this->tx_queue_.peek(pkt, sizeof(pkt));
    if (len == 0) {
      this->tx_queue_.pop();
      continue;
    }

    bool congested = false;
    bool sent_any = false;
    for (auto &slot : this->clients_) {
      if (!slot.active || !slot.subscribed)
        continue;
      esp_err_t err = esp_ble_gatts_send_indicate(gatts_if, slot.conn_id, this->char_handle_, len, pkt, false);
      if (err == ESP_OK) {
        sent_any = true;
      } else if (err == ESP_ERR_NO_MEM || err == ESP_GATT_CONGESTED) {
        slot.congested = true;
        congested = true;
        break;
      } else {
        ESP_LOGW(TAG, "esp_ble_gatts_send_indicate(conn_id=%u, len=%u) failed: %d", static_cast<unsigned>(slot.conn_id),
                 static_cast<unsigned>(len), err);
      }
    }

    if (congested && !sent_any) {
      // Backpressure before any client received this packet: leave it at queue head to retry on uncongest.
      break;
    }

    this->tx_queue_.pop();
    sent_packets++;
    if (congested)
      break;
  }
}

void MidiBleServerPort::update_connected_state_() {
  const bool any_subscribed = this->get_subscribed_client_count() > 0;
  if (!any_subscribed) {
    this->tx_queue_.clear();
  }
  this->set_connected_(any_subscribed);
}

uint8_t MidiBleServerPort::get_subscribed_client_count() const {
  uint8_t count = 0;
  for (const auto &slot : this->clients_) {
    if (slot.active && slot.subscribed)
      count++;
  }
  return count;
}

MidiBleServerPort::ClientSlot *MidiBleServerPort::find_client_(uint16_t conn_id) {
  for (auto &slot : this->clients_) {
    if (slot.active && slot.conn_id == conn_id)
      return &slot;
  }
  return nullptr;
}

MidiBleServerPort::ClientSlot *MidiBleServerPort::find_or_add_client_(uint16_t conn_id) {
  if (auto *existing = this->find_client_(conn_id))
    return existing;
  for (auto &slot : this->clients_) {
    if (!slot.active) {
      slot = ClientSlot{};
      slot.active = true;
      slot.conn_id = conn_id;
      return &slot;
    }
  }
  ESP_LOGW(TAG, "BLE client table full; cannot track conn_id=%u", static_cast<unsigned>(conn_id));
  return nullptr;
}

void MidiBleServerPort::remove_client_(uint16_t conn_id) {
  for (auto &slot : this->clients_) {
    if (slot.active && slot.conn_id == conn_id) {
      slot = ClientSlot{};
      return;
    }
  }
}

size_t MidiBleServerPort::min_subscribed_payload_() const {
  size_t min_payload = BLE_MIDI_MAX_PAYLOAD;
  bool found = false;
  for (const auto &slot : this->clients_) {
    if (!slot.active || !slot.subscribed)
      continue;
    min_payload = std::min(min_payload, ble_midi_usable_payload(slot.mtu));
    found = true;
  }
  return found ? min_payload : BLE_MIDI_MIN_PAYLOAD;
}

bool MidiBleServerPort::any_subscribed_congested_() const {
  for (const auto &slot : this->clients_) {
    if (slot.active && slot.subscribed && slot.congested)
      return true;
  }
  return false;
}

void MidiBleServerPort::dump_config() {
  ESP_LOGCONFIG(TAG, "MIDI BLE server port:");
  this->dump_midi_port_config_(TAG);
  ESP_LOGCONFIG(TAG,
                "  Security: %s\n"
                "  Requested ATT MTU: %u\n"
                "  TX buffer: %u bytes\n"
                "  Max packets per loop: %u\n"
                "  Request low latency: %s\n"
                "  Priority advertising: %s\n"
                "  Subscribed clients: %u",
                security_to_str(this->security_), static_cast<unsigned>(this->mtu_),
                static_cast<unsigned>(this->tx_buffer_bytes_), static_cast<unsigned>(this->max_packets_per_loop_),
                YESNO(this->request_low_latency_), YESNO(this->priority_advertising_),
                static_cast<unsigned>(this->get_subscribed_client_count()));
  if (this->tx_dropped_disconnected_ > 0 || this->tx_dropped_full_ > 0 || this->rx_malformed_packets_ > 0 ||
      this->rx_sysex_collisions_ > 0) {
    ESP_LOGCONFIG(TAG,
                  "  BLE drops/errors: tx_disconnected=%" PRIu32 " tx_full=%" PRIu32 " rx_malformed=%" PRIu32
                  " rx_sysex_collisions=%" PRIu32,
                  this->tx_dropped_disconnected_, this->tx_dropped_full_, this->rx_malformed_packets_,
                  this->rx_sysex_collisions_);
  }
}

}  // namespace esphome::midi_ble

#endif  // USE_ESP32 && USE_MIDI_BLE_SERVER

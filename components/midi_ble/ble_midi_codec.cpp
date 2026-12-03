#include "ble_midi_codec.h"

namespace esphome::midi_ble {

size_t ble_midi_packet_count(const midi::MidiMessage &msg, size_t max_payload) {
  if (!msg.is_valid() || max_payload < 5)
    return 0;
  if (max_payload > BLE_MIDI_MAX_PAYLOAD)
    max_payload = BLE_MIDI_MAX_PAYLOAD;

  if (!msg.is_sysex()) {
    const size_t midi_len = midi::midi_message_length(msg.status);
    return (midi_len > 0 && midi_len <= 3) ? 1 : 0;
  }

  if (msg.sysex_data == nullptr || msg.sysex_length < 2 || msg.sysex_data[0] != midi::MIDI_SYSEX_START ||
      msg.sysex_data[msg.sysex_length - 1] != midi::MIDI_SYSEX_END) {
    return 0;
  }

  const size_t body_len = msg.sysex_length - 2;
  if (body_len + 5 <= max_payload)
    return 1;

  size_t count = 1;  // start packet
  size_t offset = std::min(body_len, max_payload - 3);
  while (true) {
    const size_t rem = body_len - offset;
    if (rem + 3 <= max_payload) {
      count++;
      break;
    }
    offset += std::min(rem, max_payload - 1);
    count++;
  }
  return count;
}

void BleMidiTxQueue::init(size_t capacity_bytes) {
  this->buf_.reset();
  this->capacity_ = capacity_bytes;
  if (capacity_bytes > 0) {
    this->buf_ = std::make_unique<uint8_t[]>(capacity_bytes);
  }
  this->clear();
}

void BleMidiTxQueue::clear() {
  this->head_ = 0;
  this->tail_ = 0;
  this->used_ = 0;
  this->packet_count_ = 0;
  this->last_record_pos_ = 0;
  this->last_record_len_ = 0;
  this->last_record_header_ = 0;
  this->last_record_coalescable_ = false;
}

void BleMidiTxQueue::write_ring_(size_t pos, const uint8_t *data, size_t length) {
  const size_t first = std::min(length, this->capacity_ - pos);
  std::memcpy(this->buf_.get() + pos, data, first);
  if (first < length) {
    std::memcpy(this->buf_.get(), data + first, length - first);
  }
}

void BleMidiTxQueue::read_ring_(size_t pos, uint8_t *out, size_t length) const {
  const size_t first = std::min(length, this->capacity_ - pos);
  std::memcpy(out, this->buf_.get() + pos, first);
  if (first < length) {
    std::memcpy(out + first, this->buf_.get(), length - first);
  }
}

bool BleMidiTxQueue::push_packet_(const uint8_t *packet, size_t length, bool coalescable) {
  if (this->capacity_ == 0 || length == 0 || length > BLE_MIDI_MAX_PAYLOAD)
    return false;
  const size_t record_bytes = RECORD_HEADER_SIZE + length;
  if (this->free_bytes() < record_bytes)
    return false;

  const size_t record_pos = this->tail_;
  const uint8_t header[RECORD_HEADER_SIZE] = {
      static_cast<uint8_t>(length & 0xFF),
      static_cast<uint8_t>((length >> 8) & 0xFF),
      coalescable ? FLAG_COALESCABLE : static_cast<uint8_t>(0),
  };
  this->write_ring_(record_pos, header, RECORD_HEADER_SIZE);
  this->write_ring_(this->advance_(record_pos, RECORD_HEADER_SIZE), packet, length);
  this->tail_ = this->advance_(record_pos, record_bytes);
  this->used_ += record_bytes;
  this->packet_count_++;

  this->last_record_pos_ = record_pos;
  this->last_record_len_ = static_cast<uint16_t>(length);
  this->last_record_header_ = packet[0];
  this->last_record_coalescable_ = coalescable;
  return true;
}

bool BleMidiTxQueue::enqueue(const midi::MidiMessage &msg, uint16_t timestamp_ms, size_t max_payload) {
  if (this->capacity_ == 0 || !msg.is_valid() || max_payload < 5)
    return false;
  if (max_payload > BLE_MIDI_MAX_PAYLOAD)
    max_payload = BLE_MIDI_MAX_PAYLOAD;

  if (!msg.is_sysex()) {
    const size_t midi_len = midi::midi_message_length(msg.status);
    if (midi_len == 0 || midi_len > 3)
      return false;

    const uint8_t hdr = ble_midi_header_byte(timestamp_ms);
    const uint8_t ts = ble_midi_timestamp_byte(timestamp_ms);
    uint8_t append_bytes[4];
    append_bytes[0] = ts;
    append_bytes[1] = msg.status;
    if (midi_len >= 2)
      append_bytes[2] = msg.data1;
    if (midi_len >= 3)
      append_bytes[3] = msg.data2;
    const size_t append_len = 1 + midi_len;

    // Coalesce into the tail packet if it is a short-message packet with the same timestamp header
    // and enough room under `max_payload` and within the ring buffer.
    if (this->packet_count_ > 0 && this->last_record_coalescable_ && this->last_record_header_ == hdr &&
        static_cast<size_t>(this->last_record_len_) + append_len <= max_payload && this->free_bytes() >= append_len) {
      this->write_ring_(this->tail_, append_bytes, append_len);
      this->tail_ = this->advance_(this->tail_, append_len);
      this->used_ += append_len;
      this->last_record_len_ = static_cast<uint16_t>(this->last_record_len_ + append_len);
      const uint8_t new_len_bytes[2] = {
          static_cast<uint8_t>(this->last_record_len_ & 0xFF),
          static_cast<uint8_t>((this->last_record_len_ >> 8) & 0xFF),
      };
      this->write_ring_(this->last_record_pos_, new_len_bytes, sizeof(new_len_bytes));
      return true;
    }

    uint8_t pkt[5];
    pkt[0] = hdr;
    std::memcpy(pkt + 1, append_bytes, append_len);
    return this->push_packet_(pkt, 1 + append_len, true);
  }

  // SysEx: verify total bytes needed across all fragments first so enqueue is atomic.
  const size_t fragments = ble_midi_packet_count(msg, max_payload);
  if (fragments == 0)
    return false;
  size_t total_needed = 0;
  ble_midi_encode_each(msg, timestamp_ms, max_payload,
                       [&](const uint8_t *, size_t len) { total_needed += RECORD_HEADER_SIZE + len; });
  if (this->free_bytes() < total_needed)
    return false;

  bool ok = true;
  ble_midi_encode_each(msg, timestamp_ms, max_payload, [&](const uint8_t *pkt, size_t len) {
    if (ok)
      ok = this->push_packet_(pkt, len, false);
  });
  return ok;
}

size_t BleMidiTxQueue::peek(uint8_t *out, size_t out_capacity) const {
  if (this->packet_count_ == 0 || out == nullptr)
    return 0;
  uint8_t header[RECORD_HEADER_SIZE];
  this->read_ring_(this->head_, header, RECORD_HEADER_SIZE);
  const size_t len = static_cast<size_t>(header[0]) | (static_cast<size_t>(header[1]) << 8);
  if (len == 0 || len > out_capacity)
    return 0;
  this->read_ring_(this->advance_(this->head_, RECORD_HEADER_SIZE), out, len);
  return len;
}

void BleMidiTxQueue::pop() {
  if (this->packet_count_ == 0)
    return;
  uint8_t header[RECORD_HEADER_SIZE];
  this->read_ring_(this->head_, header, RECORD_HEADER_SIZE);
  const size_t len = static_cast<size_t>(header[0]) | (static_cast<size_t>(header[1]) << 8);
  const size_t record_bytes = RECORD_HEADER_SIZE + len;
  this->head_ = this->advance_(this->head_, record_bytes);
  this->used_ -= record_bytes;
  this->packet_count_--;
  if (this->packet_count_ == 0) {
    this->last_record_coalescable_ = false;
    this->last_record_len_ = 0;
  }
}

}  // namespace esphome::midi_ble

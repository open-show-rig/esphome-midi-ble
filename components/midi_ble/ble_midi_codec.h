#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>

#include "esphome/components/midi/midi_message.h"

namespace esphome::midi_ble {

// Standard BLE-MIDI 1.0 Service and Characteristic UUIDs (MMA M1-2017-11-01).
static constexpr const char *BLE_MIDI_SERVICE_UUID = "03B80E5A-EDE8-4B33-A751-6CE34EC4C700";
static constexpr const char *BLE_MIDI_CHARACTERISTIC_UUID = "7772E5DB-3868-4112-A1A9-F2669D106BF3";

static constexpr uint16_t BLE_MIDI_MIN_ATT_MTU = 23;
static constexpr uint16_t BLE_MIDI_MAX_ATT_MTU = 517;
static constexpr size_t BLE_MIDI_ATT_OVERHEAD = 3;
static constexpr size_t BLE_MIDI_MIN_PAYLOAD = BLE_MIDI_MIN_ATT_MTU - BLE_MIDI_ATT_OVERHEAD;  // 20
static constexpr size_t BLE_MIDI_MAX_PAYLOAD = 512;  // GATT maximum attribute value length
static constexpr uint16_t BLE_MIDI_TIMESTAMP_MASK = 0x1FFF;
static constexpr uint8_t BLE_MIDI_HEADER_MASK = 0x3F;
static constexpr uint8_t BLE_MIDI_TIMESTAMP_LOW_MASK = 0x7F;
static constexpr uint8_t BLE_MIDI_HIGH_BIT = 0x80;

/// Compute the BLE-MIDI 1.0 packet header byte (`0b10xxxxxx` = bits 12..7 of 13-bit ms timestamp).
constexpr uint8_t ble_midi_header_byte(uint16_t timestamp_ms) {
  return static_cast<uint8_t>(BLE_MIDI_HIGH_BIT | ((timestamp_ms >> 7) & BLE_MIDI_HEADER_MASK));
}

/// Compute the BLE-MIDI 1.0 timestamp low byte (`0b1xxxxxxx` = bits 6..0 of 13-bit ms timestamp).
constexpr uint8_t ble_midi_timestamp_byte(uint16_t timestamp_ms) {
  return static_cast<uint8_t>(BLE_MIDI_HIGH_BIT | (timestamp_ms & BLE_MIDI_TIMESTAMP_LOW_MASK));
}

/// Usable GATT notification/write payload size for a negotiated ATT MTU, clamped to [20, 512].
constexpr size_t ble_midi_usable_payload(uint16_t att_mtu) {
  if (att_mtu <= BLE_MIDI_MIN_ATT_MTU)
    return BLE_MIDI_MIN_PAYLOAD;
  const size_t usable = static_cast<size_t>(att_mtu) - BLE_MIDI_ATT_OVERHEAD;
  return usable > BLE_MIDI_MAX_PAYLOAD ? BLE_MIDI_MAX_PAYLOAD : usable;
}

/// Stateful BLE-MIDI 1.0 packet decoder (MMA M1-2017-11-01).
///
/// Strips BLE-MIDI header and timestamp bytes and emits plain MIDI 1.0 byte chunks suitable for
/// feeding directly into `midi::MidiParser` (via `MidiPort::receive_bytes_()`). Tracks open SysEx
/// across packet boundaries and rejects orphaned continuation packets (running status never crosses
/// BLE packet boundaries per spec). Zero heap allocation.
class BleMidiDecoder {
 public:
  void reset() { this->in_sysex_ = false; }
  bool in_sysex() const { return this->in_sysex_; }
  uint32_t malformed_packets() const { return this->malformed_packets_; }

  /// Decode one BLE-MIDI packet, calling `emit_bytes(const uint8_t *data, size_t len)` with plain
  /// MIDI 1.0 bytes. Returns false and increments `malformed_packets()` on framing errors.
  template<typename EmitFn> bool decode_packet(const uint8_t *packet, size_t length, EmitFn &&emit_bytes) {
    if (packet == nullptr || length < 2 || (packet[0] & BLE_MIDI_HIGH_BIT) == 0) {
      this->malformed_packets_++;
      return false;
    }
    // Per MMA M1-2017-11-01, a packet whose byte 1 has bit 7 clear is ONLY valid as a SysEx
    // continuation. Reject orphaned continuations so they cannot be misread as running status.
    if ((packet[1] & BLE_MIDI_HIGH_BIT) == 0 && !this->in_sysex_) {
      this->malformed_packets_++;
      return false;
    }

    uint8_t chunk[64];
    size_t chunk_len = 0;
    auto flush = [&]() {
      if (chunk_len > 0) {
        emit_bytes(chunk, chunk_len);
        chunk_len = 0;
      }
    };
    auto push = [&](uint8_t b) {
      chunk[chunk_len++] = b;
      if (chunk_len == sizeof(chunk))
        flush();
    };

    // After the header byte (index 0), any byte with bit 7 set is a timestamp when `expect_timestamp`
    // is true and a MIDI status byte immediately following a timestamp. Data bytes (bit 7 clear)
    // always carry MIDI payload and re-arm `expect_timestamp`.
    bool expect_timestamp = true;
    for (size_t i = 1; i < length; i++) {
      const uint8_t byte = packet[i];
      if ((byte & BLE_MIDI_HIGH_BIT) == 0) {
        push(byte);
        expect_timestamp = true;
        continue;
      }
      if (expect_timestamp) {
        expect_timestamp = false;
        continue;
      }
      expect_timestamp = true;
      if (byte == midi::MIDI_SYSEX_START) {
        this->in_sysex_ = true;
      } else if (!midi::midi_is_realtime_byte(byte)) {
        // 0xF7 or any non-realtime status byte terminates an open SysEx.
        this->in_sysex_ = false;
      }
      push(byte);
    }

    flush();
    return true;
  }

 protected:
  uint32_t malformed_packets_{0};
  bool in_sysex_{false};
};

/// Count how many BLE-MIDI packets `ble_midi_encode_each()` will emit for `msg` at `max_payload`.
/// Returns 0 if `msg` is invalid or `max_payload < 5`.
size_t ble_midi_packet_count(const midi::MidiMessage &msg, size_t max_payload);

/// Encode one `MidiMessage` into one or more BLE-MIDI 1.0 packets of at most `max_payload` bytes,
/// invoking `emit_packet(const uint8_t *data, size_t length)` for each packet.
///
/// Handles all short messages (1-3 bytes), empty SysEx (`F0 F7`), single-packet SysEx, and
/// multi-packet SysEx fragmentation across arbitrary ATT MTUs (`max_payload` clamped to [5, 512]).
/// Returns the number of packets emitted (0 if invalid or `max_payload < 5`).
template<typename EmitFn>
size_t ble_midi_encode_each(const midi::MidiMessage &msg, uint16_t timestamp_ms, size_t max_payload,
                            EmitFn &&emit_packet) {
  if (!msg.is_valid() || max_payload < 5)
    return 0;
  if (max_payload > BLE_MIDI_MAX_PAYLOAD)
    max_payload = BLE_MIDI_MAX_PAYLOAD;

  const uint8_t hdr = ble_midi_header_byte(timestamp_ms);
  const uint8_t ts = ble_midi_timestamp_byte(timestamp_ms);

  if (!msg.is_sysex()) {
    const size_t midi_len = midi::midi_message_length(msg.status);
    if (midi_len == 0 || midi_len > 3)
      return 0;
    uint8_t pkt[5];
    pkt[0] = hdr;
    pkt[1] = ts;
    pkt[2] = msg.status;
    if (midi_len >= 2)
      pkt[3] = msg.data1;
    if (midi_len >= 3)
      pkt[4] = msg.data2;
    emit_packet(pkt, 2 + midi_len);
    return 1;
  }

  if (msg.sysex_data == nullptr || msg.sysex_length < 2 || msg.sysex_data[0] != midi::MIDI_SYSEX_START ||
      msg.sysex_data[msg.sysex_length - 1] != midi::MIDI_SYSEX_END) {
    return 0;
  }

  const uint8_t *body = msg.sysex_data + 1;
  const size_t body_len = msg.sysex_length - 2;
  uint8_t pkt[BLE_MIDI_MAX_PAYLOAD];

  // Single-packet SysEx: [hdr, ts, F0, body..., ts, F7]
  if (body_len + 5 <= max_payload) {
    pkt[0] = hdr;
    pkt[1] = ts;
    pkt[2] = midi::MIDI_SYSEX_START;
    if (body_len > 0)
      std::memcpy(pkt + 3, body, body_len);
    pkt[3 + body_len] = ts;
    pkt[4 + body_len] = midi::MIDI_SYSEX_END;
    emit_packet(pkt, body_len + 5);
    return 1;
  }

  // Multi-packet SysEx:
  //   Start packet:        [hdr, ts, F0, body_chunk_0...]
  //   Continuation packet: [hdr, body_chunk_k...] (no timestamp before continuation data)
  //   Final packet:        [hdr, remaining_body..., ts, F7]
  size_t emitted = 0;
  size_t offset = 0;

  // Packet 0: start
  const size_t first_chunk = std::min(body_len, max_payload - 3);
  pkt[0] = hdr;
  pkt[1] = ts;
  pkt[2] = midi::MIDI_SYSEX_START;
  if (first_chunk > 0)
    std::memcpy(pkt + 3, body, first_chunk);
  emit_packet(pkt, 3 + first_chunk);
  emitted++;
  offset += first_chunk;

  while (true) {
    const size_t rem = body_len - offset;
    if (rem + 3 <= max_payload) {
      // Final packet fits remaining body + [ts, F7]
      pkt[0] = hdr;
      if (rem > 0)
        std::memcpy(pkt + 1, body + offset, rem);
      pkt[1 + rem] = ts;
      pkt[2 + rem] = midi::MIDI_SYSEX_END;
      emit_packet(pkt, rem + 3);
      emitted++;
      break;
    }
    // Continuation packet (at most max_payload - 1 data bytes)
    const size_t chunk = std::min(rem, max_payload - 1);
    pkt[0] = hdr;
    std::memcpy(pkt + 1, body + offset, chunk);
    emit_packet(pkt, 1 + chunk);
    emitted++;
    offset += chunk;
  }

  return emitted;
}

/// Pre-allocated fixed-capacity circular queue of outgoing BLE-MIDI 1.0 packets.
///
/// Supports atomic all-or-nothing SysEx fragment enqueuing and automatic coalescing of back-to-back
/// short MIDI messages into a single BLE-MIDI notification packet (up to `max_payload`) when they
/// share the same upper-6-bit timestamp header. Allocated once at setup(); zero hot-path allocation.
class BleMidiTxQueue {
 public:
  static constexpr size_t RECORD_HEADER_SIZE = 3;  // uint16_t len (LE) + uint8_t flags
  static constexpr uint8_t FLAG_COALESCABLE = 0x01;

  void init(size_t capacity_bytes);
  void clear();

  size_t capacity() const { return this->capacity_; }
  size_t used_bytes() const { return this->used_; }
  size_t free_bytes() const { return this->capacity_ - this->used_; }
  size_t packet_count() const { return this->packet_count_; }
  bool empty() const { return this->packet_count_ == 0; }

  /// Encode and enqueue `msg` for transmission with payload limit `max_payload`.
  /// Returns false without modifying the queue if the message does not fit or is invalid.
  bool enqueue(const midi::MidiMessage &msg, uint16_t timestamp_ms, size_t max_payload);

  /// Copy the front queued BLE-MIDI packet into `out` (up to `out_capacity`) and return its length.
  /// Returns 0 if empty or if `out_capacity` is smaller than the front packet.
  size_t peek(uint8_t *out, size_t out_capacity) const;

  /// Discard the front queued packet.
  void pop();

 protected:
  bool push_packet_(const uint8_t *packet, size_t length, bool coalescable);
  void write_ring_(size_t pos, const uint8_t *data, size_t length);
  void read_ring_(size_t pos, uint8_t *out, size_t length) const;
  size_t advance_(size_t pos, size_t n) const {
    pos += n;
    if (pos >= this->capacity_)
      pos -= this->capacity_;
    return pos;
  }

  std::unique_ptr<uint8_t[]> buf_;
  size_t capacity_{0};
  size_t head_{0};
  size_t tail_{0};
  size_t used_{0};
  size_t packet_count_{0};
  // Metadata for the most recently pushed packet to allow in-place short-message coalescing.
  size_t last_record_pos_{0};
  uint16_t last_record_len_{0};
  uint8_t last_record_header_{0};
  bool last_record_coalescable_{false};
};

}  // namespace esphome::midi_ble

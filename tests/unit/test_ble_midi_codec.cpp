#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "ble_midi_codec.h"
#include "esphome/components/midi/midi_parser.h"

namespace {

using namespace esphome::midi;
using namespace esphome::midi_ble;

int g_failed = 0;
int g_passed = 0;

#define CHECK(cond)                                                              \
  do {                                                                           \
    if (!(cond)) {                                                               \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
      g_failed++;                                                                \
      return;                                                                    \
    }                                                                            \
  } while (0)

struct RecordedMessage {
  uint8_t status{0};
  uint8_t data1{0};
  uint8_t data2{0};
  bool sysex_truncated{false};
  std::vector<uint8_t> sysex;
};

class RecordingListener : public MidiParserListener {
 public:
  void on_midi_message(const MidiMessage &msg) override {
    RecordedMessage rec;
    rec.status = msg.status;
    rec.data1 = msg.data1;
    rec.data2 = msg.data2;
    rec.sysex_truncated = msg.sysex_truncated;
    if (msg.is_sysex() && msg.sysex_data != nullptr) {
      rec.sysex.assign(msg.sysex_data, msg.sysex_data + msg.sysex_length);
    }
    this->messages.push_back(std::move(rec));
  }
  std::vector<RecordedMessage> messages;
};

MidiParser make_parser(RecordingListener &listener, uint8_t *buf, size_t len) {
  MidiParser p(&listener);
  p.set_sysex_buffer(buf, len);
  return p;
}

void test_timestamp_and_mtu_helpers() {
  CHECK(ble_midi_header_byte(0) == 0x80);
  CHECK(ble_midi_timestamp_byte(0) == 0x80);
  CHECK(ble_midi_header_byte(127) == 0x80);
  CHECK(ble_midi_timestamp_byte(127) == 0xFF);
  CHECK(ble_midi_header_byte(128) == 0x81);
  CHECK(ble_midi_timestamp_byte(128) == 0x80);
  CHECK(ble_midi_header_byte(0x1FFF) == 0xBF);
  CHECK(ble_midi_timestamp_byte(0x1FFF) == 0xFF);
  // 13-bit wraparound
  CHECK(ble_midi_header_byte(0x2000) == 0x80);
  CHECK(ble_midi_timestamp_byte(0x2000) == 0x80);

  CHECK(ble_midi_usable_payload(0) == 20);
  CHECK(ble_midi_usable_payload(23) == 20);
  CHECK(ble_midi_usable_payload(247) == 244);
  CHECK(ble_midi_usable_payload(515) == 512);
  CHECK(ble_midi_usable_payload(517) == 512);
  g_passed++;
}

void test_decode_short_and_running_status() {
  uint8_t sysex_buf[128];
  RecordingListener listener;
  auto parser = make_parser(listener, sysex_buf, sizeof(sysex_buf));
  BleMidiDecoder dec;

  // Single Note On: [hdr, ts, 90, 3C, 64]
  const uint8_t pkt1[] = {0x80, 0x81, 0x90, 0x3C, 0x64};
  CHECK(dec.decode_packet(pkt1, sizeof(pkt1), [&](const uint8_t *d, size_t n) { parser.feed(d, n); }));
  CHECK(listener.messages.size() == 1);
  CHECK(listener.messages[0].status == 0x90);
  CHECK(listener.messages[0].data1 == 0x3C);
  CHECK(listener.messages[0].data2 == 0x64);

  // Multiple messages + running status WITH timestamp + running status WITHOUT timestamp + 1-byte realtime
  const uint8_t pkt2[] = {
      0x80, 0x82, 0x90, 0x3C, 0x64,  // Note On 60
      0x83, 0x3E, 0x65,              // Running status Note On 62 with timestamp
      0x40, 0x66,                    // Running status Note On 64 without timestamp
      0x84, 0xF8,                    // Realtime Clock
      0x85, 0xC0, 0x2A,              // Program Change 42
      0x86, 0xF6,                    // Tune Request (1-byte system common)
  };
  CHECK(dec.decode_packet(pkt2, sizeof(pkt2), [&](const uint8_t *d, size_t n) { parser.feed(d, n); }));
  CHECK(listener.messages.size() == 7);
  CHECK(listener.messages[1].status == 0x90 && listener.messages[1].data1 == 0x3C && listener.messages[1].data2 == 0x64);
  CHECK(listener.messages[2].status == 0x90 && listener.messages[2].data1 == 0x3E && listener.messages[2].data2 == 0x65);
  CHECK(listener.messages[3].status == 0x90 && listener.messages[3].data1 == 0x40 && listener.messages[3].data2 == 0x66);
  CHECK(listener.messages[4].status == 0xF8);
  CHECK(listener.messages[5].status == 0xC0 && listener.messages[5].data1 == 0x2A);
  CHECK(listener.messages[6].status == 0xF6);
  CHECK(dec.malformed_packets() == 0);
  CHECK(parser.stats().errors() == 0);
  g_passed++;
}

void test_decode_sysex_and_interleaved_realtime() {
  uint8_t sysex_buf[128];
  RecordingListener listener;
  auto parser = make_parser(listener, sysex_buf, sizeof(sysex_buf));
  BleMidiDecoder dec;

  // Empty SysEx: [hdr, ts, F0, ts, F7]
  const uint8_t empty_pkt[] = {0x80, 0x80, 0xF0, 0x80, 0xF7};
  CHECK(dec.decode_packet(empty_pkt, sizeof(empty_pkt), [&](const uint8_t *d, size_t n) { parser.feed(d, n); }));
  CHECK(!dec.in_sysex());
  CHECK(listener.messages.size() == 1);
  CHECK(listener.messages[0].sysex == (std::vector<uint8_t>{0xF0, 0xF7}));

  // Multi-packet SysEx with mid-SysEx interleaved Clock (0xF8) and a final [hdr, ts, F7] packet
  const uint8_t p1[] = {0x81, 0x80, 0xF0, 0x7D, 0x01, 0x02};
  const uint8_t p2[] = {0x81, 0x03, 0x82, 0xF8, 0x04, 0x05};  // continuation + realtime Clock + more data
  const uint8_t p3[] = {0x81, 0x85, 0xF7};                    // final packet with only [hdr, ts, F7]
  CHECK(dec.decode_packet(p1, sizeof(p1), [&](const uint8_t *d, size_t n) { parser.feed(d, n); }));
  CHECK(dec.in_sysex());
  CHECK(dec.decode_packet(p2, sizeof(p2), [&](const uint8_t *d, size_t n) { parser.feed(d, n); }));
  CHECK(dec.in_sysex());
  CHECK(dec.decode_packet(p3, sizeof(p3), [&](const uint8_t *d, size_t n) { parser.feed(d, n); }));
  CHECK(!dec.in_sysex());

  CHECK(listener.messages.size() == 3);
  CHECK(listener.messages[1].status == 0xF8);
  CHECK(listener.messages[2].sysex == (std::vector<uint8_t>{0xF0, 0x7D, 0x01, 0x02, 0x03, 0x04, 0x05, 0xF7}));
  CHECK(dec.malformed_packets() == 0);
  CHECK(parser.stats().errors() == 0);
  g_passed++;
}

void test_decode_malformed_and_orphaned_continuation() {
  uint8_t sysex_buf[64];
  RecordingListener listener;
  auto parser = make_parser(listener, sysex_buf, sizeof(sysex_buf));
  BleMidiDecoder dec;

  // Establish running status in MidiParser via a valid Note On
  const uint8_t valid[] = {0x80, 0x80, 0x90, 0x3C, 0x64};
  CHECK(dec.decode_packet(valid, sizeof(valid), [&](const uint8_t *d, size_t n) { parser.feed(d, n); }));
  CHECK(listener.messages.size() == 1);

  // Too short (< 2 bytes)
  const uint8_t short_pkt[] = {0x80};
  CHECK(!dec.decode_packet(short_pkt, sizeof(short_pkt), [&](const uint8_t *d, size_t n) { parser.feed(d, n); }));
  // Bad header (bit 7 clear)
  const uint8_t bad_hdr[] = {0x00, 0x80, 0x90, 0x3C, 0x64};
  CHECK(!dec.decode_packet(bad_hdr, sizeof(bad_hdr), [&](const uint8_t *d, size_t n) { parser.feed(d, n); }));
  // Orphaned SysEx continuation (byte 1 has bit 7 clear while !in_sysex_) -> must NOT trigger phantom running status!
  const uint8_t orphan[] = {0x80, 0x01, 0x02, 0x81, 0xF7};
  CHECK(!dec.decode_packet(orphan, sizeof(orphan), [&](const uint8_t *d, size_t n) { parser.feed(d, n); }));

  CHECK(dec.malformed_packets() == 3);
  CHECK(listener.messages.size() == 1);
  g_passed++;
}

void test_encode_and_roundtrip_all_types() {
  const MidiMessage cases[] = {
      MidiMessage::note_on(1, 60, 100),
      MidiMessage::note_off(16, 60, 64),
      MidiMessage::control_change(3, 7, 127),
      MidiMessage::program_change(2, 42),
      MidiMessage::channel_pressure(5, 88),
      MidiMessage::poly_pressure(4, 61, 77),
      MidiMessage::pitch_bend(1, -8192),
      MidiMessage::pitch_bend(1, 0),
      MidiMessage::pitch_bend(1, 8191),
      MidiMessage::realtime(MidiType::Clock),
      MidiMessage::realtime(MidiType::Start),
      MidiMessage::tune_request(),
      MidiMessage::song_select(9),
      MidiMessage::song_position(1234),
  };

  uint8_t sysex_buf[64];
  RecordingListener listener;
  auto parser = make_parser(listener, sysex_buf, sizeof(sysex_buf));
  BleMidiDecoder dec;

  for (const auto &msg : cases) {
    CHECK(ble_midi_packet_count(msg, 20) == 1);
    std::vector<std::vector<uint8_t>> pkts;
    size_t count = ble_midi_encode_each(msg, 0x1234, 20, [&](const uint8_t *p, size_t n) {
      pkts.emplace_back(p, p + n);
    });
    CHECK(count == 1);
    CHECK(pkts[0][0] == ble_midi_header_byte(0x1234));
    CHECK(pkts[0][1] == ble_midi_timestamp_byte(0x1234));
    CHECK(dec.decode_packet(pkts[0].data(), pkts[0].size(), [&](const uint8_t *d, size_t n) { parser.feed(d, n); }));
  }

  CHECK(listener.messages.size() == sizeof(cases) / sizeof(cases[0]));
  for (size_t i = 0; i < listener.messages.size(); i++) {
    CHECK(listener.messages[i].status == cases[i].status);
    CHECK(listener.messages[i].data1 == cases[i].data1);
    CHECK(listener.messages[i].data2 == cases[i].data2);
  }
  CHECK(parser.stats().errors() == 0);
  g_passed++;
}

void test_encode_sysex_boundaries_and_fragmentation() {
  // Test every SysEx length across boundaries at minimum MTU (max_payload = 20) and large MTU (244):
  // lengths 2 (empty F0 F7), 3, 16, 17 (exact 1 pkt at 20B), 18 (2 pkts: 19B + 3B),
  // 19 (2 pkts: 20B + 3B), 36 (2 pkts: 20B + 20B), 37 (3 pkts: 20B + 19B + 3B), 128, 300.
  const size_t lengths[] = {2, 3, 8, 16, 17, 18, 19, 20, 35, 36, 37, 38, 128, 250, 300};
  const size_t mtus[] = {20, 23, 64, 244};

  uint8_t sysex_buf[512];
  for (size_t max_payload : mtus) {
    for (size_t len : lengths) {
      std::vector<uint8_t> raw(len);
      raw[0] = 0xF0;
      for (size_t i = 1; i + 1 < len; i++)
        raw[i] = static_cast<uint8_t>((i * 7) & 0x7F);
      raw[len - 1] = 0xF7;

      const MidiMessage msg = MidiMessage::sysex(raw.data(), raw.size());
      CHECK(msg.is_valid());
      const size_t expected_pkts = ble_midi_packet_count(msg, max_payload);
      CHECK(expected_pkts >= 1);

      std::vector<std::vector<uint8_t>> pkts;
      const size_t actual_pkts = ble_midi_encode_each(msg, 500, max_payload, [&](const uint8_t *p, size_t n) {
        CHECK(n >= 3);
        CHECK(n <= max_payload);
        CHECK((p[0] & 0x80) != 0);
        pkts.emplace_back(p, p + n);
      });
      CHECK(actual_pkts == expected_pkts);

      // Verify exact round-trip decode
      RecordingListener listener;
      auto parser = make_parser(listener, sysex_buf, sizeof(sysex_buf));
      BleMidiDecoder dec;
      for (const auto &p : pkts) {
        CHECK(dec.decode_packet(p.data(), p.size(), [&](const uint8_t *d, size_t n) { parser.feed(d, n); }));
      }
      CHECK(!dec.in_sysex());
      CHECK(dec.malformed_packets() == 0);
      CHECK(parser.stats().errors() == 0);
      CHECK(listener.messages.size() == 1);
      CHECK(!listener.messages[0].sysex_truncated);
      CHECK(listener.messages[0].sysex == raw);
    }
  }
  g_passed++;
}

void test_tx_queue_coalescing_and_wraparound() {
  BleMidiTxQueue q;
  q.init(128);
  CHECK(q.empty());

  // 3 short messages with the same upper timestamp (0..127 -> header 0x80) coalesce into ONE packet!
  // Pkt: [80, 81, 90, 3C, 64, 82, 90, 3E, 65, 83, 80, 3C, 00] = 13 bytes <= 20
  CHECK(q.enqueue(MidiMessage::note_on(1, 60, 100), 1, 20));
  CHECK(q.enqueue(MidiMessage::note_on(1, 62, 101), 2, 20));
  CHECK(q.enqueue(MidiMessage::note_off(1, 60, 0), 3, 20));
  CHECK(q.packet_count() == 1);

  // Next short message with a DIFFERENT upper timestamp (128 -> header 0x81) starts a 2nd packet
  CHECK(q.enqueue(MidiMessage::control_change(1, 7, 99), 128, 20));
  CHECK(q.packet_count() == 2);

  // Next short message that would overflow max_payload=20 starts a new packet instead of overflowing
  for (int i = 0; i < 6; i++) {
    CHECK(q.enqueue(MidiMessage::note_on(1, 50 + i, 80), static_cast<uint16_t>(130 + i), 20));
  }

  // Decode every queued packet and verify all 10 messages arrive in exact order
  uint8_t sysex_buf[64];
  RecordingListener listener;
  auto parser = make_parser(listener, sysex_buf, sizeof(sysex_buf));
  BleMidiDecoder dec;
  uint8_t out[64];
  while (!q.empty()) {
    size_t len = q.peek(out, sizeof(out));
    CHECK(len > 0 && len <= 20);
    q.pop();
    CHECK(dec.decode_packet(out, len, [&](const uint8_t *d, size_t n) { parser.feed(d, n); }));
  }
  CHECK(listener.messages.size() == 10);
  CHECK(listener.messages[0].data1 == 60 && listener.messages[0].data2 == 100);
  CHECK(listener.messages[1].data1 == 62 && listener.messages[1].data2 == 101);
  CHECK(listener.messages[2].status == 0x80 && listener.messages[2].data1 == 60);
  CHECK(listener.messages[3].status == 0xB0 && listener.messages[3].data1 == 7 && listener.messages[3].data2 == 99);
  for (int i = 0; i < 6; i++) {
    CHECK(listener.messages[4 + i].status == 0x90 && listener.messages[4 + i].data1 == 50 + i);
  }

  // Stress ring wraparound + atomic SysEx rejection when full
  q.clear();
  std::vector<uint8_t> big(80);
  big[0] = 0xF0;
  for (size_t i = 1; i < 79; i++)
    big[i] = static_cast<uint8_t>(i & 0x7F);
  big[79] = 0xF7;
  const MidiMessage big_msg = MidiMessage::sysex(big.data(), big.size());

  // 80B SysEx at max_payload=20 needs 5 packets (~100B with headers), fits cleanly in 128B queue
  for (int iter = 0; iter < 12; iter++) {
    CHECK(q.enqueue(MidiMessage::note_on(1, 60, 100), static_cast<uint16_t>(iter), 20));
    CHECK(q.enqueue(big_msg, static_cast<uint16_t>(iter), 20));
    // A second 80B SysEx must fail ATOMICALLY without leaving partial fragments!
    const size_t before_pkts = q.packet_count();
    const size_t before_used = q.used_bytes();
    CHECK(!q.enqueue(big_msg, static_cast<uint16_t>(iter), 20));
    CHECK(q.packet_count() == before_pkts);
    CHECK(q.used_bytes() == before_used);

    // Drain and verify intact decode
    RecordingListener sub_listener;
    uint8_t sub_buf[128];
    auto sub_parser = make_parser(sub_listener, sub_buf, sizeof(sub_buf));
    BleMidiDecoder sub_dec;
    while (!q.empty()) {
      size_t len = q.peek(out, sizeof(out));
      CHECK(len > 0 && len <= 20);
      q.pop();
      CHECK(sub_dec.decode_packet(out, len, [&](const uint8_t *d, size_t n) { sub_parser.feed(d, n); }));
    }
    CHECK(sub_listener.messages.size() == 2);
    CHECK(sub_listener.messages[0].status == 0x90);
    CHECK(sub_listener.messages[1].sysex == big);
  }

  g_passed++;
}

}  // namespace

int main() {
  test_timestamp_and_mtu_helpers();
  test_decode_short_and_running_status();
  test_decode_sysex_and_interleaved_realtime();
  test_decode_malformed_and_orphaned_continuation();
  test_encode_and_roundtrip_all_types();
  test_encode_sysex_boundaries_and_fragmentation();
  test_tx_queue_coalescing_and_wraparound();

  std::printf("BLE-MIDI codec tests: %d passed, %d failed\n", g_passed, g_failed);
  return g_failed == 0 ? 0 : 1;
}

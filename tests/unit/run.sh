#!/usr/bin/env bash
set -euo pipefail

DIR="$(cd "$(dirname "$0")" && pwd)"
BLE_SRC="$DIR/../../components/midi_ble"
MIDI_SRC="${ESPHOME_MIDI_SRC:-$DIR/../../../esphome-midi/components/midi}"
BUILD="$DIR/build"
INC="$BUILD/inc"

mkdir -p "$INC/esphome/components"
ln -sfn "$MIDI_SRC" "$INC/esphome/components/midi"

CXX="${CXX:-c++}"
FLAGS=(-std=gnu++20 -Wall -Wextra -Werror -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer)

echo "== BLE-MIDI codec & TX queue tests (host compiler)"
"$CXX" "${FLAGS[@]}" -I"$BLE_SRC" -I"$INC" \
  "$DIR/test_ble_midi_codec.cpp" \
  "$BLE_SRC/ble_midi_codec.cpp" \
  "$MIDI_SRC/midi_parser.cpp" \
  -o "$BUILD/test_ble_midi_codec"
"$BUILD/test_ble_midi_codec"

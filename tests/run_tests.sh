#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
build_dir="$(mktemp -d)"
trap 'rm -rf "$build_dir"' EXIT
cxx="${CXX:-g++}"
python="${PYTHON:-python3}"

cmp Nano_IR2110_TX/LinkV2.h ESP32_Acoustic_RX/LinkV2.h
cmp Nano_IR2110_TX/ImageLink.h ESP32_Acoustic_RX/ImageLink.h

flags=(-O2 -std=c++17 -Wall -Wextra -Werror -UNDEBUG -Itests/mocks)
for test in leds oled range_adc combine weak image core sync reliability; do
    "$cxx" "${flags[@]}" "tests/test_$test.cpp" -o "$build_dir/$test"
    "$build_dir/$test"
done

"$cxx" "${flags[@]}" -D__AVR_ATmega328P__ -DF_CPU=16000000UL \
    -Dsetup=txSetup -Dloop=txLoop -INano_IR2110_TX -x c++ -c \
    Nano_IR2110_TX/Nano_IR2110_TX.ino -o "$build_dir/tx.o"
"$cxx" "${flags[@]}" tests/test_nano.cpp "$build_dir/tx.o" -o "$build_dir/nano"
"$build_dir/nano"

rx_flags=(-DCONFIG_IDF_TARGET_ESP32 -IESP32_Acoustic_RX -x c++ -c)
"$cxx" "${flags[@]}" "${rx_flags[@]}" -DLINK_OLED_ENABLED=0 \
    ESP32_Acoustic_RX/ESP32_Acoustic_RX.ino -o "$build_dir/rx.o"
"$cxx" "${flags[@]}" tests/test_rx.cpp "$build_dir/rx.o" -o "$build_dir/rx"
"$build_dir/rx"
"$cxx" "${flags[@]}" "${rx_flags[@]}" \
    ESP32_Acoustic_RX/ESP32_Acoustic_RX.ino -o "$build_dir/oled-rx.o"

"$python" tests/fast_vectors.py "$build_dir/vectors"
"$cxx" "${flags[@]}" tests/test_fast.cpp -lz -o "$build_dir/fast"
"$build_dir/fast" "$build_dir/vectors"
"$cxx" "${flags[@]}" tests/test_color.cpp -o "$build_dir/color"
"$build_dir/color" "$build_dir/vectors"

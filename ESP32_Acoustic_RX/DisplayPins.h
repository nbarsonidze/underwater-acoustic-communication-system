#pragma once

namespace DisplayPins {
// SCK is often labeled CLK/SCL, and MOSI may be SDA/DIN on the SPI module.
constexpr int sck=18, mosi=5, cs=19, dc=21, rst=4, backlight=-1;
constexpr bool backlightActiveHigh=true;
constexpr unsigned rotation=0;
constexpr unsigned spiHz=40000000;
constexpr bool configured=sck>=0 && mosi>=0 && cs>=0 && dc>=0;
static_assert(sck!=34 && mosi!=34 && cs!=34 && dc!=34 && rst!=34 && backlight!=34,
              "GPIO34 is reserved for acoustic ADC input.");
}

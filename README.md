# Underwater Acoustic Communication System

Send photos, text, and display commands through water. The Windows app sends
data over USB to an Arduino Nano. The Nano transmits it as sound, and an ESP32
receives it and updates the round display.

## Set up the boards

Keep the transmitter's bridge supply off while uploading.

1. In Arduino IDE, upload `Nano_IR2110_TX/Nano_IR2110_TX.ino` to a classic
   16 MHz Arduino Nano (ATmega328P). Select **Old Bootloader** if your Nano needs it.
2. Install **esp32 by Espressif Systems** 3.x in Boards Manager. The Espressif
   guide explains how to add it. [ESP32 installation guide](https://docs.espressif.com/projects/arduino-esp32/en/latest/installing.html#installing-using-arduino-ide)
3. Install **Adafruit GC9A01A** and its dependencies in Library Manager. Connect
   the receiver using the [display pin assignments](ESP32_Acoustic_RX/DisplayPins.h)
   and [LED ring pin assignments](ESP32_Acoustic_RX/ReceiveLeds.h).
4. Upload `ESP32_Acoustic_RX/ESP32_Acoustic_RX.ino` to an original **ESP32 Dev Module**.
   The receiver uses GPIO34 for the amplifier input.

## Run on Windows

Install Python 3.12 with Tkinter. Open PowerShell in this folder and run these commands.

```powershell
py -3.12 -m venv .venv
.\.venv\Scripts\python.exe -m pip install -r desktop/requirements.txt
.\.venv\Scripts\python.exe desktop/app.py
```

Select the Nano's COM port under **Transmitter** and click **Connect**. The
**Receiver** port is optional and gives you reception and display status.
Choose a photo, type a message, or select an effect in **Library**, then click
the send button. You can preview photos with both boards disconnected.

Upload the current ESP32 receiver firmware to use Reed–Solomon repair
for photos over 4-PPM. With **Repair packets** enabled in the preset, these
packets protect the photo and its header, even with a battery-powered receiver
running without USB. **Send photo** transmits the artwork every time. The ESP32
assembles it in RAM, draws it on the LCD and releases the image buffer.
Use **Photo → Quick** with **4-PPM 250** for shorter photo transfers, or
**4-PPM 125** when the link needs more timing margin. The **Library** contains
built-in effects.
The app uses the previous packet format with v2.6 Range or an older receiver
connected over USB.

If a photo fails, read the reason on the round LCD. **Missing chunks** or
**Missing header** means the ESP32 received only part of the transfer. Connect
both boards and use **Setup → Repair transfer** to resend the missing parts. **Checksum failed** means the
assembled bytes failed verification. **Power dipped**, **Watchdog reset**, or
**Firmware crashed** under the startup title is the ESP32's reported reset
reason. With only the Nano connected, the receiver needs at least one decoded
photo frame to recognize an attempted transfer.

To try a faster link, upload the current sketches to both boards and restart
the desktop app. Select **4-PPM 625** or **4-PPM 800** in the preset menu.
The numbers are raw bit rates. Use the same short message and transducer
positions for both trials and check for receiver verification.

With both USB ports connected, the app can ask the ESP32 which chunks are
still missing and make up to two repair passes for the new photo format.
**4-PPM 250** repairs stay at 250 bit/s. Faster presets repair at 125 bit/s.
The session log records the repair rate and display confirmation. With the
Nano alone connected, the receiver uses the repair packets it received over
the water and the LCD shows the result.

For a measured transmitter clock offset, the receiver accepts
`ppm clock N` over USB while idle. Set N to the measured symbol-period error
in parts per million. The setting survives a restart and applies to 4-PPM
125 and 250. Use `ppm clock 0` to restore automatic timing when pairing
with a different Nano.

The acoustic link is unencrypted. The app saves settings in
`%LOCALAPPDATA%\Underwater Acoustic Communication System`. Session logging is optional.

## Play Hangman

Upload the current ESP32 receiver sketch, then open **Hangman** in the desktop
app. Type a secret word of 1–12 letters (A–Z) and click **Start Hangman**.
The round screen shows one dash per letter. Click or type a letter in the
Hangman tab to guess. Each miss adds one part to the stickman. The sixth miss
reveals the word.

Use **Resend board** if the display misses a turn. Receiver USB is optional
and lets the app confirm that the board was drawn. For shorter turns, use a
4-PPM preset. The existing Nano firmware can transmit the game.

## Build the Windows executable

```powershell
.\.venv\Scripts\python.exe -m pip install pyinstaller==6.22.2
.\.venv\Scripts\python.exe -m PyInstaller --windowed --onefile --name UnderwaterAcousticCommunicationSystem --add-data "desktop/effects.bin:." desktop/app.py
```

Open `dist/UnderwaterAcousticCommunicationSystem.exe` after the build finishes.

## Run the checks

- Run `.\.venv\Scripts\python.exe tests/test_desktop.py` to check the desktop app.
- Run `bash tests/run_tests.sh` to check the firmware and protocol. Install the
  Python dependencies, a C++17 compiler, and the zlib development package in
  your Bash environment first.

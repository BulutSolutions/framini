# Third-party notices

The [MIT license](LICENSE) applies to original Framini code. Third-party software and font assets retain their own licenses. Source dependencies and versions are listed in [platformio.ini](platformio.ini).

## Fonts and assets

- Cinema Display is a renamed bitmap subset derived from Lora at weight 600. Copyright 2011 The Lora Project Authors. Lora is a Reserved Font Name. See [SIL OFL 1.1](licenses/cinema-display.txt) and the [generator](tools/gen_cinema_font.py).
- [Exo 2](licenses/font-exo2.txt), [Bruno Ace SC](licenses/font-brunoacesc.txt) and [Audiowide](licenses/font-audiowide.txt) provide subsets for controls and display text under the SIL OFL.
- Material Symbols Outlined from Google are rasterized for the display. See [Apache 2.0](licenses/material-symbols.txt).
- The [zone table](src/hande_tz_db.h) contains rules derived from the public-domain IANA time zone database.
- The QR generator is by Project Nayuki under the [MIT license](licenses/qrcodegen.txt).

## Build dependencies

| Component | License or notices |
| --- | --- |
| Arduino core for ESP32 | [LGPL](licenses/arduino-esp32.txt) |
| ESP-IDF and Espressif Wi-Fi | [ESP-IDF](licenses/esp-idf-apache.txt), [Wi-Fi](licenses/esp32-wifi-lib.txt) |
| LVGL 9.5.0 | [MIT](licenses/lvgl.txt) |
| ArduinoJson 7.4.3 | [MIT](licenses/arduinojson.txt) |
| Arduino GFX 1.4.9 | [BSD](licenses/arduino_gfx.txt) |
| SensorLib 0.3.3 and XPowersLib 0.2.9 | [SensorLib](licenses/sensorlib.txt), [XPowersLib](licenses/xpowerslib.txt) |
| LVGL fonts and rendering | [Montserrat](licenses/font-montserrat.txt), [Font Awesome](licenses/font-awesome.txt), [QR Code generator](licenses/qrcodegen.txt) |
| Runtime and networking | [FreeRTOS](licenses/freertos.txt), [lwIP](licenses/lwip.txt), [Mbed TLS](licenses/mbedtls.txt), [wpa_supplicant](licenses/wpa_supplicant.txt), [Newlib](licenses/newlib.txt), [TLSF](licenses/tlsf.txt), [Xtensa](licenses/xtensa.txt) |
| JPEG decoding | [ESP32_JPEG](licenses/esp32_jpeg.txt) |
| Adafruit | [GFX](licenses/adafruit-gfx.txt), [BusIO](licenses/adafruit-busio.txt) |

The firmware build links libraries from the installed framework and PlatformIO dependencies. The source folder does not include compiled firmware or a toolchain.

## Demo photography

The emulator screenshots show sample landscapes from [Unsplash](https://unsplash.com/) under the [Unsplash License](https://unsplash.com/license). The labels below are sample media titles in Framini. The photographs appear only within the documentation screenshots and are excluded from the MIT license. The firmware contains no demo photo library.

- [Alpine Lake](https://images.unsplash.com/photo-1470770841072-f978cf4d019e)
- [Amber Road](https://images.unsplash.com/photo-1500530855697-b586d89ba3ee)
- [Cloud Forest](https://images.unsplash.com/photo-1470071459604-3b5ec3a7fe05)
- [Daybreak](https://images.unsplash.com/photo-1470252649378-9c29740c9fa8)
- [Evergreen](https://images.unsplash.com/photo-1497250681960-ef046c08a56e)

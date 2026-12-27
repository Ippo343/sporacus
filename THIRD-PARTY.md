# Third-party software

Sporacus' own code is under the [MIT license](LICENSE). The firmware also contains these libraries, unmodified:

| Library | Version | License |
|---|---|---|
| [AsyncTCP](https://github.com/ESP32Async/AsyncTCP) | 3.6.1 | [LGPL-3.0-or-later](licenses/LGPL-3.0.txt), which builds on [GPL-3.0](licenses/GPL-3.0.txt) |
| [ESPAsyncWebServer](https://github.com/ESP32Async/ESPAsyncWebServer) | 3.12.1 | as above |
| [Arduino core for ESP32](https://github.com/espressif/arduino-esp32) | 3.3.12 | [LGPL-2.1-or-later](licenses/LGPL-2.1.txt) |
| [ESP-IDF](https://github.com/espressif/esp-idf) | 5.5.5 | [Apache-2.0](licenses/Apache-2.0.txt); its own components are listed in [its copyright notice](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32s3/COPYRIGHT.html) |

To use a changed version of a library, change `lib_deps` or `platform_packages` in [`platformio.ini`](platformio.ini) and
build the firmware again. The whole source is in this repository.

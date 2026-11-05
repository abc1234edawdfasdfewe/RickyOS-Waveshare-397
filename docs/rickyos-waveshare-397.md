# RickyOS on Waveshare ePaper 3.97 (local experimental port)

This target enables the RickyOS product UI and app profile on the existing
Waveshare ESP32-S3-ePaper-3.97 hardware profile: SSD1677 800×480, 16 MiB Flash,
8 MiB PSRAM, SDMMC, PMIC, RTC and physical controls. The default reading canvas
is 480×800 portrait. It is not an image for a standalone 3.97-inch panel or
another ESP32 board. See the [hardware contract](engineering/waveshare-epaper-397.md).

The local `1.1.10-dev` target also enables foreground MP3 playback and manual
XiaoZhi official-service voice chat. See [setup, controls and validation](rickyos-media.md).

## Build

```sh
git submodule update --init --recursive
python3 -m venv .venv
. .venv/bin/activate
python -m pip install pioarduino==6.2.0
python scripts/patch_pioarduino_cache.py --prepare-platform
pio run -e rickyos_waveshare_epaper_397
```

The output is `.pio/build/rickyos_waveshare_epaper_397/firmware.bin`.
Keep the matching ELF and boot/partition artifacts with the build. The app
contains the `waveshare_epaper_397` board tag; a Read Pico image is incompatible.
Use an explicit `-e` target: the repository default remains the upstream C3.
This build does not authorize flashing a connected device or publishing a release.

The product target extends `waveshare_epaper_397_hardware` (platformio.ini:777),
reusing the product app/language profiles from `rickyos_readpico` (:1106), while
retaining Waveshare's prebuilt `dio_opi` TinyUSB/PSRAM configuration. It applies
the common verified-TLS patch and the mounted-volume accessor patch required by
the product's sliced free-space scan. That accessor does not change SD wiring,
backend or bus settings. It does not apply Read Pico's EPDiy or PMU key patches,
high-DPI UI profile, or custom core configuration. The SDK pin and
partition layout are unchanged. USB descriptors retain the upstream Waveshare
names. This target is not added to CrossMux or RickyOS release catalogs.
The EPUB image predecode branch also gates the native 16-level helper on
Read Pico, so Waveshare keeps its existing image/cache and panel refresh paths.

## Controls and updates

The existing Waveshare input adapter maps short up/down rocker gestures to
Left/Right, long gestures to Up/Down, center click to Confirm, center double
click to Back, and BOOT to Back. Center click waits for the existing 300 ms
double-click window. The home tabs support Left/Right and Confirm; Back returns
to tab focus. Power uses the product short-press standby / two-second shutdown
model. Physical operation, wake and USB-powered shutdown still need acceptance.

On physical-button product devices, the library's focus ring includes the visible
More control. Confirm opens All/Reading/Unread, six sort choices and refresh;
the menu remains reachable with an empty library or an empty filter. Book
long-press actions are retained. Settings → System → Profile provides a
focusable route to nickname/avatar/home-phrase editing. Touch devices retain
their direct filter controls, original More menu and Profile card.

The local product's update screen returns "no update" without Wi-Fi selection,
time synchronization or a manifest request. The updater independently returns
`NO_UPDATE` after clearing any previous offer. The official manifest is specific
to Read Pico. Existing Read Pico and ordinary CrossMux Waveshare OTA paths are
unchanged. Manual image updates retain the existing board-tag checks; they are
not a replacement for device backup and partition checks before first install.

## Validation and limitations

Run the product, OTA and TLS host regressions:

```sh
python -m unittest discover -s scripts/tests -p 'test_rickyos*.py' -v
python test/rickyos_ota/test_tls_patch.py
cmake -S test/rickyos_ota -B build/waveshare-ota
cmake --build build/waveshare-ota
ctest --test-dir build/waveshare-ota --output-on-failure
```

macOS may need `-DOPENSSL_ROOT_DIR=/opt/homebrew/opt/openssl@3` for CMake.
Compilation and host tests do not establish physical hardware acceptance.
Validate first boot, PSRAM/SD/PMIC/RTC logs, full/partial/grayscale refresh,
portrait/landscape layouts, all button gestures, reading/progress persistence,
Wi-Fi, USB SD access, and power-off/wake on the actual board.

The HAL does not currently enable standby light sleep on Waveshare; branded
standby continues the polling loop. Measure battery current before making
runtime claims. The calendar's physical rotation also needs confirmation.
Keep the existing PMIC identification gate (I²C 0x34, register 0x03 = 0x4A):
[Waveshare's own example uses the same gate](https://github.com/waveshareteam/ESP32-S3-ePaper-3.97/blob/9b12d40731a80213b927ee8a421cae4082952819/ESP-IDF/08_ESP32-S3_e-Paper-3.97/components/axpPower/src/XPowersAXP2101.tpp#L3019).
TG28-marked board revisions need real-device confirmation before altering power
register access. Audio retains the upstream physical-button feedback scope;
this port does not add voice AI, microphone, IMU or environmental-sensor apps.

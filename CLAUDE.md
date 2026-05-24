# Skopje Dashboard — hardware wiring

ESP32 dev module driving two displays. Always reference this before suggesting code changes that touch pin numbers, SPI/I2C config, or display libraries.

## TFT (primary) — 1.8" ST7735 128×160, SPI

| TFT pin | ESP32 GPIO |
|---|---|
| GND | GND |
| VCC | 3.3 V |
| SCK | 18 |
| SDA (MOSI) | 23 |
| RES (RST) | 4 |
| DC | 2 |
| CS | 5 |
| BL | 3.3 V |

Driver: TFT_eSPI. Pin config lives in `libraries/TFT_eSPI/User_Setup.h` and matches the table above.

**SPI clock: 27 MHz** (`SPI_FREQUENCY` in `User_Setup.h`). Works at this speed when the TFT is plugged directly into the ESP32 with short jumpers.

**Known failure:** with long extender wires through a breadboard, even 10 MHz produced a white screen. If the user adds extenders again and the screen goes white, lower `SPI_FREQUENCY` (try 10 MHz, then 4 MHz) — but the underlying fix is signal integrity, not the clock setting.

## OLED (secondary) — SSD1306 128×64, I2C

| OLED pin | ESP32 GPIO |
|---|---|
| VCC | 3.3 V |
| GND | GND |
| SCL | 17 |
| SDA | 16 |

I2C address: probed at runtime (tries 0x3C then 0x3D). Driver: `Adafruit_SSD1306` + `Adafruit_GFX`. Pins set via `Wire.begin(OLED_SDA, OLED_SCL)` in `setup()`.

The setup code probes for an ACK on the I2C bus before calling `oled.begin()`. If no device responds, `oledOk` stays false and `drawOled()` becomes a no-op — the TFT keeps working stand-alone. Serial logs `[OLED] found at 0x3X, begin=1` on success or `[OLED] no device on I2C` on failure.

### Yellow / blue color band

This particular bicolor module's yellow strip is **17 rows tall** (y=0..16), not the 16 rows you'd naïvely expect from the SSD1306 datasheet. Anything drawn at y=16 still comes out yellow. Layout convention used by `drawOled()`:

| y range | Color | What goes here |
|---|---|---|
| 0..16  | Yellow | **Headers only** — labels, condition string, Hi/Lo. No values, no graphics. |
| 17..62 | Blue   | Values, icons, charts, marquees. |

If you add new content, keep this split — having the color match the visual hierarchy is the point. The size-2 font is 12×16 px, so a temp at `setCursor(x, 17)` cleanly fills y=17..32 with one pixel of clearance above the row divider at y=33.

### Refresh cadence

`drawOled()` runs at 10 Hz from `loop()`. The HN headline marquee at the bottom needs ~10 fps to scroll smoothly; a full 128×64 push over 400 kHz I2C is ~25 ms, so 10 Hz still leaves the bus mostly idle. Don't drop the rate without also dropping the ticker, or the scroll will judder.

## Constraints

- Do not move TFT pins without also editing `User_Setup.h` — TFT_eSPI hard-codes them at compile time.
- Do not touch the SPI bus from the OLED side; OLED is on I2C only.
- VCC and GND polarity matters — reverse polarity can permanently damage either display.

## Source layout

The sketch is split across several `.ino` files in this folder. The Arduino build concatenates them all into one compilation unit, so they share globals and types — no headers, no manual prototypes (a few cross-file ones live at the top of the main file as belt+suspenders).

| File                | Holds                                                                |
|---------------------|----------------------------------------------------------------------|
| `sketch_may23a.ino` | includes, config consts, types & globals, `setup`/`loop`, button SM, `renderPage` dispatch, cross-file forward decls |
| `net.ino`           | `httpGet` (http + https in one wrapper)                              |
| `fetchers.ino`      | every `fetch*` function, Netdata chart helpers, JSON filters         |
| `render_tft.ino`    | TFT chrome (header/footer/loading) + per-page renderers + weather icons |
| `render_oled.ino`   | SSD1306 secondary display rendering + HN ticker                      |
| `partitions.csv`    | huge_app partition table (3 MB app, no OTA)                          |

When adding a new page: stub a `fetchSomething()` in `fetchers.ino` (state goes into a global struct in the main file), add a `renderSomething()` in `render_tft.ino`, then wire both into the `Page` enum + `renderPage`/`fetchPage` switches in the main file. Refresh cadence goes in `REFRESH_MS[]`. Accent color goes in `PAGE_ACCENTS[]`.

## Partition table

`partitions.csv` in this folder switches the board from the stock "Default 4MB w/ spiffs" scheme (1.3 MB app cap) to `huge_app` (3 MB app, no OTA). Arduino IDE and arduino-cli both auto-detect a `partitions.csv` sitting next to the sketch and use it instead of the board-menu choice — no extra build flag needed.

If you ever want OTA back, drop or rename `partitions.csv` and reflash; this returns to whatever the board menu has selected.

## Flashing

`arduino-cli` is not on PATH. It ships bundled with the Arduino IDE — full path:

```
C:\Users\User\AppData\Local\Programs\Arduino IDE\resources\app\lib\backend\resources\arduino-cli.exe
```

Board: **ESP32 Dev Module**, FQBN `esp32:esp32:esp32`. The ESP32 enumerates as **COM7** (`Serial Port (USB)` in `arduino-cli board list` — COM1 is the built-in port, COM5/COM6 are other devices). If COM7 is missing, re-run `board list` to confirm the new port; the FTDI/CP210x can shift after a reboot.

Make sure all the files in this repo (`*.ino` + `partitions.csv`) are present in `C:\Users\User\Documents\Arduino\sketch_may23a\` before compiling — the build picks up every `.ino` next to the main sketch.

Compile + upload from PowerShell:

```powershell
$cli = "$env:LOCALAPPDATA\Programs\Arduino IDE\resources\app\lib\backend\resources\arduino-cli.exe"
& $cli compile --fqbn esp32:esp32:esp32 "C:\Users\User\Documents\Arduino\sketch_may23a"
& $cli upload  --fqbn esp32:esp32:esp32 --port COM7 "C:\Users\User\Documents\Arduino\sketch_may23a"
```

Compile takes ~30 s; upload ~12 s. With `partitions.csv` in place the app limit is 3 MB; expect the binary to occupy ~35-40 % of that. The first upload after switching partition schemes always rewrites the partition table, so the bootloader may briefly show garbage before the new app boots — that's normal.

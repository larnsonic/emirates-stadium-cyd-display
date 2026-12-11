# Emirates Stadium CYD Display

A live football screen for a 3D-printed Emirates Stadium model. A cheap ESP32 "CYD" board sits in the pitch and shows a clock, Arsenal's next match, the Premier League table, top scorers and recent results, and switches to a match-day countdown and live score when Arsenal play.

📦 **3D model:** [[MakerWorld link]]
https://makerworld.com/en/models/3794206-emirates-stadium-smart-display-esp32-cyd#profileId-4373299

## Features

- Green pitch with a big clock and date (UK time, switches GMT/BST automatically)
- Info cards every so often: **next match**, **recent results**, **PL top 10**, **top 10 scorers**, **upcoming fixtures**
- **Match day:** match details all day, then a MM:SS countdown for the last hour ("KICK-OFF SOON!" in the last 10 minutes)
- **Live:** score updated every minute, HALF TIME, a **GOAL!** celebration, and a FULL TIME screen with match summary, league impact and head-to-head
- Tap the screen to jump to the next card; press and hold (~1 s) to change brightness (remembered after power cuts)
- Dims automatically at night (23:00–07:00)
- Remembers the next fixture if WiFi drops

## What you need

- **ESP32-2432S028** "Cheap Yellow Display" (2.8", 240×320)
- USB cable and a 5 V USB power supply
- The printed stadium model and frame (see MakerWorld)

## Setup

### 1. Arduino IDE
1. Install the [Arduino IDE](https://www.arduino.cc/en/software).
2. Add ESP32 support: **Boards Manager** → search **esp32** (by Espressif) → Install.
3. Select the board **ESP32 Dev Module**.

### 2. Libraries
In **Tools → Manage Libraries**, install:
- **TFT_eSPI** by Bodmer
- **ArduinoJson** by Benoit Blanchon (version 7.x)

### 3. Set up TFT_eSPI for the CYD
TFT_eSPI needs to know the CYD's pins. Edit `User_Setup.h` in the TFT_eSPI library folder (usually `Documents/Arduino/libraries/TFT_eSPI/`). The common CYD settings are:

```cpp
#define ILI9341_2_DRIVER
#define TFT_WIDTH  240
#define TFT_HEIGHT 320
#define TFT_MISO 12
#define TFT_MOSI 13
#define TFT_SCLK 14
#define TFT_CS   15
#define TFT_DC    2
#define TFT_RST  -1
#define TFT_BL   21
#define TFT_BACKLIGHT_ON HIGH
#define SPI_FREQUENCY  55000000
#define SPI_READ_FREQUENCY 20000000
```

Some newer CYD versions (two USB ports) use the ST7789 driver instead. If the screen stays blank or the colours look wrong, try `#define ST7789_DRIVER`.

### 4. Your WiFi and API token
1. Get a free API token at [football-data.org](https://www.football-data.org/client/register).
2. In the `cyd_stadium` folder, copy `secrets.example.h` to **`secrets.h`**.
3. Fill in your WiFi name, password and token.

`secrets.h` is in `.gitignore`, so it won't be uploaded if you fork this repo.

### 5. Upload
Open `cyd_stadium/cyd_stadium.ino` and click **Upload**.

If the picture is upside down, set `SCREEN_ROTATION` to `2` near the top of the sketch.

## Settings

Near the top of `cyd_stadium.ino` you can change:

| Setting | What it does |
|---|---|
| `SHOW_NEXT_MATCH`, `SHOW_TABLE`, `SHOW_SCORERS`, `SHOW_RESULTS`, `SHOW_UPCOMING` | Turn cards on/off |
| `PITCH_CLOCK` | Big clock on the pitch (1) or a plain pitch (0) |
| `NIGHT_START_H` / `NIGHT_END_H`, `BRIGHT_NIGHT` | Night dimming |
| `TEST_MODE` | Swap cards every 3 s, for testing |
| `TEST_SIM_MATCH` | Play a fake 3-minute match on your desk, to see the live score and GOAL screens |

The sketch is written for Arsenal (`TEAM_ID 57` on football-data.org).

## Data sources

- Fixtures, table, scorers and results: [football-data.org](https://www.football-data.org) (free tier)
- Live score during matches: ESPN's public scoreboard feed

## Licence

[CC BY-NC-SA 4.0](LICENSE). Free to use and remix for non-commercial projects, with credit. The embedded fonts (Anton, Inter Display) are under the SIL Open Font License.

*Fan-made project, not affiliated with or endorsed by Arsenal FC.*

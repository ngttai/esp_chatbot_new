# Weather configuration

Copy `weather-import.json` to `/config/weather-import.json` in the SD card root,
replace the API key, then boot the device. A successful import is persisted to
NVS and the file is renamed to `weather-imported.json`.

After Wi-Fi connects, the device fetches metric forecast data in the background.
The last successful result remains visible during temporary network failures.

City mode is also accepted. Replace `location` with:

```json
{
  "mode": "city",
  "city": "Ho Chi Minh City",
  "country": "VN",
  "display_name": "Ho Chi Minh City"
}
```

`coordinates` is preferred because it is unambiguous and does not require a
separate geocoding request. City mode is resolved once through the OpenWeather
Geocoding API; the resulting coordinates are then stored in NVS.

# Radio stations

Copy `radio-stations.json` to `/radio/stations.json` in the SD card root. The
Radio app reads it each time the screen opens, so the list can be edited
without rebuilding. Each entry needs a `name` and an `http://` or `https://`
`url` (MP3, AAC or HLS audio). Up to 100 stations and 64 KB are read; names are
shown without diacritics.

# Clock wallpaper

Copy one or more `.jpg` pictures to `/wallpaper/` in the SD card root. Clock
shows one behind the time, date and weather and checks it each time the screen
opens. Swipe left or right on Clock to move to the next or previous picture, in
name order; the choice is kept in `/wallpaper/selected.txt`. Until a picture is
chosen Clock uses `clock.jpg`, or the first picture when there is none. Without
pictures, or when the chosen file cannot be used, Clock keeps its plain
background.

- Baseline JPEG only; progressive JPEG is not supported.
- 360×360 is shown as it is. Other sizes up to 1024×1024 are cropped to the
  centred square and scaled.
- At most 512 KB each, and at most 64 pictures.

Example:

```sh
ffmpeg -i input.png \
  -vf "scale=360:360:force_original_aspect_ratio=increase,crop=360:360" \
  -pix_fmt yuvj420p -q:v 3 clock.jpg
```

## Animated wallpaper

A `.mjpeg` file in the same folder plays as a moving wallpaper. It is chosen by
the same swipe as the pictures and loops while Clock is on screen. Playback
stops while the display is dimmed or asleep, while Quick Settings is open and
when Clock is left.

- The file is baseline JPEG frames one after another, with no container.
- Every frame must be exactly 360×360 and at most 64 KB.
- The file has no frame rate of its own. The firmware plays it at
  `CONFIG_CLOCK_WALLPAPER_FPS`, 10 frames per second by default; encode the
  file at the same rate.
- A frame that cannot be decoded stops playback at the last good frame.

Example:

```sh
ffmpeg -i input.mp4 \
  -vf "fps=10,scale=360:360:force_original_aspect_ratio=increase,crop=360:360" \
  -an -c:v mjpeg -pix_fmt yuvj420p -q:v 5 -f mjpeg clock.mjpeg
```

Xiaozhi releases the microphone, wake word and voice session while Clock is
open, as it does for Music and Radio, and returns to waiting for the wake word
when Clock is left.

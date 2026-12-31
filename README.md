# Keys Clock

A desk clock for the 4.0" ESP32-32E "Cheap Yellow Display" (E32R40T, ST7796, 480x320). It shows the time and local weather over a live underwater cam from the Florida Keys, or over a drawn sky with the real sun, moon and weather.

The ESP32 can't decode YouTube video, so a small always-on Linux computer (here, a Libre Computer Renegade) turns the stream into JPEGs. Without it, the clock shows the sky.

## Touch controls

| Touch | Action |
|---|---|
| Tap | Switch between the cam and the sky |
| Hold about a second | Night mode |
| Any touch in night mode | Back to normal |

## Clock (Arduino IDE)

1. In Boards Manager, install **esp32 by Espressif Systems**.
2. In Library Manager, install **LovyanGFX**, **JPEGDEC** and **ArduinoJson**.
3. In `KeysClock/`, copy `config.example.h` to `config.h` and fill it in. Git ignores `config.h`.
4. Open `KeysClock/KeysClock.ino`. Choose the board **ESP32 Dev Module** and the partition scheme **Huge APP (3MB No OTA/1MB SPIFFS)**, then upload.

## Video relay

Needs 64-bit Debian or Ubuntu with Python 3.10 or newer.

```
bash setup-renegade.sh          # Viva The Keys fish cam
bash setup-renegade.sh coral    # Coral City Camera, Miami
bash setup-renegade.sh URL      # any other YouTube live link
```

It starts at boot and prints the `FRAME_URL` for `config.h`. Reserve that IP address in your router.

- Update to the latest version: `bash update-renegade.sh`
- Check it: `systemctl status keys-stream`
- Watch the log: `sudo journalctl -u keys-stream -f`
- Preview: `http://RENEGADE-IP:8090/`
- Test pattern, no internet needed: `python3 keys_stream.py --test`

YouTube doesn't officially support reading streams this way, so it can break. The daily restart updates yt-dlp, which usually fixes it.

## Credits

Weather from [Open-Meteo](https://open-meteo.com). Lettering in `fonts.h` is made from [Inter](https://rsms.me/inter/) (SIL Open Font License 1.1).

# Framini

**Send photos and videos straight from your phone to an ESP32 photo frame, even without internet.**

Framini creates its own Wi-Fi network and serves a web page from the frame. Your browser converts the files and sends them directly to the microSD card. You can leave the router at home. There’s no app to install, account to create or cloud service handling your media.

<p align="center">
  <img src="docs/images/library.png" width="32%" alt="Framini library with an alpine lake and a strip of five landscape thumbnails">
  <img src="docs/images/player.png" width="32%" alt="Amber Road paused with touch controls for previous, resume, next and stop">
  <img src="docs/images/gallery.png" width="32%" alt="Framini settings with the Web upload tile at the top right">
</p>

*Emulator screenshots with [sample landscapes](THIRD_PARTY_NOTICES.md#demo-photography).*

[Build and install](#build-and-install) · [Send files offline](#send-files-offline) · [Media formats](#media-formats) · [Privacy](#privacy)

## Send files offline

<img align="right" width="235" src="docs/images/upload.png" alt="Web Manager with two files selected and options to crop or fit them to the screen">

1. On the frame, tap the gear and choose **Web upload → Start private hotspot**.
2. Scan the Wi-Fi QR code with your phone. If your phone says **No internet**, choose to stay connected.
3. Open **http://192.168.4.1/** in your browser. The page comes from the frame.
4. Tap **Upload & Convert → Browse**. Choose photos or videos already downloaded to your phone. Choose **Cover** to fill the square or **Contain** to keep the entire image.
5. Start the transfer and keep the page open until it says **Complete**. On the frame, select **Close Web Manager**. Playback continues to work with Wi-Fi off.

The frame verifies each transfer with SHA-256. If the library reports that the SD card is busy, stop playback and refresh the list.

<br clear="right">

## Using the frame

<img align="right" width="188" src="docs/images/theme.png" alt="Theme editor with hue, saturation, brightness and matching icon controls">

- **Browse** by swiping across the cover or tapping a thumbnail. Tap the cover to play. Tap again to show the controls.
- **Make a playlist** in Web Manager. Choose sequential playback, shuffle or a single item on repeat. Set how long photos stay on screen and pick a transition.
- **Customize the display** under **Settings → Theme**. Adjust hue, saturation and brightness, then tap **Save**. Choose **Match settings icons** to apply your accent across the menu.
- **Set a schedule** under **Display** for night dimming or screen sleep. Web Manager can sync the clock and time zone from your browser.

<br clear="right">

## Media formats

The browser prepares photos as JPEGs and videos as silent MJPEG AVI clips. Input support depends on which formats your browser can decode. To load a card directly, create a `/videos` folder on a FAT32 microSD card and add up to 128 items.

| Media | Recommended format |
| --- | --- |
| Photos | 480 × 480 baseline JPEG (`.jpg` or `.jpeg`) |
| Videos | 480 × 480 MJPEG in `.avi`, 8 fps, each compressed frame below 256 KiB |

For desktop conversion, install FFmpeg and FFprobe, run `bash tools/prepare-video.sh input.mp4` and copy the verified output from `converted/` to the card.

## Build and install

Framini targets the **Waveshare ESP32-S3-Touch-AMOLED-2.16** with a 480 × 480 display, 16 MB flash and 8 MB PSRAM. All features are free and run independently of a launcher.

Install PlatformIO Core, Python 3 and Node.js 18 or later. Download the [source ZIP](https://github.com/BulutSolutions/framini/archive/refs/heads/main.zip) or clone this repository. From the folder containing [platformio.ini](platformio.ini), run

```sh
pio run -e framini
```

The first build downloads the toolchain and libraries. Once installed, the frame can receive and play files offline.

> [!WARNING]
> Flashing can replace an existing bootloader, partition table and application. Back up the board first and check the [16 MB layout](partitions/standalone_16MB.csv). Use a dedicated device for this standalone firmware.

Connect the board over USB and replace `PORT` with its serial port.

```sh
pio device list
pio run -e framini -t upload --upload-port PORT
```

Power off before inserting the microSD card. On startup, Framini opens the library with Wi-Fi off. Hold BOOT for five seconds while running to open the system menu.

## Optional home network

While connected to the frame’s hotspot, go to **Device Settings → System state** and save a 2.4 GHz Wi-Fi network. Close Web Manager on the frame, then choose **Open Web Manager**. Framini tries saved networks first and falls back to its hotspot. On the same network, use the address on the display. Sign in as `frame` with the temporary password shown there.

## Privacy

- Framini serves its own interface and stores media and playlists on the card. The private hotspot uses a new password each session. Anyone who joins it can manage the frame, so keep its QR code private.
- The web interface uses HTTP. Use a trusted network and keep the device off the public internet. Sessions close after 10 minutes of inactivity or 60 minutes total.
- Up to five Wi-Fi networks can be stored on the device. Resetting preferences keeps media and Wi-Fi credentials. Use **Forget by name** or **Forget all networks** on the hotspot to remove connections. Remove the card and erase device storage before giving the frame away.
- On a LAN, the frame uses local discovery. **Wi-Fi → Sync via Internet (NTP)** optionally contacts time.cloudflare.com, pool.ntp.org and time.nist.gov. Offline transfer and playback work without it.

## Tests

The web interface was tested in an offline Chromium session with a simulated device API. A photo and an MP4 were converted locally with no external requests. A separate ESP32 test verified JPEG and chunked AVI uploads to microSD using an on-device HTTP client. A real phone-to-frame wireless transfer has yet to be verified.

On the target board, a 480 × 480 MJPEG clip ran at 8 fps with zero skipped frames in two 30-second samples, first with Wi-Fi off and then with the hotspot active under local HTTP load.

To run the local tests using Python in a virtual environment, start at the project root.

```sh
pio test -e native
cd local-web
npm test
python3 -m pip install -r tests/requirements.txt
python3 -m playwright install chromium
npm run test:ui
```

After editing the web sources, run `node local-web/scripts/build-embedded.mjs` from the project root. Firmware builds check that the embedded files match.

## License

Framini’s original code is available under the [MIT license](LICENSE). See [third-party notices](THIRD_PARTY_NOTICES.md) for libraries, fonts and sample photography.

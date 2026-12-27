# OtonumaPlayer

[日本語](README.md) | English

**A plain audio player that plays FLAC / DSD the moment you double-click** (Windows 10 / 11, x64).

![OtonumaPlayer: the player window on the left, "Output and Sound Settings" on the right (Japanese UI shown)](docs/screenshot.png)

Download from [Releases](https://github.com/Imaha486/OtonumaPlayer/releases).

It looks like Media Player Classic: a small, bare Win32 window with no library and no album art. In exchange, the way data is handed to a USB DAC can be tuned in detail, using the same output engine as [OtonumaASIO](https://github.com/Imaha486/OtonumaASIO).

The interface is available in Japanese and English. The player asks on first run, and you can switch later under **Settings > Language**. (The screenshot above shows the Japanese interface.)

## Features

- Formats: FLAC / WAV / DSF / DFF (uncompressed) / MP3 / M4A (AAC, Apple Lossless) / Ogg Vorbis / CUE sheets / playlists (M3U, M3U8, PLS, WPL, ZPL, XSPF, ASX, WAX)
- Output: WASAPI exclusive / Kernel Streaming (packet, WaveRT) / ASIO (native DSD, DoP)
- Devices that cannot be opened exclusively, such as Bluetooth headsets, play through WASAPI shared mode (the Windows mixer)
- Device presets: register up to three output-plus-tuning sets; the player uses whichever device is connected
- Bit-perfect at 100% volume (no resampling, no dither)
- Adjustable hand-off rate (1 to 1000 Hz), drive mode, read-ahead buffer, thread priority, CPU core pinning, timer resolution, memory play and more
- Opening a folder or several files shows a track list (double-click to play)
- Gapless playback (the next track is opened ahead; same-rate tracks join without a single sample of gap)
- Choice of end-of-track behaviour (stop after the last track / loop the album / repeat one track / stop), switchable with one button
- CUE sheets (BIN+CUE, WAV/FLAC+CUE) with pregaps reproduced
- No installation, single EXE. Settings live in `OtonumaPlayer.ini` next to the EXE

## Controls

| Action | Key / mouse |
|---|---|
| Play / pause | Space, click the black area |
| Stop | `.` |
| Back / forward 10 s | Left / Right |
| Volume | Up / Down, mouse wheel |
| Previous / next file | PageUp / PageDown |
| Open | Ctrl+O, drop files or a folder |
| Play a track in the list | Double-click a row, Enter |
| Output and sound settings | O |

The full manual is in [docs/manual_en.html](docs/manual_en.html) (also included in the release zip; press F1 in the player).

## Quick start

1. Unzip **OtonumaPlayer-vX.Y.Z-win.zip** and run `OtonumaPlayer.exe`. Choose "English" when asked.
2. It plays out of the box: preset #1 is WASAPI exclusive and #2 is WASAPI shared, both on the Windows default device.
3. To pick your DAC or another output method, press `O`, adjust while a track plays, press **Try settings**, and when it sounds right press **Save #1**.
4. Run **Settings > Associate FLAC / WAV / DSF / DFF** to play files by double-clicking.

## Building

Open `OtonumaPlayer.sln` in Visual Studio 2026 (Desktop development with C++) and build `Release | x64`. The output is `bin\x64\Release\OtonumaPlayer.exe`. No external libraries are required.

CMake also works:

```
cmake -B build -A x64
cmake --build build --config Release
```

## Notes

- The EXE is not code-signed, so antivirus software or SmartScreen may warn.
- Whether different settings change the sound depends on the listener and the equipment; nothing is guaranteed.
- Source comments are written in Japanese.

## License

MIT License. FLAC and MP3 decoding use [dr_flac / dr_mp3](https://github.com/mackron/dr_libs) (David Reid, public domain / MIT-0); Ogg Vorbis decoding uses [stb_vorbis](https://github.com/nothings/stb) (Sean Barrett, public domain / MIT). M4A (AAC / Apple Lossless) is decoded by calling Media Foundation, which ships with Windows; no AAC decoder is bundled. The ASIO interface definitions are written from scratch without the Steinberg SDK. ASIO is a trademark of Steinberg Media Technologies GmbH.

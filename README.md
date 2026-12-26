# phone-control

Lightweight, ultra-low-latency Android remote control for Linux.

- **120 Hz hardware screen mirroring** (Android `VirtualDisplay` -> hardware H.264/HEVC `MediaCodec` -> zero-buffer FFmpeg decode -> direct GPU YUV420P upload via SDL2)
- **Phone audio forwarding** (48 kHz stereo Opus via a loopback `AudioPolicy`, with raw PCM16 option and automatic fallback; never reads or changes the phone's volume or mute)
- **Full input control** (async `InputManager` touch/swipe, `Ctrl+drag` two-finger pinch-to-zoom, scroll wheel, mouse back/home/recents, full keyboard + UTF-8 text)
- **Bidirectional clipboard sync** (`Ctrl+V` pushes host clipboard and pastes; phone copies sync back automatically)
- **Smart physical screen-off by default** (keeps the phone display on while locked so fingerprint/PIN unlock stays visible, automatically darkens the OLED once unlocked, keeps the device awake while plugged in, and restores on exit; toggle anytime with `Alt+O` or pass `--keep-screen-on`)
- **Zero-ADB persistent wireless daemon mode** (bootstrap once per phone reboot via ADB, then reconnect over LAN or Tailscale with HMAC-SHA256 authentication and 0% idle battery usage)
- **Tiny footprint**: ~68 KB native C11 desktop client + ~37 KB Android DEX server, zero external server JARs

## Requirements

### Build & runtime (Linux)
- C compiler (`gcc` or `clang`), `make`, `pkg-config`
- `SDL2`, `ffmpeg` (`libavcodec`, `libavutil`, `libswscale`), `opus`
- `adb` (`android-tools`)
- JDK 11+ (`javac`) and Android SDK (`android.jar` + `d8` from build-tools) to build the server DEX

Arch / CachyOS:
```bash
sudo pacman -S sdl2 ffmpeg opus android-tools
```

Debian / Ubuntu:
```bash
sudo apt install libsdl2-dev libavcodec-dev libavutil-dev libswscale-dev libopus-dev adb
```

### Android device
- Android 10+ (tested up to Android 17 / API 37), Android 13+ for audio forwarding
- USB Debugging enabled once in Developer Options

## Build & Install

```bash
export ANDROID_HOME=/path/to/android-sdk
make
make install   # installs to ~/.local/bin/phone-control and ~/.local/share/phone-control/
```

## Usage

### USB (lowest latency, 120 fps)
Plug in your phone and run:
```bash
phone-control
```

### Wireless without toggling ADB every time
Once after a phone reboot (while USB or wireless ADB is connected), start the persistent authenticated daemon:
```bash
phone-control --daemon-start
```
This generates a 256-bit random token in `~/.config/phone-control/token`, starts a lightweight background daemon on the phone (sleeping on `accept()` with zero idle capture or CPU), probes reachable LAN/VPN IPs, and saves the best host.

From then on, unplug USB and connect directly without ADB:
```bash
phone-control                  # auto-falls back to saved wireless daemon when no USB ADB device is present
phone-control --host <ip>      # or connect to a specific IP directly
```

To stop the daemon:
```bash
phone-control --daemon-stop
```

### Options
```
-H, --host <ip>        Connect directly to persistent daemon
-p, --port <port>      Daemon TCP port (default: 27189)
-s, --serial <serial>  Target ADB device serial
    --daemon-start     Bootstrap persistent wireless daemon via ADB
    --daemon-stop      Stop persistent wireless daemon
-f, --fps <n>          Target FPS (default: 120)
-b, --bitrate <mbps>   Video bitrate in Mbps (default: 16)
-m, --max-size <px>    Cap longest screen edge, 0 = native (default: 0)
    --hevc             Use HEVC (H.265) instead of H.264
    --no-audio         Disable phone audio forwarding
    --pcm-audio        Send uncompressed 48 kHz stereo PCM instead of Opus
-S, --turn-screen-off  Turn physical phone screen off once unlocked (default)
    --keep-screen-on   Keep physical phone screen on while mirroring
    --borderless       Borderless window
    --always-on-top    Keep window on top
    --stats            Print live FPS, bitrate, and audio stats to stderr
```

## Controls

| Input | Action |
|---|---|
| Left click / drag | Touch / swipe |
| `Ctrl` + Left drag | Two-finger pinch-to-zoom |
| Right click / Mouse X1 | Back |
| Middle click | Home |
| Mouse X2 | Recents (App Switch) |
| Mouse wheel | Vertical / horizontal scroll |
| `Ctrl+V` | Sync PC clipboard to phone and paste |
| `Alt+H` / `Alt+B` / `Alt+S` | Home / Back / Recents |
| `Alt+N` / `Alt+Shift+N` | Expand notifications / Collapse panels |
| `Alt+P` | Power button |
| `Alt+O` | Toggle physical phone screen off/on |
| `Alt+M` | Mute / unmute forwarded audio |
| `Alt+Up` / `Alt+Down` | Desktop volume of forwarded audio Up / Down (remembered on the desktop) |
| `Alt+F` | Fullscreen |
| `Alt+R` | Reset window fit |
| `Alt+K` | Request fresh video keyframe |

## License

MIT

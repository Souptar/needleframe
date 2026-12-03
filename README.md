# Needleframe

**A lightweight two-deck DJ player for the original Raspberry Pi and Pioneer DDJ-FLX4.**

Mix local tracks or use beat grids, waveforms, and hot cues from Rekordbox USB analysis files. Needleframe runs on the first-generation Pi Model B Rev 2. Its C audio engine streams both decks through ALSA, and its performance screen draws directly to the Linux framebuffer.

![Needleframe Performance view with two decks, stacked waveforms, a mixer, and a track browser](docs/screenshots/performance.png)

*Performance view rendered by Needleframe with demonstration tracks and waveforms.*

## What you can do

- Mix two decks with a DDJ-FLX4 or keyboard and mouse. The FLX4’s RCA master and headphone cue use separate output channels.
- Follow stacked waveforms and beat grids, seek from the track overview, and see BPM next to the tempo control.
- Set hot cues, jump by beats, loop, sync tempos, and trigger pad effects. Each deck has eight pads.
- Search and sort tracks, then load directly to either deck in Browse view.

<details>
<summary>Browse view screenshot</summary>

![Needleframe Browse view showing search, tempo sorting, and Load A and Load B controls](docs/screenshots/browse.png)

</details>

## Build

On Raspberry Pi OS or another Debian-based Linux distribution, install the build dependencies.

```sh
sudo apt install build-essential libasound2-dev libsndfile1-dev libncurses-dev python3-pil fonts-noto-core
make
```

On an **original Raspberry Pi**, use 32-bit Raspberry Pi OS and build with the ARM1176 hard-float flags.

```sh
make clean
make CFLAGS="-O2 -mcpu=arm1176jzf-s -mfpu=vfp -mfloat-abi=hard"
```

## Play

Connect the FLX4 by USB. Start Needleframe from a foreground Linux virtual console with access to an RGB565 (16-bit) `/dev/fb0` for the graphical view. A regular terminal or an unsupported framebuffer uses the keyboard interface.

```sh
./build/needleframe ~/Music
# Or play from a mounted Rekordbox USB export:
./build/needleframe --usb /media/rekordbox
```

USB mode finds tracks via the paths in the export’s ANLZ files. It reads track analysis and builds a browsable track list. Rekordbox playlist folders and export editing are outside the current feature set.

To generate waveform and estimated beat-grid sidecars for a local file, run the preparation tool before playback.

```sh
./build/needleframe-prepare track.wav track.wav.DAT track.wav.EXT
```

## Controls

| Key | Action |
| --- | --- |
| 1 / 2, Enter, Space | Select deck, load track, play or pause |
| C | Tap to recall cue. Double-tap within 250 ms while paused to set it. |
| B, /, Up / Down | Browse, search, select track |
| Y, G, Z, T | Beat sync, select sync master, quantize, key lock |
| L, bracket keys, I / O / R | Toggle beat loop, adjust length, set In / Out or reloop |
| Left / Right, comma / period | Beat jump, adjust pitch |
| Tab, F1–F4 | Switch pad mode, trigger the first four pads |
| F5–F8, F9–F12 | Set and recall the first four hot cues |
| M, N, P, Shift+M | Save, next, previous, or remove a memory cue |

Hold the on-screen or controller Cue button at the cue point to preview. Local hot and memory cues are stored under `${XDG_STATE_HOME:-$HOME/.local/state}/rb-pi`.

## Hardware notes

The original Pi Model B Rev 2 is the current hardware reference. Needleframe uses an 840 × 525 logical canvas and a 4,096-frame audio cache per deck. Prepare track analysis ahead of a set. Endurance testing with two decks and the FLX4 remains to be done.

By default, the FLX4’s channels 1–2 drive the master and channels 3–4 drive headphones. Playback switches devices when both decks are paused. `RB_PCM`, `RB_PHONES`, and `RB_PCM4` override ALSA output selection. `RB_MIDI` selects a MIDI device, and `RB_MIDI=off` disables MIDI input.

The implementation references the [DDJ-FLX4 MIDI chart](https://downloads.support.alphatheta.com/software_info/dj-controllers/DDJ-FLX4/DDJ-FLX4_MIDI_message_List_E1.pdf) and [Deep Symmetry’s ANLZ format notes](https://deepsymmetry.org/cratedigger/Analysis.pdf). Needleframe is an independent project. Pioneer DJ and Rekordbox identify compatible equipment and files.

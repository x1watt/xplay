# xplay

xplay is a music and video player with two frontends: a full-screen
terminal TUI that renders video as ASCII/ANSI art, and a native GUI
window (`-g`).  Every codec is compiled in from bundled source, so the
binary has no library dependencies at runtime - no ffmpeg, no GStreamer,
no system codec packages.

- Audio: MP3, FLAC, WAV, Ogg Vorbis, Ogg Opus, AAC (MP4/M4A)
- Video: VP8, VP9 and AV1 in WebM/MKV, H.264 in MP4/M4A/MOV
- Containers: WebM, MKV, MP4, M4A, MOV, Ogg, M3U/M3U8 playlists
- Platforms: Linux, macOS, Windows (TUI everywhere; GUI via X11,
  Win32 GDI or Cocoa)

## Screenshots

TUI playing video as ASCII art:

![xplay TUI with ASCII video](screenshots/tui.png)

TUI with the spectrum equalizer (audio tracks):

![xplay TUI equalizer](screenshots/tui-equalizer.png)

Native GUI window:

![xplay GUI](screenshots/gui.png)

## Install (Linux / macOS)

One line, no root needed:

```sh
curl -fsSL https://raw.githubusercontent.com/x1watt/xplay/main/install.sh | sh
```

or, if you prefer wget:

```sh
wget -qO- https://raw.githubusercontent.com/x1watt/xplay/main/install.sh | sh
```

The installer downloads the source to `~/.local/src/xplay`, compiles the
bundled codecs and installs `xplay` plus its man page to `~/.local`
(`~/.local/bin/xplay`).  It only needs `git`, `cmake`, `make` and a C/C++
compiler; if any are missing it prints the exact command for your
distribution (apt/dnf/pacman) or points you at the Xcode command line
tools on macOS.

### Auto-update

Run the same one-liner again whenever you want to update:

- it fetches the newest version from the `main` branch,
- rebuilds only when a newer revision exists,
- exits immediately with "already up to date" otherwise.

So "install" and "update" are the same command.  Environment overrides:
`XPLAY_PREFIX` (install root, default `~/.local`), `XPLAY_SRC_DIR`
(source checkout, default `~/.local/src/xplay`), `XPLAY_REPO_URL` and
`XPLAY_BRANCH`.

### Uninstall

```sh
rm -rf ~/.local/src/xplay ~/.local/bin/xplay ~/.local/share/man/man1/xplay.1
```

## Build from source

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build          # optional, runs the test suite
cmake --install build           # optional, installs to /usr/local
```

Cross-compiling for Windows with MinGW works out of the box (the GUI
picks the Win32 backend).  No Perl, NASM or Meson is used anywhere in
the build.

## Usage

```sh
xplay album/          # play everything under album/, resume where you left off
xplay mix.m3u         # play a playlist file
xplay -g video.webm   # open the native GUI instead of the TUI
xplay --loop -v 80 .  # repeat the folder at 80 percent volume
xplay --info song.opus # print metadata as key: value pairs
xplay --decode-raw out.raw song.ogg  # decode to raw float32 PCM
```

The TUI starts playing immediately (auto-play) and resumes the last
track and position for each folder.  Keys:

| Key            | Action                                  |
|----------------|-----------------------------------------|
| up / down      | move playlist selection                 |
| enter          | open folder or play selected track      |
| backspace      | go to parent folder                     |
| space          | pause / resume                          |
| left / right   | switch tabs (playlist, favorites, stats)|
| < / > (or , .) | seek backward / forward 5 seconds       |
| + / -          | volume up / down (10 percent steps)  |
| n / p          | next / previous track                   |
| r              | cycle repeat one / repeat all / random / off |
| F              | favorite a track                        |
| Ctrl+F         | find files by name                      |
| Ctrl+N         | create a folder                         |
| ?              | show the full key help                  |
| q              | quit                                    |

The mouse works too: click the video or equalizer area to pause and
resume, click the transport buttons, click the progress bar to seek,
click the volume bar to set the volume, click tabs, double-click rows
to open or play, and scroll the playlist with the wheel.  Last track,
position, favorites and play stats are stored under
`$XDG_STATE_HOME/xplay/` (`~/.local/state/xplay/`, overridable with
`XPLAY_STATE_DIR`).  See `man xplay` after installing.

## Why vendored codecs?

Every decoder is pinned in `third_party/` and compiled into the binary:

| Component    | Version | Purpose                              |
|--------------|---------|--------------------------------------|
| miniaudio    | 0.11.26 | audio output + MP3/FLAC/WAV decode   |
| libogg       | 1.3.5   | Ogg container                        |
| libvorbis    | 1.3.7   | Vorbis decode                        |
| libopus      | 1.5.2   | Opus decode                          |
| libvpx       | 1.17.0  | VP8/VP9 decode                       |
| OpenH264     | 2.7.0   | H.264 decode                         |
| dav1d        | 1.5.5   | AV1 decode                           |
| Audio Hero   | -       | AAC-LC decode                        |
| stb_truetype | -       | GUI font rendering                   |

Full versions, upstream URLs and licenses are listed in
`third_party/VERSIONS` and `debian/copyright`.  The `debian/` directory
builds a proper Debian source/binary package.

## License

MIT, see [LICENSE](LICENSE).  Third-party components keep their own
licenses (BSD, MIT-0 or public domain); all are compatible with
distribution in Debian main.

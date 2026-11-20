# Slidal

A native TIDAL desktop client built with C++20 and [Slint](https://slint.dev) for the UI, with a custom audio pipeline on top of [miniaudio](https://miniaud.io).

## Features

- Home feed, explore, and search
- Albums, artists, playlists, and track lists
- Personal library and favorites
- Synced lyrics
- Queue with playback history
- HiFi and HiRes playback: DASH streaming, fMP4 demuxing, AAC and FLAC decoding, gapless-friendly buffer management
- OAuth login through the system browser, tokens stored in the OS credential store

## Keyboard Shortcuts

Not available, and currently not planned. Slint loses track of keyboard focus once a text field has it, so shortcuts keep dying. If you want them, open a PR.

## Discord Rich Presence

Slidal has no built-in Discord status, and we plan to keep it that way. [Music Presence](https://github.com/ungive/discord-music-presence) shows what you play on Discord and works with Slidal out of the box. It supports Windows, macOS, and Linux. Install it once and any player you use gets a presence, not just this one.

## Platform support

Windows today. Linux and macOS are planned; platform-specific pieces (media codecs, credential storage, clipboard) are isolated behind core interfaces for that reason.

## Building

Requirements:

- CMake 3.21 or newer
- A C++20 compiler and your platform toolchain (MSVC on Windows)
- A Rust toolchain only if CMake builds Slint from source instead of finding a binary install

```bash
cmake -B build
cmake --build build --config Release
```

Run the Windows Debug UI regression checks with `.\scripts\build.bat --target check_slidal_ui`. The checks use local fixtures and a mocked clipboard.

## Repository layout

- `src/core/` - TIDAL API client, auth, playback resolution, audio engine, streaming
- `src/controllers/` - per-page controllers bridging API state to the UI
- `src/tools/` - dev-only CLI probe against the live API
- `ui/` - Slint UI: pages, components, shared state and theme
- `third_party/` - vendored single-header libraries (see below)
- `resources/` - fonts

The top level of `src/` holds the application entry point, main-window wiring, and shared page plumbing.

## License

GPL-3.0-or-later, see [LICENSE](LICENSE). GPL is required by the Slint toolkit this project builds against.

## Acknowledgements

- [Slint](https://slint.dev) - declarative UI toolkit (GPL-3.0)
- [miniaudio](https://miniaud.io) and [dr_libs](https://github.com/mackron/dr_libs) - audio playback and FLAC decoding (public domain / MIT-0), vendored in `third_party/`
- [date](https://github.com/HowardHinnant/date) - ISO timestamp parsing (MIT), vendored as `third_party/date.h`
- [cpr](https://github.com/libcpr/cpr) and [curl](https://curl.se) - HTTP client (MIT / curl)
- [simdjson](https://simdjson.org) - JSON parsing (Apache-2.0)
- [ada](https://github.com/ada-url/ada) - URL parsing (Apache-2.0 / MIT)
- [mbed TLS](https://www.trustedfirmware.org/projects/mbed-tls/) - TLS (Apache-2.0 / GPL-2.0-or-later)
- [pugixml](https://pugixml.org) - XML parsing (MIT)
- [saucer](https://github.com/saucer/saucer) - embedded webview used for login (MIT)
- [keychain](https://github.com/hrantzsch/keychain) - OS keychain access (MIT)
- [Quicksand](https://fonts.google.com/specimen/Quicksand) and [JetBrains Mono](https://www.jetbrains.com/lp/mono/) fonts (SIL Open Font License, texts in `resources/fonts/`)
- [Font Awesome](https://fontawesome.com) - icon path data (CC BY 4.0)
- [Tabler Icons](https://tabler.io) - HD and SD badge icon path data (MIT)
- [Dolby](https://www.dolby.com) - Dolby and Dolby Atmos are trademarks of Dolby Laboratories; the Dolby double-D mark path data in `ui/icons.slint` is used to indicate Dolby Atmos content per TIDAL metadata.

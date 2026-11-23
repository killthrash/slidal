<!--
SPDX-FileCopyrightText: 2026 Slidal contributors
SPDX-License-Identifier: GPL-3.0-or-later
-->

# Build Guide

## Prerequisites

### Installing Rust

Install Rust and Cargo with `rustup`. Slidal needs Rust 1.95 or newer. Check your version with `rustc --version`. On Windows, use the x64 MSVC toolchain.

### Build tools

- CMake 3.25 or newer
- Ninja
- Git
- Python 3

### Linux

Alongside the shared build tools, install the packages below. The names in parentheses are for Ubuntu 24.04.

- A C++20 compiler (`gcc-14` and `g++-14` in CI)
- Clang and libclang (`clang`, `libclang-dev`)
- pkg-config (`pkg-config`)
- GLib and GIO (`libglib2.0-dev`)
- WebKitGTK 6.0 (`libwebkitgtk-6.0-dev`)
- libadwaita (`libadwaita-1-dev`)
- JSON-GLib (`libjson-glib-dev`)
- libsecret (`libsecret-1-dev`)
- Fontconfig (`libfontconfig1-dev`)
- FreeType (`libfreetype-dev`)
- xkbcommon (`libxkbcommon-dev`)
- Wayland (`libwayland-dev`)
- OpenSSL (`libssl-dev`)
- zlib (`zlib1g-dev`)
- PulseAudio for detecting changes to the default output device (`libpulse-dev`)
- GStreamer 1.0 for video playback (`libgstreamer1.0-dev`, `libgstreamer-plugins-base1.0-dev`)

See the [native Linux CI job](../.github/workflows/linux.yml) for the compiler settings used in release builds.

### Windows

- Install Visual Studio or Build Tools with the **Desktop development with C++** workload and a Windows SDK.
- Install LLVM with `clang-cl` to build Skia from source.
- Open an **x64 Native Tools Command Prompt for VS** to run the build.

## Building Slidal

From the repository root, configure a release build with Ninja, then compile it.

```sh
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-release
```

#!/usr/bin/env bash
set -euo pipefail

if (( $# != 3 )); then
    echo "Usage: $0 BUILD_DIRECTORY OUTPUT.AppImage APPIMAGETOOL" >&2
    exit 2
fi

platform_dir=$(cd -- "$(dirname -- "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
appdir="$work/Slidal.AppDir"
id=io.github.szaaamerik.slidal

DESTDIR="$appdir" cmake --install "$1" --prefix /usr --component SlidalRuntime
install -m 755 "$platform_dir/AppRun" "$appdir/AppRun"
ln -s "usr/share/applications/$id.desktop" "$appdir/$id.desktop"
ln -s "usr/share/icons/hicolor/256x256/apps/$id.png" "$appdir/$id.png"
ln -s "$id.png" "$appdir/.DirIcon"

ARCH=$(uname -m) "$3" "$appdir" "$2"

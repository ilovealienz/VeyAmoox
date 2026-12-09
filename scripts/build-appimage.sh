#!/usr/bin/env bash
# Builds dist/VeyAmoox-x86_64.AppImage.
# Needs (Ubuntu 24.04 names): cmake ninja-build g++ pkg-config qt6-base-dev qt6-declarative-dev qt6-svg-dev
#   qt6-wayland libvulkan-dev libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libswresample-dev
#   libpulse-dev libva-dev qml6-module-qtquick qml6-module-qtquick-window qml6-module-qtquick-layouts patchelf file
#   libcurl4-openssl-dev  (the lsfg-vk and FSR 4 downloads)
#   python3 glslang-tools  (AMD FidelityFX shader generation)  qt6-shader-baker (qsb, HDR output shaders)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$(realpath -m "${BUILD_DIR:-$ROOT/build}")"; APPDIR="$BUILD/AppDir"; OUT="$(realpath -m "${OUT_DIR:-$ROOT/dist}")"
"$ROOT/scripts/fetch-tools.sh"
T="$ROOT/.tools"; export APPIMAGE_EXTRACT_AND_RUN=1 NO_STRIP=1   # works without FUSE (containers/CI)

NAME="VeyAmoox-x86_64.AppImage"
cmake -G Ninja -S "$ROOT" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr -DVEYAMOOX_DXC_ROOT="$T/dxc"
cmake --build "$BUILD"
rm -rf "$APPDIR"; DESTDIR="$APPDIR" cmake --install "$BUILD"
DESKTOP="$APPDIR/usr/share/applications/veyamoox.desktop"

QMAKE="$(command -v qmake6 || echo /usr/lib/qt6/bin/qmake6)"; export QMAKE
export QML_SOURCES_PATHS="$ROOT/qml"
export EXTRA_PLATFORM_PLUGINS="libqwayland-generic.so;libqwayland-egl.so"
export EXTRA_QT_PLUGINS="svg;wayland-decoration-client;wayland-graphics-integration-client;wayland-shell-integration;platforminputcontexts;xcbglintegrations"
export PATH="$T/appimage:$PATH"

# Pass 1: collect libraries + Qt plugins (no packaging yet).
"$T/appimage/linuxdeploy-x86_64.AppImage" --appdir "$APPDIR" --plugin qt \
  -d "$DESKTOP" -i "$APPDIR/usr/share/icons/hicolor/scalable/apps/veyamoox.svg"

# The Vulkan loader and every GPU driver must come from the HOST (RADV/ANV/NVIDIA ICDs live there).
find "$APPDIR" \( -name 'libvulkan.so*' -o -name 'libGL.so*' -o -name 'libEGL.so*' -o -name 'libGLX*.so*' -o -name 'libOpenGL.so*' \
  -o -name 'libdrm*.so*' -o -name 'libgbm.so*' -o -name 'libwayland-*.so*' -o -name 'libsystemd.so*' -o -name 'libdbus-1.so*' \
  -o -name 'libva.so*' -o -name 'libva-*.so*' \) -delete
# libva too (instant replay / recording use VA-API): the host's libva knows where the host's VA driver lives
# (/usr/lib64/dri on Fedora/Bazzite, /usr/lib/x86_64-linux-gnu/dri on Debian/Ubuntu); a bundled one would not find it.

# NOTE: AppRun is a plain symlink to the binary, so env setup lives in main.cpp (not in apprun-hooks).

# Pass 2: build the AppImage from the cleaned AppDir (appimagetool does not re-resolve libraries).
mkdir -p "$OUT"
( cd "$OUT" && ARCH=x86_64 "$T/appimage/appimagetool-x86_64.AppImage" --no-appstream --runtime-file "$T/appimage/runtime-x86_64" "$APPDIR" "$NAME" )
echo "Built: $OUT/$NAME"

#!/usr/bin/env bash
# Builds ./build/veyamoox from this checkout inside a nix-shell.
set -euo pipefail
cd "$(dirname "$0")/.."

nix-shell -p cmake ninja pkg-config gcc python3 \
  qt6.qtbase qt6.qtdeclarative qt6.qtwayland qt6.qtshadertools qt6.qtsvg \
  ffmpeg vulkan-headers vulkan-loader glslang directx-shader-compiler \
  pipewire libpulseaudio curl \
  --run '
    set -euo pipefail
    unset SOURCE_DATE_EPOCH   # rcc would stamp every QML file with the fixed nix-shell date
    DXC_ROOT=$(dirname "$(dirname "$(which dxc)")")
    cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DVEYAMOOX_DXC_ROOT="$DXC_ROOT" -DVEYAMOOX_TESTS=OFF
    cmake --build build -j"$(nproc)"
  '

rm -f "$HOME/.cache/veyamoox-fork-nix-env"
rm -rf "$HOME"/.cache/VeyAmoox/qmlcache*   # uncommitted changes keep the same commit id
echo "Built ./build/veyamoox. Run it with ./nix/run.sh"

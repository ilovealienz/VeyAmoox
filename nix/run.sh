#!/usr/bin/env bash
# Runs ./build/veyamoox with the Qt plugin and QML paths of the Qt it was linked against.
ROOT="$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)"
BIN="$ROOT/build/veyamoox"
CACHE="$HOME/.cache/veyamoox-fork-nix-env"

if [ ! -x "$BIN" ]; then
  echo "Binary not found at $BIN. Run $ROOT/nix/build.sh first."
  exit 1
fi

CURRENT_QT=$(ldd "$BIN" 2>/dev/null | grep -o '/nix/store/[^/]*-qtbase-[^/]*' | head -n 1)

if [ ! -f "$CACHE" ] || ! grep -qF "$CURRENT_QT" "$CACHE"; then
  mkdir -p "$HOME/.cache"
  QT_BASE=$(nix-build '<nixpkgs>' -A qt6.qtbase --no-out-link 2>/dev/null || true)
  QT_DECL=$(nix-build '<nixpkgs>' -A qt6.qtdeclarative --no-out-link 2>/dev/null || true)
  QT_WAY=$(nix-build '<nixpkgs>' -A qt6.qtwayland --no-out-link 2>/dev/null || true)
  QT_SVG=$(nix-build '<nixpkgs>' -A qt6.qtsvg --no-out-link 2>/dev/null || true)
  cat << ENVEOF > "$CACHE"
# Linked: $CURRENT_QT
QT_PLUGINS="$QT_BASE/lib/qt-6/plugins:$QT_SVG/lib/qt-6/plugins:$QT_DECL/lib/qt-6/plugins:$QT_WAY/lib/qt-6/plugins"
QML_IMPORTS="$QT_DECL/lib/qt-6/qml:$QT_WAY/lib/qt-6/qml"
ENVEOF
fi

source "$CACHE"

export XDG_DATA_DIRS=$(echo "${XDG_DATA_DIRS:-}" | tr ":" "\n" | grep -v "lsfg-vk-1\.0\.0" | paste -sd ":" -)
export LD_LIBRARY_PATH="/run/opengl-driver/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export QT_PLUGIN_PATH="$QT_PLUGINS${QT_PLUGIN_PATH:+:$QT_PLUGIN_PATH}"
export NIXPKGS_QT6_QML_IMPORT_PATH="$QML_IMPORTS${NIXPKGS_QT6_QML_IMPORT_PATH:+:$NIXPKGS_QT6_QML_IMPORT_PATH}"
export QML2_IMPORT_PATH="$NIXPKGS_QT6_QML_IMPORT_PATH${QML2_IMPORT_PATH:+:$QML2_IMPORT_PATH}"

exec "$BIN" "$@"

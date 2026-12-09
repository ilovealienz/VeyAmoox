# VeyAmoox

<img src="packaging/veyamoox.svg" width="96" align="right" alt="">

I love [VeyAmux](https://github.com/8BiTw0LF/VeyAmux) but only wanted the parts I use, so this is a stripped-down fork
for capture cards: upscaling, frame generation and recording, with a simpler mpv-like UI.

If you hate the default theme, it can be changed in the Display settings :p

## Install

NixOS (flake):

```nix
inputs.veyamoox.url = "github:ilovealienz/VeyAmoox";
inputs.veyamoox.inputs.nixpkgs.follows = "nixpkgs";

environment.systemPackages = [ inputs.veyamoox.packages.x86_64-linux.default ];
```

Or try it with `nix run github:ilovealienz/VeyAmoox`. Other distros: the AppImage from
[releases](https://github.com/ilovealienz/VeyAmoox/releases).

## Build

NixOS: `nix build`, then run `./result/bin/veyamoox`.

Other distros need CMake, Ninja, a C++20 compiler, Python 3, glslang, Qt 6 (base, declarative, svg, wayland, shader
tools), FFmpeg, Vulkan, PulseAudio, PipeWire and libcurl headers. Then:

```sh
./scripts/fetch-tools.sh    # downloads DXC, the HLSL shader compiler
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DVEYAMOOX_DXC_ROOT=.tools/dxc -DVEYAMOOX_TESTS=OFF
cmake --build build
sudo cmake --install build  # or run ./build/veyamoox in place
```

## Themes

Display → Theme has nine built in: Copper, Crimson, Moss, Ocean, Catppuccin, Blush Night, Grey, Copper Light and Blush.
The menus are slightly see-through; turn off See-through menus below the themes to make them solid.

### Making your own

Put a file in `~/.config/VeyAmoox/themes/`. The file name is the theme name, so `Mint.json` shows up as Mint under
Your themes. Themes are read when VeyAmoox starts, so restart it after adding or changing one.

Only `bg`, `fg` and `accent` are needed:

```json
{ "bg": "#1b2420", "fg": "#bfe0cf", "accent": "#7fd1a8" }
```

The other colours are worked out from those three (red, orange and green stay the default ones), but any of them can
be set too:

| Key | Used for |
| --- | --- |
| `bg` | menu background |
| `deep` | bottom bar, pop-ups and inset boxes |
| `alt` | buttons and fields |
| `surface` | borders, hover and switches that are off |
| `fg` | text |
| `bright` | headings, icons and switch knobs |
| `muted` | hints and section titles |
| `accent` | selected things and switches that are on |
| `onAccent` | text on the accent |
| `red`, `orange`, `green` | the live dot, warnings, OK |
| `icon` | icon colour, if it should differ from `bright` |
| `light` | `true` for a light theme: icons use the accent and missing colours are worked out the other way |

Colours are `#rrggbb` (or `#aarrggbb`). A theme with the same name as a built-in one replaces it, and a file that isn't
valid JSON is skipped with a message in the terminal.

## Credits

Based on [VeyAmux](https://github.com/8BiTw0LF/VeyAmux) by 8BiTw0LF and
[Veyra-NRVideo](https://github.com/Likely7/Veyra-NRVideo) by Likely7. GPL-3.0; third-party code is listed in
[THIRD_PARTY_NOTICES_LINUX.md](THIRD_PARTY_NOTICES_LINUX.md).

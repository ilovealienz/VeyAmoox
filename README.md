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

## Credits

Based on [VeyAmux](https://github.com/8BiTw0LF/VeyAmux) by 8BiTw0LF and
[Veyra-NRVideo](https://github.com/Likely7/Veyra-NRVideo) by Likely7. GPL-3.0; third-party code is listed in
[THIRD_PARTY_NOTICES_LINUX.md](THIRD_PARTY_NOTICES_LINUX.md).

{
  description = "VeyAmoox: low-latency capture-card viewer with GPU upscaling, frame generation and recording";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-26.05";

  outputs =
    { self, nixpkgs }:
    let
      lib = nixpkgs.lib;
      systems = [ "x86_64-linux" ];
      forAll = f: lib.genAttrs systems (system: f nixpkgs.legacyPackages.${system});

      # the version in CMakeLists.txt's project() line
      version =
        let
          lines = lib.splitString "\n" (builtins.readFile ./CMakeLists.txt);
          found = lib.findFirst (l: builtins.match "project\\(veyamoox VERSION ([0-9.]+).*" l != null) null lines;
        in
        builtins.head (builtins.match "project\\(veyamoox VERSION ([0-9.]+).*" found);

      # a dirty tree gets a hash of its contents, so each build keeps its own QML cache
      gitRev = self.shortRev or "dirty-${builtins.substring 0 8 (builtins.hashString "sha256" self.narHash)}";

      package =
        pkgs:
        pkgs.callPackage ./nix/package.nix {
          src = self;
          inherit version gitRev;
        };
    in
    {
      packages = forAll (pkgs: rec {
        veyamoox = package pkgs;
        default = veyamoox;
      });

      overlays.default = final: _prev: { veyamoox = package final; };

      devShells = forAll (pkgs: {
        default = pkgs.mkShell { inputsFrom = [ (package pkgs) ]; };
      });
    };
}

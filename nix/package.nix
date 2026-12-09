{
  lib,
  stdenv,
  cmake,
  ninja,
  pkg-config,
  python3,
  glslang,
  directx-shader-compiler,
  addDriverRunpath,
  qt6,
  ffmpeg,
  vulkan-loader,
  pipewire,
  libpulseaudio,
  curl,
  src,
  version,
  gitRev ? "unknown",
}:

stdenv.mkDerivation {
  pname = "veyamoox";
  inherit version src;

  nativeBuildInputs = [
    cmake
    ninja
    pkg-config
    python3
    glslang
    directx-shader-compiler
    addDriverRunpath
    qt6.qtshadertools
    qt6.wrapQtAppsHook
  ];

  buildInputs = [
    qt6.qtbase
    qt6.qtdeclarative
    qt6.qtwayland
    qt6.qtsvg
    ffmpeg
    vulkan-loader
    pipewire
    libpulseaudio
    curl
  ];

  # the shader generators run during the build
  postPatch = ''
    patchShebangs third_party scripts
  '';

  cmakeFlags = [
    "-DVEYAMOOX_GIT_SHA=${gitRev}"
    "-DVEYAMOOX_TESTS=OFF"
  ];

  # libpipewire is loaded at run time (window / screen sources)
  qtWrapperArgs = [ "--prefix LD_LIBRARY_PATH : ${lib.makeLibraryPath [ pipewire vulkan-loader ]}" ];

  # NVENC / CUDA and the VA-API drivers come from the system's graphics driver
  postFixup = ''
    addDriverRunpath $out/bin/.veyamoox-wrapped
  '';

  meta = {
    description = "Low-latency capture-card viewer with GPU upscaling, frame generation and recording";
    homepage = "https://github.com/ilovealienz/VeyAmoox";
    license = lib.licenses.gpl3Plus;
    platforms = [ "x86_64-linux" ];
    mainProgram = "veyamoox";
  };
}

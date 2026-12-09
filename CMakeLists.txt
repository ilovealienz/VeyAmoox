cmake_minimum_required(VERSION 3.22)
project(veyamoox VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# Debug build: debug symbols, a log file, crash backtraces and its own settings file
option(VEYAMOOX_DEBUG_BUILD "Debug build" OFF)
if(NOT VEYAMOOX_GIT_SHA)
  execute_process(COMMAND git rev-parse --short=10 HEAD WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                  OUTPUT_VARIABLE VEYAMOOX_GIT_SHA OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
endif()
if(NOT VEYAMOOX_GIT_SHA)
  set(VEYAMOOX_GIT_SHA "unknown")
endif()

find_package(Vulkan REQUIRED)
# Newer Vulkan headers than the build systems ship (Ubuntu 24.04: 1.3.275), for VK_AMD_anti_lag, the cooperative
# matrix extensions and VK_EXT_shader_float8. Headers only; the loader and drivers are the user's.
include_directories(BEFORE SYSTEM "${CMAKE_CURRENT_SOURCE_DIR}/third_party/vulkan-headers/include")
find_package(PkgConfig REQUIRED)

# ---- Shaders: Veyra's original HLSL (shaders/veyra) + Linux-only passes (shaders), compiled to SPIR-V with DXC ----
set(VEYAMOOX_DXC_ROOT "" CACHE PATH "Directory with the DXC Linux release (bin/dxc, lib/libdxcompiler.so)")
find_program(VEYAMOOX_DXC dxc HINTS "${VEYAMOOX_DXC_ROOT}/bin" ENV DXC_ROOT)
if(NOT VEYAMOOX_DXC)
  message(FATAL_ERROR "dxc not found. Run scripts/fetch-dxc.sh and pass -DVEYAMOOX_DXC_ROOT=<dir>")
endif()
get_filename_component(_dxc_bin "${VEYAMOOX_DXC}" DIRECTORY)
get_filename_component(_dxc_root "${_dxc_bin}" DIRECTORY)
set(ORIG_SHADERS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/veyra")
file(GLOB ORIG_INCLUDES "${ORIG_SHADERS}/*.hlsli" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/*.hlsli")

set(SPV_DIR "${CMAKE_BINARY_DIR}/shaders")
set(SPV_OUTPUTS "")
function(veyamoox_spv out_name src_file)
  set(out "${SPV_DIR}/${out_name}.spv")
  add_custom_command(OUTPUT "${out}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${SPV_DIR}"
    COMMAND ${CMAKE_COMMAND} -E env "LD_LIBRARY_PATH=${_dxc_root}/lib"
            "${VEYAMOOX_DXC}" -spirv -fspv-target-env=vulkan1.1 -T cs_6_2 -E main -O3
            -fvk-use-dx-layout -fvk-t-shift 0 0 -fvk-u-shift 16 0 -fvk-b-shift 32 0 -fvk-s-shift 48 0
            -I "${ORIG_SHADERS}" ${ARGN} "${src_file}" -Fo "${out}"
    DEPENDS "${src_file}" ${ORIG_INCLUDES}
    COMMENT "dxc ${out_name}.spv" VERBATIM)
  list(APPEND SPV_OUTPUTS "${out}")
  set(SPV_OUTPUTS "${SPV_OUTPUTS}" PARENT_SCOPE)
endfunction()

foreach(s RgbToLinear AaLuma ScaleBlit)
  veyamoox_spv(${s} "${ORIG_SHADERS}/${s}.hlsl")
endforeach()
foreach(q 3 4 5)
  veyamoox_spv(AaFxaa${q} "${ORIG_SHADERS}/AaFxaa.hlsl" -DFXAA_PRESET=${q})
endforeach()
# SMAA 1x (iryoku/smaa, MIT, via Veyra / PushFPS) and the colour effects texture / clarity / dehaze (Veyra)
foreach(s AaSmaaEdges AaSmaaBlend ColorDetailReduce ColorDetailBlur ColorDetailApply)
  veyamoox_spv(${s} "${ORIG_SHADERS}/${s}.hlsl")
endforeach()
foreach(q MEDIUM HIGH ULTRA)
  veyamoox_spv(AaSmaaWeights${q} "${ORIG_SHADERS}/AaSmaaWeights.hlsl" -DSMAA_PRESET_${q})
endforeach()
foreach(s LxEnhance LxYuv LxLuma LxLkLevel LxMvFill LxDownscale LxMvSelect LxNlm LxTemporalNr LxP010 LxHdrRgb LxNv12 LxPqOut LxStatic LxDetail LxCrtGeom LxCrtLottes LxCrtEasymode LxZfastCrt LxZfastLcd LxPixelGrid LxDeflicker LxFit LxHudUpdate LxHudCompose LxAfmf LxInterp)
  veyamoox_spv(${s} "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${s}.hlsl")
endforeach()
# Snapdragon Game Super Resolution 1 (BSD-3-Clause)
veyamoox_spv(LxSgsr "${CMAKE_CURRENT_SOURCE_DIR}/shaders/LxSgsr.hlsl" -I "${CMAKE_CURRENT_SOURCE_DIR}/third_party/sgsr")
# NVIDIA Image Scaling (MIT)
veyamoox_spv(LxNis "${CMAKE_CURRENT_SOURCE_DIR}/shaders/LxNis.hlsl" -I "${CMAKE_CURRENT_SOURCE_DIR}/third_party/nis")
add_custom_target(veyamoox_shaders ALL DEPENDS ${SPV_OUTPUTS})


# ---- AMD FidelityFX SDK 1.1.4 framework + FSR 3.1.6 effect code from SDK 2.4.0 (MIT): FSR 3.1.6 upscaling + frame generation, Vulkan backend ----
# FidelityFX_SC.exe is Windows-only; ffx_sc_linux.py + ffx_reflect generate the same permutation headers here.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_program(VEYAMOOX_GLSLANG glslangValidator REQUIRED)
set(FFX_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/fidelityfx")
set(FFX_TOOLS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ffx_tools")
set(FFX_GEN_DIR "${CMAKE_BINARY_DIR}/ffx_shaders")
add_executable(ffx_reflect "${FFX_TOOLS}/ffx_reflect.c" "${FFX_TOOLS}/SPIRV-Reflect/spirv_reflect.c")
target_include_directories(ffx_reflect PRIVATE "${FFX_TOOLS}/SPIRV-Reflect")
set_target_properties(ffx_reflect PROPERTIES LINKER_LANGUAGE C)
file(GLOB_RECURSE FFX_SHADER_SOURCES "${FFX_DIR}/src/backends/vk/shaders/*.glsl" "${FFX_DIR}/include/FidelityFX/gpu/*.h")
add_custom_command(OUTPUT "${FFX_GEN_DIR}/stamp"
  COMMAND ${CMAKE_COMMAND} -E rm -rf "${FFX_GEN_DIR}"
  COMMAND "${FFX_TOOLS}/gen_ffx_shaders.sh" "${FFX_DIR}" "${FFX_GEN_DIR}" "$<TARGET_FILE:ffx_reflect>" "${VEYAMOOX_GLSLANG}"
  COMMAND ${CMAKE_COMMAND} -E touch "${FFX_GEN_DIR}/stamp"
  DEPENDS ffx_reflect ${FFX_SHADER_SOURCES} "${FFX_TOOLS}/gen_ffx_shaders.sh" "${FFX_TOOLS}/ffx_sc_linux.py"
  COMMENT "FidelityFX: generating Vulkan shader permutations" VERBATIM)
add_custom_target(ffx_shaders DEPENDS "${FFX_GEN_DIR}/stamp")
add_library(veyamoox_ffx STATIC
  ${FFX_DIR}/src/shared/ffx_assert.cpp ${FFX_DIR}/src/shared/ffx_breadcrumbs_list.cpp
  ${FFX_DIR}/src/shared/ffx_message.cpp ${FFX_DIR}/src/shared/ffx_object_management.cpp
  ${FFX_DIR}/src/components/fsr3upscaler/ffx_fsr3upscaler.cpp
  ${FFX_DIR}/src/components/frameinterpolation/ffx_frameinterpolation.cpp
  ${FFX_DIR}/src/components/opticalflow/ffx_opticalflow.cpp
  ${FFX_DIR}/src/backends/shared/blob_accessors/ffx_frameinterpolation_shaderblobs.cpp
  ${FFX_DIR}/src/backends/shared/blob_accessors/ffx_opticalflow_shaderblobs.cpp
  ${FFX_DIR}/src/backends/shared/ffx_shader_blobs.cpp
  ${FFX_DIR}/src/backends/shared/blob_accessors/ffx_fsr3upscaler_shaderblobs.cpp
  ${FFX_DIR}/src/backends/vk/ffx_vk.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/ffx_linux/ffx_linux_stubs.cpp)
add_dependencies(veyamoox_ffx ffx_shaders)
target_compile_definitions(veyamoox_ffx PRIVATE FFX_FSR3UPSCALER FFX_FI FFX_OF FFX_GCC)
target_compile_options(veyamoox_ffx PRIVATE -w -include "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ffx_linux/ffx_linux_compat.h")
target_include_directories(veyamoox_ffx PRIVATE "${FFX_DIR}/src/components" "${FFX_DIR}/src/shared" "${FFX_DIR}/src/backends/shared" "${FFX_GEN_DIR}")
target_include_directories(veyamoox_ffx PUBLIC "${FFX_DIR}/include" "${FFX_DIR}/include/FidelityFX/host" "${FFX_DIR}/include/FidelityFX/host/backends/vk")
target_link_libraries(veyamoox_ffx PUBLIC Vulkan::Vulkan)

# ---- Core (no Qt): Vulkan context + enhancement chain ----
find_package(Threads REQUIRED)
add_library(veyamoox_core STATIC third_party/smaa/SmaaLookupTables.cpp src/VkContext.cpp src/EnhanceChain.cpp src/GpuTimer.cpp src/Fsr4Upscaler.cpp src/FsrUpscaler.cpp src/FsrFrameGen.cpp src/MotionEstimator.cpp)
target_compile_definitions(veyamoox_core PUBLIC VEYAMOOX_GIT_SHA="${VEYAMOOX_GIT_SHA}" VEYAMOOX_VERSION="${PROJECT_VERSION}")
# MihawkGen's neural frame generation (GPL-3.0-or-later, third_party/mihawkgen/VEYAMOOX.md): its flow and mask are
# candidates in VeyAmoox's own interpolation, and it can make the in-between frames itself (Debug)
add_library(veyamoox_mihawkgen STATIC third_party/mihawkgen/src/fg_common.cpp third_party/mihawkgen/src/fg_vulkan.cpp
            third_party/mihawkgen/src/fg_neural.cpp third_party/mihawkgen/src/fg_splat.cpp)
target_include_directories(veyamoox_mihawkgen PUBLIC third_party/mihawkgen/include PRIVATE third_party/mihawkgen/src)
target_compile_definitions(veyamoox_mihawkgen PUBLIC FG_INPUT_LAYOUT=VK_IMAGE_LAYOUT_GENERAL)
target_compile_options(veyamoox_mihawkgen PRIVATE -w)
target_link_libraries(veyamoox_mihawkgen PUBLIC Vulkan::Vulkan)
target_link_libraries(veyamoox_core PUBLIC veyamoox_mihawkgen)
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/shaders")
configure_file(third_party/mihawkgen/models/network.fgw "${CMAKE_BINARY_DIR}/shaders/mihawkgen.fgw" COPYONLY)
if(VEYAMOOX_DEBUG_BUILD)
  target_compile_definitions(veyamoox_core PUBLIC VEYAMOOX_DEBUG_BUILD=1)
endif()
# CI: VeyAmoox's own code with AddressSanitizer + UndefinedBehaviorSanitizer (not the build tools, such as ffx_reflect)
option(VEYAMOOX_SANITIZE "Build VeyAmoox's code and tests with ASan + UBSan" OFF)
if(VEYAMOOX_SANITIZE)
  target_compile_options(veyamoox_core PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
  target_link_options(veyamoox_core PUBLIC -fsanitize=address,undefined)
endif()
target_include_directories(veyamoox_core PUBLIC src third_party/smaa)
target_link_libraries(veyamoox_core PUBLIC Vulkan::Vulkan veyamoox_ffx Threads::Threads)
target_compile_options(veyamoox_core PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ffx_linux/ffx_linux_compat.h")

# ---- Media engine (FFmpeg + PulseAudio/PipeWire), still Qt-free ----
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec libavutil libswscale libswresample)
pkg_check_modules(PULSE REQUIRED IMPORTED_TARGET libpulse-simple libpulse)
find_package(CURL REQUIRED)
# ---- RNNoise (Xiph, BSD-3): the microphone's noise suppression ----
add_library(veyamoox_rnnoise STATIC third_party/rnnoise/src/denoise.c third_party/rnnoise/src/rnn.c third_party/rnnoise/src/rnn_data.c
    third_party/rnnoise/src/rnn_reader.c third_party/rnnoise/src/celt_lpc.c third_party/rnnoise/src/kiss_fft.c third_party/rnnoise/src/pitch.c)
target_include_directories(veyamoox_rnnoise PUBLIC third_party/rnnoise/include PRIVATE third_party/rnnoise/src)
target_compile_options(veyamoox_rnnoise PRIVATE -w)
set_target_properties(veyamoox_rnnoise PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(veyamoox_rnnoise PRIVATE m)
add_library(veyamoox_media STATIC src/MediaEngine.cpp src/MicInput.cpp src/CaptureSource.cpp src/ContentProbe.cpp src/Recorder.cpp src/ScreenCast.cpp src/PulseDevices.cpp src/AudioMeter.cpp src/AvSync.cpp)
target_include_directories(veyamoox_media PUBLIC src)
# PipeWire (window/screen source): headers only, libpipewire-0.3 is loaded from the system at run time
pkg_check_modules(PIPEWIRE REQUIRED libpipewire-0.3)
target_include_directories(veyamoox_media PRIVATE ${PIPEWIRE_INCLUDE_DIRS})
target_link_libraries(veyamoox_media PRIVATE ${CMAKE_DL_LIBS})
target_link_libraries(veyamoox_media PUBLIC veyamoox_core PkgConfig::FFMPEG PkgConfig::PULSE Threads::Threads veyamoox_rnnoise)
find_package(Threads REQUIRED)

# ---- Application (Qt 6 / QML) ----
find_package(Qt6 6.4 REQUIRED COMPONENTS Core Gui Qml Quick Widgets Svg Network DBus)
qt_standard_project_setup()
qt_add_executable(veyamoox src/main.cpp src/PlayerBridge.cpp src/PlayerBridgeSetup.cpp src/PlayerBridge.h src/VideoItem.cpp src/VideoItem.h src/LiveVulkan.cpp src/LiveVulkan.h src/LosslessScaling.cpp src/ObsStream.cpp src/LosslessScaling.h src/LsfgInstall.cpp src/LsfgInstall.h src/Download.cpp src/Download.h src/Fsr4Addon.cpp src/Fsr4Addon.h src/DisplayVrr.cpp src/DisplayVrr.h src/FramePacingRepair.h src/CardName.cpp src/CardName.h src/ScreenCastPortal.cpp src/ScreenCastPortal.h src/Diagnostics.cpp src/Diagnostics.h src/PlayerBridgeDebug.cpp src/PlayerBridgeSignalTest.cpp src/LowLatency.cpp src/LowLatency.h)
# Qt Quick shaders for the HDR display output (Qt Shader Baker: qsb, package qt6-shader-baker)
find_program(VEYAMOOX_QSB qsb PATHS /usr/lib/qt6/bin /usr/lib/qt6/libexec ${QT6_INSTALL_PREFIX}/bin REQUIRED)
set(QSB_OUT "${CMAKE_BINARY_DIR}/qsb")
set(QSB_FILES "")
foreach(f pq_video hdr_window tint paused)
  add_custom_command(OUTPUT "${QSB_OUT}/${f}.frag.qsb"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${QSB_OUT}"
    COMMAND "${VEYAMOOX_QSB}" --glsl "100 es,120,150" -o "${QSB_OUT}/${f}.frag.qsb" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/qt/${f}.frag"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/qt/${f}.frag" COMMENT "qsb ${f}.frag" VERBATIM)
  list(APPEND QSB_FILES "${QSB_OUT}/${f}.frag.qsb")
  set_source_files_properties("${QSB_OUT}/${f}.frag.qsb" PROPERTIES QT_RESOURCE_ALIAS "shaders/${f}.frag.qsb")
endforeach()
qt_add_resources(veyamoox "hdrshaders" PREFIX "/" FILES ${QSB_FILES})
qt_add_resources(veyamoox "qml" PREFIX "/" FILES
  qml/qmldir qml/Theme.qml qml/Strings.js qml/Main.qml qml/Menu.qml qml/CaptureDialog.qml qml/IconButton.qml qml/VSlider.qml qml/Segmented.qml qml/ToggleSwitch.qml
  qml/icons/capture.svg qml/icons/play.svg qml/icons/pause.svg qml/icons/volume.svg qml/icons/mute.svg qml/icons/fullscreen.svg
  qml/icons/exitfs.svg qml/icons/sparkles.svg qml/icons/logo.svg
  qml/icons/picture.svg qml/icons/display.svg qml/icons/record.svg qml/icons/system.svg qml/icons/bug.svg
  qml/icons/home.svg qml/icons/power.svg qml/icons/close.svg
  qml/fonts/Inter-Black.ttf qml/fonts/Inter-SemiBold.ttf
  i18n/messages.json)
# NVIDIA Reflex needs the swapchain, which Qt creates: a small Vulkan layer loaded only into VeyAmoox adds the latency
# mode and present IDs there (src/vklayer). Built next to its manifest, installed to share/veyamoox/vklayer.
set(VKLAYER_DIR "${CMAKE_BINARY_DIR}/vklayer")
add_library(VkLayer_veyamoox_low_latency SHARED src/vklayer/veyamoox_low_latency_layer.cpp)
set_target_properties(VkLayer_veyamoox_low_latency PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${VKLAYER_DIR}"
  CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
configure_file(src/vklayer/VkLayer_veyamoox_low_latency.json.in "${VKLAYER_DIR}/VkLayer_veyamoox_low_latency.json" COPYONLY)
add_dependencies(veyamoox VkLayer_veyamoox_low_latency)
target_link_libraries(veyamoox PRIVATE veyamoox_media CURL::libcurl Qt6::Core Qt6::Gui Qt6::Qml Qt6::Quick Qt6::Widgets Qt6::Svg Qt6::Network Qt6::DBus)
add_dependencies(veyamoox veyamoox_shaders)

include(GNUInstallDirs)
install(TARGETS veyamoox RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(TARGETS VkLayer_veyamoox_low_latency LIBRARY DESTINATION ${CMAKE_INSTALL_DATADIR}/veyamoox/vklayer)
install(FILES "${VKLAYER_DIR}/VkLayer_veyamoox_low_latency.json" DESTINATION ${CMAKE_INSTALL_DATADIR}/veyamoox/vklayer)
install(DIRECTORY "${SPV_DIR}/" DESTINATION ${CMAKE_INSTALL_DATADIR}/veyamoox/shaders FILES_MATCHING PATTERN "*.spv" PATTERN "*.fgw")
install(FILES packaging/veyamoox.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES packaging/veyamoox.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
install(FILES packaging/veyamoox.metainfo.xml DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo)
install(FILES THIRD_PARTY_NOTICES_LINUX.md third_party/fidelityfx/LICENSE.txt DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/veyamoox)
install(FILES third_party/ffx_tools/SPIRV-Reflect/LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/veyamoox RENAME LICENSE.SPIRV-Reflect)

# ---- Tests and measuring tools (not installed) ----
option(VEYAMOOX_TESTS "Build the tests" ON)
if(VEYAMOOX_TESTS)
  add_executable(veyamoox-selftest src/selftest.cpp)
  target_link_libraries(veyamoox-selftest PRIVATE veyamoox_core)
  add_dependencies(veyamoox-selftest veyamoox_shaders)
  add_executable(veyamoox-rec-test src/rec_test.cpp)
  target_link_libraries(veyamoox-rec-test PRIVATE veyamoox_media veyamoox_rnnoise)
  add_executable(veyamoox-avsync-test src/avsync_test.cpp src/AvSync.cpp)
  add_executable(veyamoox-mjpeg-test src/mjpeg_test.cpp)
  target_link_libraries(veyamoox-mjpeg-test PRIVATE veyamoox_media)
  add_executable(veyamoox-capture-test src/capture_test.cpp)
  target_link_libraries(veyamoox-capture-test PRIVATE veyamoox_media)
  add_executable(veyamoox-probe-test src/probe_test.cpp src/ContentProbe.cpp)
  target_link_libraries(veyamoox-probe-test PRIVATE Threads::Threads)
  # frame generation quality (hold-out PSNR) and speed
  foreach(t upscale fg look live)
    add_executable(veyamoox-${t}-test src/${t}_test.cpp)
    target_link_libraries(veyamoox-${t}-test PRIVATE veyamoox_core)
    add_dependencies(veyamoox-${t}-test veyamoox_shaders)
  endforeach()
endif()

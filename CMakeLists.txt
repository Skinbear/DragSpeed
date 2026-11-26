cmake_minimum_required(VERSION 3.20)
project(DragSpeed VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Python3 REQUIRED COMPONENTS Interpreter)

set(AE_SDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/AfterEffectsSDK/Examples")
set(AE_HEADERS_DIR "${AE_SDK_ROOT}/Headers")
set(AE_UTIL_DIR    "${AE_SDK_ROOT}/Util")
set(AE_RES_DIR     "${AE_SDK_ROOT}/Resources")

set(DRAGSPEED_DIST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/dist/DragSpeed")
set(PIPL_GEN_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/scripts/generate_pipl_rc.py")

set(COMMON_INCLUDES
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${AE_HEADERS_DIR}"
    "${AE_HEADERS_DIR}/SP"
    "${AE_HEADERS_DIR}/Win"
    "${AE_RES_DIR}"
    "${AE_UTIL_DIR}"
)

set(COMMON_DEFINES
    MSWindows
    WIN32
    _WIN32
    _WIN64
    _WINDOWS
    UNICODE
    _UNICODE
    NOMINMAX
)

function(generate_ae_pipl MODE NAME_PREFIX OUT_RC_VAR)
    set(BIN_FILE "${CMAKE_CURRENT_BINARY_DIR}/${NAME_PREFIX}.bin")
    set(RC_FILE  "${CMAKE_CURRENT_BINARY_DIR}/${NAME_PREFIX}.rc")

    add_custom_command(
        OUTPUT "${BIN_FILE}" "${RC_FILE}"
        COMMAND "${Python3_EXECUTABLE}" "${PIPL_GEN_SCRIPT}" "${MODE}" "${BIN_FILE}" "${RC_FILE}"
        DEPENDS "${PIPL_GEN_SCRIPT}" "${CMAKE_CURRENT_SOURCE_DIR}/src/common/DragSpeedShared.h"
        COMMENT "Generating AE 2026 PiPL binary resource (${NAME_PREFIX})"
        VERBATIM
    )
    set(${OUT_RC_VAR} "${RC_FILE}" PARENT_SCOPE)
endfunction()

# ------------------------------------------------------------------------------
# Target 1: DragSpeed.aex (SmartFX Optical Flow & Motion Blur Retiming Effect)
# ------------------------------------------------------------------------------
generate_ae_pipl(effect DragSpeedEffectPiPL EFFECT_PIPL_RC)

# --- RIFE v4.6 AI frame interpolation (nihui/rife-ncnn-vulkan on Tencent/ncnn + Vulkan) ---
set(ncnn_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ncnn-install/lib/cmake/ncnn")
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
find_package(ncnn REQUIRED)

set(RIFE_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/rife-ncnn-vulkan/src")
set(RIFE_SHADER_HEADERS "")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/rife_shaders")
foreach(SHADER
        rife_preproc rife_postproc rife_preproc_tta rife_postproc_tta
        rife_flow_tta_avg rife_v2_flow_tta_avg rife_v4_flow_tta_avg
        rife_flow_tta_temporal_avg rife_v2_flow_tta_temporal_avg rife_v4_flow_tta_temporal_avg
        rife_out_tta_temporal_avg rife_v4_timestep rife_v4_timestep_tta
        warp warp_pack4 warp_pack8)
    set(SHADER_SRC "${RIFE_SRC_DIR}/${SHADER}.comp")
    set(SHADER_HDR "${CMAKE_CURRENT_BINARY_DIR}/rife_shaders/${SHADER}.comp.hex.h")
    add_custom_command(
        OUTPUT "${SHADER_HDR}"
        COMMAND ${CMAKE_COMMAND} -DSHADER_SRC=${SHADER_SRC} -DSHADER_COMP_HEADER=${SHADER_HDR}
                -P "${RIFE_SRC_DIR}/generate_shader_comp_header.cmake"
        DEPENDS "${SHADER_SRC}"
        WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/rife_shaders"
        COMMENT "Embedding RIFE shader ${SHADER}.comp"
        VERBATIM)
    list(APPEND RIFE_SHADER_HEADERS "${SHADER_HDR}")
endforeach()

add_library(DragSpeedEffect SHARED
    "${CMAKE_CURRENT_SOURCE_DIR}/src/DragSpeedEffect.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/interp/OpticalFlowEngine.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/interp/RifeEngine.cpp"
    "${RIFE_SRC_DIR}/rife.cpp"
    "${RIFE_SRC_DIR}/warp.cpp"
    ${RIFE_SHADER_HEADERS}
    "${AE_UTIL_DIR}/AEGP_SuiteHandler.cpp"
    "${AE_UTIL_DIR}/AEFX_SuiteHelper.c"
    "${AE_UTIL_DIR}/Smart_Utils.cpp"
    "${EFFECT_PIPL_RC}"
)

target_include_directories(DragSpeedEffect PRIVATE ${COMMON_INCLUDES}
    "${RIFE_SRC_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/rife_shaders")
target_compile_definitions(DragSpeedEffect PRIVATE ${COMMON_DEFINES})
target_link_libraries(DragSpeedEffect PRIVATE ncnn user32 gdi32 kernel32 version)

# Ship the RIFE v4.6 model next to the plug-in (RifeEngine loads DragSpeedModels/rife-v4.6)
add_custom_command(TARGET DragSpeedEffect POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/third_party/rife-ncnn-vulkan/models/rife-v4.6"
            "${DRAGSPEED_DIST_DIR}/DragSpeedModels/rife-v4.6")

set_target_properties(DragSpeedEffect PROPERTIES
    PREFIX ""
    OUTPUT_NAME "DragSpeed"
    SUFFIX ".aex"
    RUNTIME_OUTPUT_DIRECTORY "${DRAGSPEED_DIST_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${DRAGSPEED_DIST_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${DRAGSPEED_DIST_DIR}"
)

# ------------------------------------------------------------------------------
# Target 2: DragSpeedHook.aex (AEGP Playhead Middle-Drag Hook & Layer Manager)
# ------------------------------------------------------------------------------
generate_ae_pipl(aegp DragSpeedHookPiPL HOOK_PIPL_RC)

add_library(DragSpeedHook SHARED
    "${CMAKE_CURRENT_SOURCE_DIR}/src/DragSpeedAEGP.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/hook/TimelineHookWin32.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/hook/OverlayHUD.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/hook/RawMouseRecorder.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/retimer/SpeedRampMath.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/retimer/LayerTimeManager.cpp"
    "${AE_UTIL_DIR}/AEGP_SuiteHandler.cpp"
    "${HOOK_PIPL_RC}"
)

target_include_directories(DragSpeedHook PRIVATE ${COMMON_INCLUDES})
target_compile_definitions(DragSpeedHook PRIVATE ${COMMON_DEFINES})
target_link_libraries(DragSpeedHook PRIVATE user32 gdi32 kernel32 version)

set_target_properties(DragSpeedHook PROPERTIES
    PREFIX ""
    OUTPUT_NAME "DragSpeedHook"
    SUFFIX ".aex"
    RUNTIME_OUTPUT_DIRECTORY "${DRAGSPEED_DIST_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${DRAGSPEED_DIST_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${DRAGSPEED_DIST_DIR}"
)

if(NOT MSVC)
    foreach(TGT DragSpeedEffect DragSpeedHook)
        target_compile_options(${TGT} PRIVATE -O3 -Wno-pragma-pack -Wno-multichar -Wno-unused-function -fexceptions)
        target_link_options(${TGT} PRIVATE -static -Wl,--kill-at)
    endforeach()
else()
    foreach(TGT DragSpeedEffect DragSpeedHook)
        target_compile_options(${TGT} PRIVATE /O2 /EHsc /utf-8)
    endforeach()
endif()

# ------------------------------------------------------------------------------
# Offline interpolation quality/speed harness (not shipped, not in the default build):
#   cmake --build build --target test_interp   ->  build/interp_test/test_interp.exe
# ------------------------------------------------------------------------------
add_executable(test_interp EXCLUDE_FROM_ALL
    "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_interp.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/interp/OpticalFlowEngine.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/interp/RifeEngine.cpp"
    "${RIFE_SRC_DIR}/rife.cpp"
    "${RIFE_SRC_DIR}/warp.cpp"
    ${RIFE_SHADER_HEADERS})
target_include_directories(test_interp PRIVATE ${COMMON_INCLUDES}
    "${RIFE_SRC_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/rife_shaders")
target_compile_definitions(test_interp PRIVATE ${COMMON_DEFINES})
target_link_libraries(test_interp PRIVATE ncnn)
set_target_properties(test_interp PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/interp_test")
add_custom_command(TARGET test_interp POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/third_party/rife-ncnn-vulkan/models/rife-v4.6"
            "${CMAKE_CURRENT_BINARY_DIR}/interp_test/DragSpeedModels/rife-v4.6")
if(NOT MSVC)
    target_compile_options(test_interp PRIVATE -O3 -Wno-pragma-pack -Wno-multichar -fexceptions)
    target_link_options(test_interp PRIVATE -static)
endif()

# ------------------------------------------------------------------------------
# Installer: dist/DragSpeed_Setup.exe (embeds the plug-in files + Uninstall_DragSpeed.exe)
# ------------------------------------------------------------------------------
set(DS_INSTALLER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src/installer")
set(DS_DIST_DIR "${DRAGSPEED_DIST_DIR}")
set(DS_UNINSTALLER_EXE "${CMAKE_CURRENT_BINARY_DIR}/installer/Uninstall_DragSpeed.exe")
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/src/common/DragSpeedShared.h" _ds_ver_lines REGEX "#define DRAGSPEED_(MAJOR|MINOR|BUG)_VERSION")
foreach(_l ${_ds_ver_lines})
    if(_l MATCHES "MAJOR_VERSION +([0-9]+)")
        set(DS_VER_MAJOR ${CMAKE_MATCH_1})
    elseif(_l MATCHES "MINOR_VERSION +([0-9]+)")
        set(DS_VER_MINOR ${CMAKE_MATCH_1})
    elseif(_l MATCHES "BUG_VERSION +([0-9]+)")
        set(DS_VER_BUG ${CMAKE_MATCH_1})
    endif()
endforeach()

set(DS_RC_PREFIX "")
set(DS_FILE_DESC "DragSpeed Uninstaller")
configure_file("${DS_INSTALLER_DIR}/Setup.rc.in" "${CMAKE_CURRENT_BINARY_DIR}/installer/Uninstall.rc" @ONLY)
set(DS_RC_PREFIX "#define DS_SETUP_PAYLOAD")
set(DS_FILE_DESC "DragSpeed Setup")
configure_file("${DS_INSTALLER_DIR}/Setup.rc.in" "${CMAKE_CURRENT_BINARY_DIR}/installer/Setup.rc" @ONLY)

add_executable(DragSpeedUninstall WIN32
    "${DS_INSTALLER_DIR}/Setup.cpp"
    "${CMAKE_CURRENT_BINARY_DIR}/installer/Uninstall.rc")
target_compile_definitions(DragSpeedUninstall PRIVATE DS_UNINSTALLER UNICODE _UNICODE)
set_target_properties(DragSpeedUninstall PROPERTIES
    OUTPUT_NAME "Uninstall_DragSpeed"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/installer"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_CURRENT_BINARY_DIR}/installer")

add_executable(DragSpeedSetup WIN32
    "${DS_INSTALLER_DIR}/Setup.cpp"
    "${CMAKE_CURRENT_BINARY_DIR}/installer/Setup.rc")
target_compile_definitions(DragSpeedSetup PRIVATE DS_SETUP UNICODE _UNICODE)
add_dependencies(DragSpeedSetup DragSpeedEffect DragSpeedHook DragSpeedUninstall)
set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/installer/Setup.rc" PROPERTIES OBJECT_DEPENDS
    "${DRAGSPEED_DIST_DIR}/DragSpeed.aex;${DRAGSPEED_DIST_DIR}/DragSpeedHook.aex;${DS_UNINSTALLER_EXE};${DS_INSTALLER_DIR}/Setup.manifest")
set_target_properties(DragSpeedSetup PROPERTIES
    OUTPUT_NAME "DragSpeed_Setup"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/dist"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_CURRENT_SOURCE_DIR}/dist")

foreach(TGT DragSpeedUninstall DragSpeedSetup)
    target_include_directories(${TGT} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(${TGT} PRIVATE shell32 ole32 uuid advapi32 user32 gdi32 comctl32)
    if(NOT MSVC)
        target_compile_options(${TGT} PRIVATE -O2)
        target_link_options(${TGT} PRIVATE -static -municode -mwindows)
    else()
        target_compile_options(${TGT} PRIVATE /O2 /utf-8)
    endif()
endforeach()

# ------------------------------------------------------------------------------
# Offline unit tests of the drag -> keyframe math (not in the default build):
#   cmake --build build --target test_smooth test_curve   ->  build/tests/*.exe
# ------------------------------------------------------------------------------
foreach(TEST_NAME test_smooth test_curve)
    add_executable(${TEST_NAME} EXCLUDE_FROM_ALL
        "${CMAKE_CURRENT_SOURCE_DIR}/scripts/${TEST_NAME}.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/retimer/SpeedRampMath.cpp")
    target_include_directories(${TEST_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    set_target_properties(${TEST_NAME} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/tests")
    if(NOT MSVC)
        target_link_options(${TEST_NAME} PRIVATE -static)
    endif()
endforeach()

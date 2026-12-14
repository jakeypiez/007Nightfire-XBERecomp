# 007: Nightfire (original Xbox), statically recompiled

cmake_minimum_required(VERSION 3.25)
project(nightfire LANGUAGES C CXX)
if(WIN32)
    enable_language(RC)
elseif(APPLE)
    enable_language(OBJC OBJCXX)
    set(CMAKE_MACOSX_RPATH ON)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# the SDK: sdk/ here, two folders up inside the SDK's templates, a checkout beside this repository, else downloaded
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/sdk/cmake/XbeRecomp.cmake)
    set(SDK ${CMAKE_CURRENT_SOURCE_DIR}/sdk)
elseif(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/XbeRecomp.cmake)
    set(SDK ${CMAKE_CURRENT_SOURCE_DIR}/../..)
elseif(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/../XboxXBE-Recomp/cmake/XbeRecomp.cmake)
    set(SDK ${CMAKE_CURRENT_SOURCE_DIR}/../XboxXBE-Recomp)
else()
    include(FetchContent)
    FetchContent_Declare(xbe_sdk GIT_REPOSITORY https://github.com/TGP482/XboxXBE-Recomp.git GIT_TAG main)
    FetchContent_MakeAvailable(xbe_sdk)
    set(SDK ${xbe_sdk_SOURCE_DIR})
endif()
include(${SDK}/cmake/XbeRecomp.cmake)

include(cmake/image_module.cmake)

file(GLOB XBE_HOST_SOURCES CONFIGURE_DEPENDS src/*/*.cpp)
list(FILTER XBE_HOST_SOURCES EXCLUDE REGEX "/src/(game|driving|launcher)/")
if(NOT WIN32)
    list(FILTER XBE_HOST_SOURCES EXCLUDE REGEX "/src/d3d/(d3d11|d3d12)\\.cpp$")
endif()
# SDL's headers go to the gyro code and the compiler window too (SDL is linked LINK_ONLY on Windows)
set_source_files_properties(src/common/gyro.cpp src/app/game_code.cpp
                            PROPERTIES INCLUDE_DIRECTORIES "${sdl3_SOURCE_DIR}/include")
# src/d3d, src/dsound and src/audio replace the SDK's Direct3D, renderers, render thread, DirectSound and audio
# output; src/app and src/kernel its code builder, game check and relaunch, which go through nightfire; src/gpu
# its Vulkan loader, with what FSR calls
list(FILTER XBE_RUNTIME_SOURCES EXCLUDE REGEX "/(xdk/dsound|xdk/d3d8|gpu/d3d12|gpu/d3d11|gpu/vulkan|gpu/vulkan_api|gpu/backend_common|gpu/render_thread|audio/xaudio2|app/game_code|app/game_files|kernel/boot)\\.cpp$")

# AMD FSR 3, built from the open source AMD FSR SDK in third_party/fidelityfx with the glue in src/gpu/fsr; its
# shaders go to the FSR folder beside the exe, compiled when first used
set(FFX_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/fidelityfx)
file(GLOB_RECURSE FFX_SOURCES CONFIGURE_DEPENDS ${FFX_DIR}/*.cpp)
if(WIN32)
    set(FFX_DEFINES FFX_BACKEND_DX12 FFX_UPSCALER FFX_FRAMEGENERATION NOMINMAX)
else()
    # macOS/POSIX: Vulkan FSR 3 upscaler only (no DX12 or Win32 FrameGen swapchain)
    list(FILTER FFX_SOURCES EXCLUDE REGEX "/(dx12|framegeneration)/")
    set(FFX_DEFINES FFX_BACKEND_VK FFX_UPSCALER)
endif()
add_library(fidelityfx STATIC ${FFX_SOURCES})
target_include_directories(fidelityfx PRIVATE ${FFX_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/fsr
    ${CMAKE_CURRENT_SOURCE_DIR}/src)
if(WIN32)
    target_compile_definitions(fidelityfx PRIVATE FFX_UPSCALER FFX_FRAMEGENERATION NOMINMAX UNICODE _UNICODE
        _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_definitions(fidelityfx PRIVATE FFX_UPSCALER FFX_BACKEND_VK)
endif()
# ffx_message.cpp uses FFX_UNUSED without including the header that defines it
if(WIN32)
    target_compile_options(fidelityfx PRIVATE -w -include ${FFX_DIR}/api/internal/ffx_util.h)
else()
    target_compile_options(fidelityfx PRIVATE -w
        "SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/fsr/ffx_posix_compat.h"
        "SHELL:-include ${FFX_DIR}/api/internal/ffx_util.h")
endif()
target_link_libraries(fidelityfx PRIVATE Vulkan::Headers)

set(FFX_VK_SOURCES ${FFX_SOURCES})
list(FILTER FFX_VK_SOURCES INCLUDE REGEX "/vk/")
set_property(SOURCE ${FFX_VK_SOURCES} APPEND PROPERTY COMPILE_DEFINITIONS FFX_BACKEND_VK)
set_property(SOURCE ${FFX_VK_SOURCES} APPEND PROPERTY COMPILE_OPTIONS
    -include ${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/fsr/ffx_vulkan.h)

if(WIN32)
    # Direct3D 12's and Vulkan's backends in one build
    set(FFX_DX12_SOURCES ${FFX_SOURCES})
    list(FILTER FFX_DX12_SOURCES EXCLUDE REGEX "/vk/")
    set_property(SOURCE ${FFX_DX12_SOURCES} APPEND PROPERTY COMPILE_DEFINITIONS FFX_BACKEND_DX12)
    foreach(backend dx12 vk)
        string(TOUPPER ${backend} suffix)
        foreach(entry CreateBackend GetDevice GetResourceSizeFromDescription GetBackendContextGpuMemoryUsage)
            set_property(SOURCE ${FFX_DIR}/backend/${backend}/ffx_backends_${backend}.cpp APPEND PROPERTY
                COMPILE_DEFINITIONS ${entry}=${entry}${suffix})
        endforeach()
    endforeach()
    # the Vulkan frame generation swap chain's names its Direct3D 12 one has too
    set(FFX_VK_SWAPCHAIN_SOURCES ${FFX_VK_SOURCES})
    list(FILTER FFX_VK_SWAPCHAIN_SOURCES INCLUDE REGEX "/framegeneration/")
    foreach(name ffxProvider_Fsr3FrameGenerationSwapChain ffxWaitForPresents ffxFrameInterpolationUiComposition
            s_uiCompositionPipeline s_uiCompositionPremulPipeline s_debugPacingPipeline s_debugPacingFrameIndex)
        set_property(SOURCE ${FFX_VK_SWAPCHAIN_SOURCES} APPEND PROPERTY COMPILE_DEFINITIONS ${name}=${name}VK)
    endforeach()
else()
    foreach(entry CreateBackend GetDevice GetResourceSizeFromDescription GetBackendContextGpuMemoryUsage)
        set_property(SOURCE ${FFX_DIR}/backend/vk/ffx_backends_vk.cpp APPEND PROPERTY
            COMPILE_DEFINITIONS ${entry}=${entry}VK)
    endforeach()
endif()

file(GLOB FSR_GLUE_SOURCES CONFIGURE_DEPENDS src/gpu/fsr/*.cpp)
if(NOT WIN32)
    list(FILTER FSR_GLUE_SOURCES EXCLUDE REGEX "/vulkan_provider\\.cpp$")
endif()
list(APPEND XBE_HOST_SOURCES ${FSR_GLUE_SOURCES})
set_source_files_properties(src/gpu/fsr.cpp ${FSR_GLUE_SOURCES} PROPERTIES
    COMPILE_OPTIONS "-isystem;${FFX_DIR};-I${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/fsr" COMPILE_DEFINITIONS "${FFX_DEFINES}")
file(GLOB_RECURSE FSR_SHADERS RELATIVE ${FFX_DIR} CONFIGURE_DEPENDS
    ${FFX_DIR}/api/internal/gpu/*
    ${FFX_DIR}/upscalers/fsr3/include/gpu/*
    ${FFX_DIR}/upscalers/fsr3/internal/shaders/*
    ${FFX_DIR}/framegeneration/fsr3/include/gpu/*
    ${FFX_DIR}/framegeneration/fsr3/internal/shaders/*)
foreach(file ${FSR_SHADERS})
    configure_file(${FFX_DIR}/${file} ${CMAKE_BINARY_DIR}/FSR/shaders/${file} COPYONLY)
endforeach()
configure_file(${FFX_DIR}/license.txt ${CMAKE_BINARY_DIR}/FSR/license.txt COPYONLY)

# partitions as xbe_symbols wrote them into config/game.toml
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS config/game.toml)
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/config/game.toml)
    file(STRINGS config/game.toml GAME_PARTITIONS REGEX "^partitions *=")
    string(REGEX MATCH "[0-9]+" GAME_PARTITIONS "${GAME_PARTITIONS}")
endif()
# no config yet: build.bat writes it with xbe_symbols, the change reconfigures
if(NOT GAME_PARTITIONS)
    set(GAME_PARTITIONS 8)
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS config/driving.toml)
file(STRINGS config/driving.toml DRIVING_PARTITIONS REGEX "^partitions *=")
string(REGEX MATCH "[0-9]+" DRIVING_PARTITIONS "${DRIVING_PARTITIONS}")

# target name = GAME_EXE in build.bat, xbe = GAME_XBE
add_image_module(nightfire default.xbe game.toml ${GAME_PARTITIONS} game)
# the driving missions, a second engine the game launches as its own image
add_image_module(driving Driving.xbe driving.toml ${DRIVING_PARTITIONS} driving)
target_link_libraries(nightfire PRIVATE fidelityfx)
target_link_libraries(driving PRIVATE fidelityfx)

# nightfire starts either image's runtime
if(WIN32)
    add_executable(launcher WIN32 src/launcher/main.cpp)
    set_target_properties(launcher PROPERTIES OUTPUT_NAME nightfire)
    target_compile_definitions(launcher PRIVATE UNICODE _UNICODE)
    target_link_options(launcher PRIVATE -fuse-ld=lld)
    add_dependencies(launcher nightfire driving)

    # build_info.h for the version resource, rewritten only when the commit changes
    find_package(Git QUIET)
    set(BUILD_INFO ${CMAKE_CURRENT_BINARY_DIR}/build_info.h)
    add_custom_target(build_info
        COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_CURRENT_SOURCE_DIR} -DOUT=${BUILD_INFO} -DGIT=${GIT_EXECUTABLE}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/build_info.cmake
        BYPRODUCTS ${BUILD_INFO}
        VERBATIM)
    set_source_files_properties(src/common/version.rc PROPERTIES
        INCLUDE_DIRECTORIES ${CMAKE_CURRENT_BINARY_DIR} OBJECT_DEPENDS ${BUILD_INFO})
    target_sources(launcher PRIVATE src/common/version.rc)
    add_dependencies(launcher build_info)
else()
    add_executable(launcher src/launcher/main.cpp)
    set_target_properties(launcher PROPERTIES
        OUTPUT_NAME nightfire
        BUILD_RPATH "@loader_path"
        INSTALL_RPATH "@loader_path")
    add_dependencies(launcher nightfire driving)
    if(APPLE)
        target_link_libraries(launcher PRIVATE "-framework CoreFoundation")
    endif()
endif()

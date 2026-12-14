# The SDK's add_xbe_image (cmake/XbeRecomp.cmake) with a shared library in place of each image's executable:
# the image's runtime (<target>Runtime.dll / lib<target>Runtime.dylib), which nightfire loads, so one executable
# starts either image. The image's code still goes to <target>.dll / <target>.dylib, linked against the runtime's
# exports, and src/app/game_code.cpp builds it on the player's machine on first launch if not prebuilt.
function(add_image_module target xbe config partitions game_dir)
    set(GEN ${CMAKE_CURRENT_SOURCE_DIR}/generated/${game_dir})
    set(GEN_SOURCES ${GEN}/x86_func_mapping.cpp)
    math(EXPR last "${partitions} - 1")
    foreach(i RANGE ${last})
        list(APPEND GEN_SOURCES ${GEN}/x86_recomp.${i}.cpp)
    endforeach()
    file(GLOB configs CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/config/*.toml ${XBE_SDK_DIR}/xdk/*/*.toml)
    set(xbe_file ${CMAKE_CURRENT_SOURCE_DIR}/assets/${xbe})
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${xbe_file})

    if(WIN32)
        add_custom_command(
            OUTPUT ${GEN}/codegen.stamp
            BYPRODUCTS ${GEN_SOURCES} ${GEN}/x86_recomp_shared.h ${GEN}/image_symbols.h ${GEN}/hook_exports.h
                       ${GEN}/exports.def ${GEN}/imports.def ${GEN}/code.lib
            COMMAND xbe_recomp config/${config} --xdk ${XBE_SDK_DIR}/xdk
            COMMAND ${XBE_LLVM_BIN}/lld-link.exe /lib /machine:x64 /def:${GEN}/imports.def /out:${GEN}/code.lib
            COMMAND ${CMAKE_COMMAND} -E touch ${GEN}/codegen.stamp
            DEPENDS xbe_recomp ${configs} ${xbe_file}
            WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
            COMMENT "Recompiling ${xbe}"
            VERBATIM)
        add_custom_target(recompile_${target} DEPENDS ${GEN}/codegen.stamp)
        file(GLOB GAME_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/${game_dir}/*.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/${game_dir}/fpsfixes/*.cpp)
        # the xbe's SHA-1: the runtime checks the game it finds is the release it was made from
        file(SHA1 ${xbe_file} xbe_sha1)
        set(XBE_HASH ${CMAKE_CURRENT_BINARY_DIR}/${target}_xbe.cpp)
        file(CONFIGURE OUTPUT ${XBE_HASH} CONTENT "extern const char kImageSha1[] = \"${xbe_sha1}\";\n")
        add_library(${target} SHARED ${XBE_RUNTIME_SOURCES} ${XBE_HOST_SOURCES} ${GAME_SOURCES} ${XBE_IMGUI_SOURCES} ${XBE_HASH})
        add_dependencies(${target} recompile_${target} compiler_files)
        # the import library of what the runtime exports to the code DLL goes to the compiler folder
        set_target_properties(${target} PROPERTIES OUTPUT_NAME ${target}Runtime ARCHIVE_OUTPUT_DIRECTORY ${XBE_COMPILER_DIR})
        target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${XBE_SDK_DIR}/runtime ${GEN})
        target_include_directories(${target} SYSTEM PRIVATE ${imgui_SOURCE_DIR})
        target_compile_options(${target} PRIVATE -fno-strict-aliasing)
        target_compile_definitions(${target} PRIVATE UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS IMGUI_IMPL_VULKAN_NO_PROTOTYPES)
        target_link_libraries(${target} PRIVATE tomlplusplus::tomlplusplus Vulkan::Headers $<LINK_ONLY:SDL3::SDL3-static> d3d11
            d3d12 dxgi dxguid d3dcompiler xaudio2 ole32 windowscodecs dbghelp winmm dwmapi ws2_32)
        target_link_libraries(${target} PRIVATE ${GEN}/code.lib delayimp)
        target_link_options(${target} PRIVATE -fuse-ld=lld -g -Wl,/delayload:${target}.dll)
        # the Vulkan renderer's shader compiler beside nightfire.exe
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${XBE_DXC_DIR}/dxcompiler.dll ${XBE_DXC_DIR}/dxil.dll
                    $<TARGET_FILE_DIR:${target}>)

        # without a C runtime: the runtime passes on what the code calls
        add_library(${target}_code SHARED ${GEN_SOURCES})
        set_target_properties(${target}_code PROPERTIES OUTPUT_NAME ${target} CXX_EXTENSIONS OFF)
        set_source_files_properties(${GEN_SOURCES} PROPERTIES GENERATED TRUE)
        add_dependencies(${target}_code recompile_${target})
        target_include_directories(${target}_code PRIVATE ${XBE_SDK_DIR}/runtime ${GEN})
        target_include_directories(${target}_code SYSTEM PRIVATE ${XBE_SDK_DIR}/runtime/cpu/freestanding)
        target_compile_definitions(${target}_code PRIVATE X86_GAME_CODE)
        target_compile_options(${target}_code PRIVATE -fms-compatibility-version=19.40 -O2 -fno-strict-aliasing -nostdinc
            -nostdinc++ -w)
        target_link_libraries(${target}_code PRIVATE ${target})
        target_link_options(${target}_code PRIVATE -fuse-ld=lld -Wl,/noentry,/nodefaultlib,/opt:noicf
            -Wl,/def:${GEN}/exports.def)
        # a stamp from an earlier build on the first start would outrank this DLL
        add_custom_command(TARGET ${target}_code POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E rm -f ${XBE_COMPILER_DIR}/work/${target}/built.txt)
    else()
        # macOS / POSIX: supports building both with extracted assets/<xbe> and without assets (first-start compile)
        set(HAS_XBE FALSE)
        if(EXISTS ${xbe_file})
            set(HAS_XBE TRUE)
        endif()

        if(HAS_XBE)
            add_custom_command(
                OUTPUT ${GEN}/codegen.stamp
                BYPRODUCTS ${GEN_SOURCES} ${GEN}/x86_recomp_shared.h ${GEN}/image_symbols.h ${GEN}/hook_exports.h
                COMMAND xbe_recomp config/${config} --xdk ${XBE_SDK_DIR}/xdk
                COMMAND ${CMAKE_COMMAND} -E touch ${GEN}/codegen.stamp
                DEPENDS xbe_recomp ${configs} ${xbe_file}
                WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
                COMMENT "Recompiling ${xbe}"
                VERBATIM)
            file(SHA1 ${xbe_file} xbe_sha1)
        else()
            add_custom_command(
                OUTPUT ${GEN}/codegen.stamp
                BYPRODUCTS ${GEN}/image_symbols.h ${GEN}/hook_exports.h
                COMMAND xbe_recomp --headers-only config/${config} --xdk ${XBE_SDK_DIR}/xdk
                COMMAND ${CMAKE_COMMAND} -E touch ${GEN}/codegen.stamp
                DEPENDS xbe_recomp ${configs}
                WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
                COMMENT "Generating symbol headers for ${xbe} (no local XBE; code will compile on first start)"
                VERBATIM)
            set(xbe_sha1 "")
        endif()
        add_custom_target(recompile_${target} DEPENDS ${GEN}/codegen.stamp)

        file(GLOB GAME_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/${game_dir}/*.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/${game_dir}/fpsfixes/*.cpp)
        set(XBE_HASH ${CMAKE_CURRENT_BINARY_DIR}/${target}_xbe.cpp)
        file(CONFIGURE OUTPUT ${XBE_HASH} CONTENT "extern const char kImageSha1[] = \"${xbe_sha1}\";\n")

        add_library(${target} SHARED ${XBE_RUNTIME_SOURCES} ${XBE_HOST_SOURCES} ${GAME_SOURCES} ${XBE_IMGUI_SOURCES} ${XBE_HASH})
        add_dependencies(${target} recompile_${target} compiler_files)
        set_target_properties(${target} PROPERTIES
            OUTPUT_NAME ${target}Runtime
            BUILD_RPATH "@loader_path"
            INSTALL_RPATH "@loader_path")
        target_include_directories(${target} PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
            ${XBE_SDK_DIR}/runtime
            ${GEN}
            ${sdl3_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/third_party/dxc/include)
        target_include_directories(${target} SYSTEM PRIVATE ${imgui_SOURCE_DIR})
        target_compile_options(${target} PRIVATE -fno-strict-aliasing)
        target_compile_definitions(${target} PRIVATE IMGUI_IMPL_VULKAN_NO_PROTOTYPES)
        target_link_libraries(${target} PRIVATE tomlplusplus::tomlplusplus Vulkan::Headers SDL3::SDL3-static)
        if(APPLE)
            target_link_libraries(${target} PRIVATE
                "-framework Cocoa"
                "-framework IOKit"
                "-framework CoreFoundation"
                "-framework CoreGraphics"
                "-framework CoreText"
                "-framework ImageIO"
                "-framework QuartzCore"
                "-framework Metal"
                "-framework CoreAudio"
                "-framework AudioToolbox")
            # Export the exact set of host-overridden sub_* symbols so Mach-O game code dylibs leave them
            # undefined and bind directly to lib<target>Runtime.dylib via two-level namespace
            set(OVERRIDES_H "${XBE_COMPILER_DIR}/${target}Runtime.overrides.h")
            add_custom_command(TARGET ${target} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory ${XBE_COMPILER_DIR}
                COMMAND /bin/sh "${CMAKE_CURRENT_SOURCE_DIR}/scripts/gen_overrides_macos.sh" "$<TARGET_FILE:${target}>" "${OVERRIDES_H}"
                COMMENT "Generating Mach-O override header ${target}Runtime.overrides.h")
            if(XBE_DXC_DIR AND EXISTS "${XBE_DXC_DIR}/libdxcompiler.dylib")
                add_custom_command(TARGET ${target} POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${XBE_DXC_DIR}/libdxcompiler.dylib"
                            $<TARGET_FILE_DIR:${target}>)
            endif()
        endif()

        if(HAS_XBE)
            add_library(${target}_code SHARED ${GEN_SOURCES})
            set_target_properties(${target}_code PROPERTIES
                PREFIX ""
                OUTPUT_NAME ${target}
                CXX_EXTENSIONS OFF
                BUILD_RPATH "@loader_path"
                INSTALL_RPATH "@loader_path")
            set_source_files_properties(${GEN_SOURCES} PROPERTIES GENERATED TRUE)
            add_dependencies(${target}_code recompile_${target} ${target})
            target_include_directories(${target}_code PRIVATE ${XBE_SDK_DIR}/runtime ${GEN})
            target_compile_definitions(${target}_code PRIVATE X86_GAME_CODE)
            target_compile_options(${target}_code PRIVATE -O2 -fno-strict-aliasing -w
                "SHELL:-include ${XBE_COMPILER_DIR}/${target}Runtime.overrides.h")
            target_link_libraries(${target}_code PRIVATE ${target})
            add_custom_command(TARGET ${target}_code POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E rm -f ${XBE_COMPILER_DIR}/work/${target}/built.txt)
        endif()
    endif()
endfunction()

cmake_minimum_required(VERSION 3.28)
project(p5r_mods LANGUAGES C CXX ASM)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

set(DIST_DIR ${CMAKE_SOURCE_DIR}/dist)
set(WARNING_FLAGS -Wall -Wextra -Werror)

add_library(minhook STATIC
    third_party/minhook/src/buffer.c
    third_party/minhook/src/hook.c
    third_party/minhook/src/trampoline.c
    third_party/minhook/src/hde/hde64.c
)
target_include_directories(minhook PUBLIC third_party/minhook/include)

add_library(core STATIC
    core/hook.cpp
    core/image.cpp
    core/log.cpp
    core/log_file.cpp
    core/memory.cpp
    core/settings.cpp
)
target_include_directories(core PUBLIC ${CMAKE_SOURCE_DIR})
target_compile_options(core PRIVATE ${WARNING_FLAGS})
target_link_libraries(core PUBLIC minhook)

function(add_mod mod_id)
    cmake_parse_arguments(MOD "" "" "LIBRARIES" ${ARGN})
    set(mod_dir ${CMAKE_SOURCE_DIR}/mods/${mod_id})
    file(GLOB mod_sources CONFIGURE_DEPENDS ${mod_dir}/src/*.cpp ${mod_dir}/src/*.S)

    add_library(${mod_id}.code OBJECT ${mod_sources} core/mod_main.cpp)
    target_compile_options(${mod_id}.code PRIVATE ${WARNING_FLAGS})
    target_link_libraries(${mod_id}.code PUBLIC core ${MOD_LIBRARIES})

    add_library(${mod_id}.native SHARED $<TARGET_OBJECTS:${mod_id}.code>)
    target_link_libraries(${mod_id}.native PRIVATE ${mod_id}.code)
    target_link_options(${mod_id}.native PRIVATE -static -s)
    set_target_properties(${mod_id}.native PROPERTIES
        PREFIX ""
        OUTPUT_NAME ${mod_id}.native
        RUNTIME_OUTPUT_DIRECTORY ${DIST_DIR}/${mod_id}
    )

    add_custom_target(${mod_id}.shim ALL
        COMMAND dotnet build ${mod_dir}/${mod_id}.csproj -c Release -nologo -v quiet
        WORKING_DIRECTORY ${mod_dir}
        USES_TERMINAL
    )

    if(EXISTS ${CMAKE_SOURCE_DIR}/tests/install_check/main.cpp)
        add_executable(check.${mod_id} tests/install_check/main.cpp)
        target_link_libraries(check.${mod_id} PRIVATE ${mod_id}.code)
        target_link_options(check.${mod_id} PRIVATE -static -Wl,--image-base,0x10000000000)
        set_target_properties(check.${mod_id} PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/tests
        )
    endif()
endfunction()

add_mod(p5rpc.quietregen)
add_mod(p5rpc.setpalacesecurity)
add_mod(p5rpc.quietnavigator)
add_mod(p5rpc.confidanttoggles)
add_mod(p5rpc.removescreeneffects)
add_mod(p5rpc.noambushadvantage)
add_mod(p5rpc.performancefix LIBRARIES d3d11 winmm ntdll)

# WHY: the NVIDIA DLSS SDK may not be redistributed in the repository; the mod builds only when
# its headers and nvngx_dlss.dll were downloaded into third_party/dlss (see the mod README).
set(DLSS_SDK_DIR ${CMAKE_SOURCE_DIR}/third_party/dlss)
if(EXISTS ${DLSS_SDK_DIR}/include/nvsdk_ngx.h)
    add_mod(p5rpc.dlss LIBRARIES d3d11 d3dcompiler_47 advapi32)
    target_include_directories(p5rpc.dlss.code SYSTEM PRIVATE ${DLSS_SDK_DIR}/include)
    add_custom_command(TARGET p5rpc.dlss.native POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${DLSS_SDK_DIR}/nvngx_dlss.dll
                ${DIST_DIR}/p5rpc.dlss/nvngx_dlss.dll
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${CMAKE_SOURCE_DIR}/mods/p5rpc.dlss/LICENSE-Luma.txt
                ${DIST_DIR}/p5rpc.dlss/LICENSE-Luma.txt
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${CMAKE_SOURCE_DIR}/mods/p5rpc.dlss/LICENSE-FidelityFX.txt
                ${DIST_DIR}/p5rpc.dlss/LICENSE-FidelityFX.txt
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${DLSS_SDK_DIR}/LICENSE.txt
                ${DIST_DIR}/p5rpc.dlss/LICENSE-NVIDIA-DLSS.txt
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${CMAKE_SOURCE_DIR}/third_party/minhook/LICENSE.txt
                ${DIST_DIR}/p5rpc.dlss/LICENSE-MinHook.txt
    )
    if(EXISTS ${CMAKE_SOURCE_DIR}/tests/dlss_check/main.cpp)
        add_executable(check.dlss_frame tests/dlss_check/main.cpp)
        target_link_libraries(check.dlss_frame PRIVATE p5rpc.dlss.code)
        target_include_directories(check.dlss_frame SYSTEM PRIVATE ${DLSS_SDK_DIR}/include)
        target_link_options(check.dlss_frame PRIVATE -static -Wl,--image-base,0x10000000000)
        set_target_properties(check.dlss_frame PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/tests
        )
    endif()
endif()

# WHY: the Performance Probe is a local diagnostic kept out of the repository.
if(EXISTS ${CMAKE_SOURCE_DIR}/mods/p5rpc.perfprobe)
    add_mod(p5rpc.perfprobe LIBRARIES d3d11 winmm user32)
endif()

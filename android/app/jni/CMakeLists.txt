# Native build of the Android port: SDL3 (from source), libmain.so (the runtime, no game code) and
# libgame.so (the recompiled game, generated from the player's own disc on their PC).
#
# Configure-time inputs (passed by app/build.gradle from gradle properties):
#   T3B_ROOT  the repository root (default: three levels up)
#   T3B_GAME  the game id (default ULUS10567); the generated code is read from
#             ${T3B_ROOT}/build/${T3B_GAME}/gen and game_addrs.h / mods_gen.c from build/${T3B_GAME}
cmake_minimum_required(VERSION 3.22)
project(t3b_android C CXX)

get_filename_component(_def_root "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(T3B_ROOT "${_def_root}" CACHE PATH "repository root")
set(T3B_GAME "ULUS10567" CACHE STRING "game id")
set(RT   "${T3B_ROOT}/runtime/src/rt")
set(TP   "${T3B_ROOT}/runtime/third_party")
set(OUT  "${T3B_ROOT}/build/${T3B_GAME}")
set(DEPS "${T3B_ROOT}/android/deps")
file(READ "${T3B_ROOT}/android/VERSION" T3B_VERSION)   # the Android port has its own version (android/VERSION)
string(STRIP "${T3B_VERSION}" T3B_VERSION)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${T3B_ROOT}/android/VERSION")

# ---- SDL3 (shared, as SDLActivity expects libSDL3.so) ----
set(SDL_SHARED ON CACHE BOOL "" FORCE)
set(SDL_STATIC OFF CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory("${DEPS}/SDL3-3.4.20" SDL3 EXCLUDE_FROM_ALL)

# ---- libmain.so: the runtime ----
set(RT_SRCS
    recomp.c vfpu_interp.c hle.c hle_ext.c sched.c iso.c mpeg.c pgf.c gui.c audio.c savedata.c
    ctrl_server.c atrac_hle.c sas_hle.c twinstick.c mods.c cheats.c ge.c
    gpu_sdl3vk/sdl3vk.c gpu_sdl3vk/ge_gpu.c gpu_sdl3vk/texpack_ppsspp.c
    platform/win_compat.c platform/fiber_posix.c
    platform/android/driver_android.c platform/android/h264_android.c
    platform/android/osk_android.c platform/android/update_android.c
    platform/android/settings_android.c platform/android/eboot_jni.cpp)
list(TRANSFORM RT_SRCS PREPEND "${RT}/")

set(AT3_SRCS atrac atrac3 atrac3plus atrac3plusdec atrac3plusdsp get_bits compat fft mem)
list(TRANSFORM AT3_SRCS PREPEND "${TP}/at3_standalone/")
list(TRANSFORM AT3_SRCS APPEND ".cpp")

# Built as an OBJECT library so eboot_decrypt/shim/Common/Log.h stays isolated from at3_shim/Common/Log.h.
set(ED_DIR "${TP}/eboot_decrypt")
set(ED_KIRK AES SHA1 bn ec kirk_engine amctrl)
list(TRANSFORM ED_KIRK PREPEND "${ED_DIR}/libkirk/")
list(TRANSFORM ED_KIRK APPEND ".c")
add_library(eboot_decrypt OBJECT ${ED_KIRK} "${ED_DIR}/eboot_decrypt.cpp" "${ED_DIR}/PrxDecrypter.cpp")
set_target_properties(eboot_decrypt PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(eboot_decrypt PRIVATE "${ED_DIR}/shim" "${ED_DIR}")
target_compile_definitions(eboot_decrypt PRIVATE T3B_EBOOT_NO_MAIN _GNU_SOURCE)
target_compile_options(eboot_decrypt PRIVATE -O2 -w
                       $<$<COMPILE_LANGUAGE:C>:-std=gnu11>
                       $<$<COMPILE_LANGUAGE:CXX>:-std=c++17>)

add_library(main SHARED ${RT_SRCS} ${AT3_SRCS} "${RT}/at3_bridge.cpp"
            "${TP}/xbrz/xbrz.cpp" "${TP}/xbrz/xbrz_c.cpp"
            $<TARGET_OBJECTS:eboot_decrypt>)
target_include_directories(main PRIVATE "${RT}" "${RT}/platform" "${OUT}" "${DEPS}"
                           "${TP}/at3_standalone" "${TP}/at3_shim" "${ED_DIR}")
target_compile_definitions(main PRIVATE SR_SDL3VK _GNU_SOURCE SR_VERSION="${T3B_VERSION}")
# The runtime (GE, T&L, ATRAC3+, xBRZ) is a large share of the frame: -O3, tuned for the big
# cores of current phones (-mtune only schedules; the code still runs on any ARMv8-A).
set(T3B_RT_OPT -O3 -fno-math-errno -mtune=cortex-x1 -fomit-frame-pointer -ffp-contract=fast)
target_compile_options(main PRIVATE ${T3B_RT_OPT} -w
                       $<$<COMPILE_LANGUAGE:C>:-std=gnu11>
                       $<$<COMPILE_LANGUAGE:CXX>:-std=c++17>)
target_link_libraries(main PRIVATE SDL3::SDL3-shared vulkan android log mediandk aaudio m dl)
# 16 KB page devices (Android 15+): keep segments aligned
target_link_options(main PRIVATE "-Wl,-z,max-page-size=16384")

# ---- libgame.so: the recompiled game code + glue + code mods ----
# T3B_NO_GAME=ON (publishable APK, scripts/android_build.ps1 -Publish): no game code in the APK;
# the phone builds libgame.so itself from the player's disc (ImportActivity).
option(T3B_NO_GAME "build the APK without the game code" OFF)
if(NOT T3B_NO_GAME)
file(GLOB GEN_SRCS "${OUT}/gen/recomp_*.c")
if(NOT GEN_SRCS)
    message(FATAL_ERROR "No generated game code in ${OUT}/gen. Run scripts/android_build.ps1 "
                        "(or scripts/build.sh) with your disc image first.")
endif()
add_library(game SHARED ${GEN_SRCS} "${RT}/game_glue.c" "${OUT}/mods_gen.c")
target_include_directories(game PRIVATE "${RT}" "${RT}/platform" "${OUT}" "${OUT}/gen")
target_compile_definitions(game PRIVATE SR_SDL3VK SR_GAME_DLL SR_NO_TRACE)   # no per-instruction debug hooks on the phone (recomp.h)
# the generated chunks are huge (the Windows build uses -O1 for compile time); on a phone the game
# code is a third of the frame, so T3B_GAME_OPT defaults to -O2. Sibling calls keep guest tail
# calls flat; no strict aliasing for the generated memory accesses.
set(T3B_GAME_OPT "-O2" CACHE STRING "optimization level of the generated game code")
target_compile_options(game PRIVATE ${T3B_GAME_OPT} -fno-strict-aliasing -foptimize-sibling-calls -fno-math-errno -w -std=gnu11
                       -include "${RT}/platform/win_compat.h")
target_link_options(game PRIVATE "-Wl,-z,max-page-size=16384")
endif()

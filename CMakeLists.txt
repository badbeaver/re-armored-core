cmake_minimum_required(VERSION 3.25)
# Windows: the C/C++ runtime built in too, so the program needs no Visual C++ redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
project(re_armored_core C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)

if(NOT MSVC)
  # clang-cl and MSVC never assume that differently typed pointers point at different
  # memory, and the code was written and tested with that.
  add_compile_options(-fno-strict-aliasing)
  # One file that does not depend on the C++ runtime of the PC it was built on.
  add_link_options(-static-libgcc $<$<LINK_LANGUAGE:CXX>:-static-libstdc++>)
endif()

include(cmake/libs.cmake)

# Watch build (preset clang-cl-watch): every game store can be reported, see
# AC_WATCH in src/runtime/diag.c. Slower; only for finding game variables.
option(ACRECOMP_WATCH "Report game stores to watched addresses" OFF)
if(ACRECOMP_WATCH)
  add_compile_definitions(RC_WATCH)
endif()

# Recompiled game code of one disc (config/<disc>/). Generated from the user's disc by
# tools/recompile.py into src/recomp/generated/<disc> (git-ignored); see README.
set(ACRECOMP_DISC "ac1-eu" CACHE STRING "The disc to build for: a folder in config/")
set(RECOMP_DIR ${CMAKE_SOURCE_DIR}/src/recomp/generated/${ACRECOMP_DISC})
file(GLOB RECOMP_SOURCES CONFIGURE_DEPENDS ${RECOMP_DIR}/*.c)
if(NOT RECOMP_SOURCES)
  message(FATAL_ERROR "No recompiled sources in ${RECOMP_DIR}. Run tools/recompile.py ${ACRECOMP_DISC} first (see README).")
endif()

add_library(recomp_game STATIC ${RECOMP_SOURCES})
target_include_directories(recomp_game PUBLIC ${CMAKE_SOURCE_DIR}/src/runtime ${RECOMP_DIR})
if(CMAKE_C_COMPILER_ID MATCHES "Clang")
  # Generated code: labels and the register alias are not always used.
  target_compile_options(recomp_game PRIVATE -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable -Wno-tautological-compare)
endif()

add_library(runtime STATIC
  src/runtime/runtime.c src/runtime/sched_irq.c src/runtime/bios.c src/runtime/io.c
  src/runtime/dma.c src/runtime/gpu.c src/runtime/cdrom.c src/runtime/gte.c
    src/runtime/mdec.c src/runtime/memcard.c src/runtime/spu.c src/runtime/diag.c src/runtime/input.c src/runtime/aim.c src/runtime/host.c src/runtime/glr.c
    src/runtime/wshud.c
    src/runtime/marker.c
    src/runtime/discord.c
    src/runtime/interp.c
    src/runtime/overlay.cpp)
target_link_libraries(runtime PUBLIC recomp_game SDL3::SDL3 imgui::imgui)
target_compile_definitions(runtime PRIVATE _CRT_SECURE_NO_WARNINGS)

add_executable(acrecomp src/main.c)
target_link_libraries(acrecomp PRIVATE runtime SDL3::SDL3)

# The one to play with: no console window, finds the disc by itself.
add_executable(player WIN32 src/main.c)
set_target_properties(player PROPERTIES OUTPUT_NAME "Armored Core")
target_compile_definitions(player PRIVATE ACRECOMP_PLAYER)
target_link_libraries(player PRIVATE runtime SDL3::SDL3)

# Gamepad mapping test against an SDL virtual gamepad (no hardware needed).
add_executable(input_test tests/input_test.c src/runtime/input.c)
target_include_directories(input_test PRIVATE src/runtime)
target_link_libraries(input_test PRIVATE SDL3::SDL3)

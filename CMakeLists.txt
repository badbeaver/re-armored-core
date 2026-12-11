cmake_minimum_required(VERSION 3.25)
project(armored_core_recomp C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)

find_package(SDL3 CONFIG REQUIRED)

add_executable(acrecomp src/main.c)
target_link_libraries(acrecomp PRIVATE SDL3::SDL3)

# Copy SDL3.dll next to the executable.
add_custom_command(TARGET acrecomp POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_RUNTIME_DLLS:acrecomp> $<TARGET_FILE_DIR:acrecomp>
  COMMAND_EXPAND_LISTS)

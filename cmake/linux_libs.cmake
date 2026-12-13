# SDL3 and Dear ImGui on Linux: built from their released sources into the program, in the
# versions vcpkg gives the Windows build (vcpkg would also build all of X11 and Wayland
# here). SDL uses the headers of the installed system and loads the system's own window
# and sound libraries when the game starts, so a PC without one of them still works.
include(FetchContent)
set(SDL_SHARED OFF)
set(SDL_STATIC ON)
set(SDL_TEST_LIBRARY OFF)
set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
FetchContent_Declare(SDL3
  URL https://github.com/libsdl-org/SDL/archive/refs/tags/release-3.4.22.tar.gz
  URL_HASH SHA512=91d24360f561e18ad194620300a32cf741ce026a34849cbd284b4e23cfa72ea50ed7a3fcc783e190751a16897623ae75bd52f492fcffc4865cf1c323a40432b5
  EXCLUDE_FROM_ALL)
FetchContent_Declare(imgui
  URL https://github.com/ocornut/imgui/archive/refs/tags/v1.93.1.tar.gz
  URL_HASH SHA512=50019f2d4681795dd290ef9ee009488e96022ea2e27409d24d5308bda03d2304b9547837fdd7baa806b23edc0f88f350a411d18fcc59d3954693cf6040d8a53f)
FetchContent_MakeAvailable(SDL3 imgui)

add_library(imgui STATIC
  ${imgui_SOURCE_DIR}/imgui.cpp ${imgui_SOURCE_DIR}/imgui_draw.cpp
  ${imgui_SOURCE_DIR}/imgui_tables.cpp ${imgui_SOURCE_DIR}/imgui_widgets.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp)
target_include_directories(imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
target_link_libraries(imgui PUBLIC SDL3::SDL3 ${CMAKE_DL_LIBS})
add_library(imgui::imgui ALIAS imgui)

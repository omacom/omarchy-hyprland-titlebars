cmake_minimum_required(VERSION 3.27)

project(omarchy-hyprland-titlebars
  DESCRIPTION "Titlebars for Omarchy's floating workspace mode"
  VERSION 0.1.0
  LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 23)

set(SRC main.cpp barDeco.cpp frameDeco.cpp BarPassElement.cpp appName.cpp decorationMode.cpp trafficLight.cpp)

# Built as titlebars.so (no lib prefix). Omarchy loads it from the fixed path
# /usr/lib/omarchy-hyprland-titlebars/titlebars.so. The Hyprland-facing plugin
# name stays "hyprbars" so the hl.plugin.hyprbars Lua namespace is unchanged.
add_library(titlebars SHARED ${SRC})
set_target_properties(titlebars PROPERTIES PREFIX "")
# Hyprland exposes inline globals through its headers, so whole-library hidden
# visibility breaks the host API. Our own types/globals have unique OmarchyFloating names.
target_compile_options(titlebars PRIVATE -fno-gnu-unique)

find_package(PkgConfig REQUIRED)
pkg_check_modules(cairo REQUIRED IMPORTED_TARGET cairo)
pkg_check_modules(deps REQUIRED IMPORTED_TARGET
  fontconfig
  hyprland
  hyprgraphics
  libdrm
  libinput
  libudev
  pangocairo
  pixman-1
  wayland-server
  xkbcommon
)
target_link_libraries(titlebars PRIVATE rt PkgConfig::deps)

install(TARGETS titlebars LIBRARY DESTINATION lib/omarchy-hyprland-titlebars)

include(CTest)
if(BUILD_TESTING)
  add_executable(traffic_light_test tests/traffic_light_test.cpp trafficLight.cpp)
  target_include_directories(traffic_light_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(traffic_light_test PRIVATE PkgConfig::cairo)
  add_test(NAME traffic_light_test COMMAND traffic_light_test)
endif()

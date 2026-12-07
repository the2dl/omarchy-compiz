cmake_minimum_required(VERSION 3.27)

project(omarchy-compiz
    DESCRIPTION "Compiz-style GLSL open/close window effects for Hyprland"
    VERSION 1.1.1
    LANGUAGES CXX
)

# Hyprland itself is built as C++26; the plugin must match its ABI.
set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(deps REQUIRED IMPORTED_TARGET
    hyprland
    libdrm
    libinput
    libudev
    pangocairo
    pixman-1
    wayland-server
    xkbcommon
)

add_library(omarchy-compiz SHARED
    src/main.cpp
    src/FxRenderer.cpp
    src/FadeoutAccess.cpp
)
set_target_properties(omarchy-compiz PROPERTIES PREFIX "" OUTPUT_NAME "omarchy-compiz")
target_compile_options(omarchy-compiz PRIVATE -fPIC -Wall -Wno-unused-parameter)
# Without this GCC marks template statics STB_GNU_UNIQUE and the .so can never
# be dlclose()d, so `hyprctl plugin unload` would silently keep the old code.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(omarchy-compiz PRIVATE --no-gnu-unique)
endif()
target_link_libraries(omarchy-compiz PRIVATE rt PkgConfig::deps)

set(OMARCHY_COMPIZ_INSTALL_DIR "$ENV{HOME}/.local/lib/hyprland" CACHE PATH "Where `make install` puts omarchy-compiz.so")
install(TARGETS omarchy-compiz LIBRARY DESTINATION "${OMARCHY_COMPIZ_INSTALL_DIR}")

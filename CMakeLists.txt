# Bendr — realtime pitch / formant / spectral-freeze effect.
#
# Built entirely from public `pulp::signal` primitives and consumed through an
# INSTALLED Pulp SDK via find_package(Pulp CONFIG), exactly as any third-party
# product would. No Pulp source tree is required to build this repo.
cmake_minimum_required(VERSION 3.24)
project(bendr VERSION 0.1.0 LANGUAGES C CXX)

if(APPLE)
    enable_language(OBJC)
    enable_language(OBJCXX)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# Point at an installed SDK: -DPULP_SDK_PREFIX=$HOME/pulp-sdk (the default).
set(PULP_SDK_PREFIX "$ENV{HOME}/pulp-sdk" CACHE PATH "Installed Pulp SDK prefix")
list(APPEND CMAKE_PREFIX_PATH "${PULP_SDK_PREFIX}")

find_package(Pulp CONFIG REQUIRED)

# The SDK exports namespaced Pulp:: targets; older trees used pulp::.
foreach(_c format view canvas signal audio state)
    if(TARGET Pulp::${_c} AND NOT TARGET pulp::${_c})
        add_library(pulp::${_c} ALIAS Pulp::${_c})
    endif()
endforeach()

pulp_add_plugin(Bendr
    FORMATS           VST3 AU CLAP Standalone
    SOURCES           src/reference_view.cpp
    PLUGIN_NAME       "Bendr"
    BUNDLE_ID         "com.pulp.bendr"
    MANUFACTURER      "Pulp"
    VERSION           "${PROJECT_VERSION}"
    CATEGORY          Effect
    PLUGIN_CODE       "Bnd2"
    MANUFACTURER_CODE "Pulp"
    ACCEPTS_MIDI
)

# create_view() pulls in the view + canvas stack; sources include from src/.
if(TARGET Bendr_Core)
    target_include_directories(Bendr_Core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(Bendr_Core PUBLIC Pulp::view Pulp::canvas)
endif()

# Headless editor capture (README screenshot + a visual check before shipping).
add_executable(bendr-ui-screenshot tools/ui_screenshot.cpp)
target_link_libraries(bendr-ui-screenshot PRIVATE Pulp::format Pulp::view Pulp::canvas)
target_include_directories(bendr-ui-screenshot PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_sources(bendr-ui-screenshot PRIVATE src/reference_view.cpp)

enable_testing()

# The CLAP bundle must dlopen cleanly — the cheapest proof the plugin links.
if(APPLE AND TARGET Bendr_CLAP)
    add_test(NAME clap-dlopen-Bendr COMMAND python3 -c
        "import ctypes; ctypes.CDLL('${CMAKE_BINARY_DIR}/CLAP/Bendr.clap/Contents/MacOS/Bendr')")
    set_tests_properties(clap-dlopen-Bendr PROPERTIES LABELS "validation;clap" TIMEOUT 30)
endif()

cmake_minimum_required(VERSION 3.22)
project(firefox-cpp VERSION 130.0 LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

option(BUILD_HEADLESS "Сборка консольного браузера (headless)" ON)
option(BUILD_FULL_BROWSER "Сборка графического браузера" ON)
option(BUILD_TESTS "Сборка набора тестов" ON)
option(USE_SANITIZERS "Включить AddressSanitizer и UBSan в режиме Debug" ON)

# Общие флаги предупреждений и санитайзеров
add_library(ffcpp_warnings INTERFACE)
target_compile_features(ffcpp_warnings INTERFACE cxx_std_20)
target_compile_options(ffcpp_warnings INTERFACE
    $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra -Wpedantic>
)

if(USE_SANITIZERS AND CMAKE_BUILD_TYPE STREQUAL "Debug")
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=address,undefined)
endif()

# Поиск системных зависимостей (OpenSSL, zlib, X11, FreeType — опционально)
find_package(OpenSSL QUIET)
find_package(ZLIB QUIET)
find_package(X11 QUIET)
find_package(Freetype QUIET)
find_package(Threads REQUIRED)

# Подсистемы подключаются по мере полной чистой реализации без заглушек
set(FFCPP_SUBMODULES
    platform
    network
    security
    storage
    media
    wasm
    style
    dom
    js
    layout
    webrender
    compositor
    ipc
    widget
    chrome
    devtools
    extensions
    headless
    browser
)

foreach(submod IN LISTS FFCPP_SUBMODULES)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/${submod}/CMakeLists.txt")
        add_subdirectory("src/${submod}")
    endif()
endforeach()

enable_testing()
if(BUILD_TESTS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
    add_subdirectory(tests)
endif()

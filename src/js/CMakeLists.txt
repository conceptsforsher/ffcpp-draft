# Библиотека JavaScript-движка (архитектура SpiderMonkey) и WebIDL-моста к DOM

add_library(js STATIC
    bigint.cpp
    value.cpp
    frontend.cpp
    vm.cpp
    builtins.cpp
    intl_and_modern_builtins.cpp
    dom_bridge.cpp
    web_apis.cpp
    web_workers_apis.cpp
    streams_xhr_sse.cpp
    modern_platform_apis.cpp
)

target_include_directories(js
    PUBLIC
        ${CMAKE_SOURCE_DIR}/src
)

target_link_libraries(js
    PUBLIC
        dom
        media
        network
        platform
        security
        storage
        wasm
    PRIVATE
        ffcpp_warnings
)

if(ZLIB_FOUND)
    target_link_libraries(js PUBLIC ZLIB::ZLIB)
    target_compile_definitions(js PUBLIC FFCPP_HAS_ZLIB=1)
endif()

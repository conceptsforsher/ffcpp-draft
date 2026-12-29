# Библиотека JavaScript-движка (архитектура SpiderMonkey) и WebIDL-моста к DOM

add_library(js STATIC
    value.cpp
    frontend.cpp
    vm.cpp
    builtins.cpp
    intl_and_modern_builtins.cpp
    dom_bridge.cpp
    web_apis.cpp
    web_workers_apis.cpp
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

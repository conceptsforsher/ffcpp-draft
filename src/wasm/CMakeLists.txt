# Движок WebAssembly 1.0 (аналог js/src/wasm/ в SpiderMonkey / Firefox)
add_library(wasm STATIC
    wasm_engine.cpp
    wat_assembler.cpp
)

target_include_directories(wasm PUBLIC
    ${CMAKE_SOURCE_DIR}/src
)

target_link_libraries(wasm PUBLIC
    ffcpp_warnings
)

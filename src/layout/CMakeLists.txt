# Библиотека движка вёрстки Gecko Layout (аналог layout/)

add_library(layout STATIC
    layout_engine.cpp
    svg_renderer.cpp
)

target_include_directories(layout
    PUBLIC
        ${CMAKE_SOURCE_DIR}/src
)

target_link_libraries(layout
    PUBLIC
        dom
        webrender
    PRIVATE
        ffcpp_warnings
)

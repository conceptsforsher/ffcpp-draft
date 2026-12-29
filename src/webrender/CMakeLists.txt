# Библиотека WebRender и программного растеризатора SWGL (аналог gfx/wr/)

add_library(webrender STATIC
    swgl.cpp
    renderer.cpp
    image_decoder.cpp
)

target_include_directories(webrender
    PUBLIC
        ${CMAKE_SOURCE_DIR}/src
)

target_link_libraries(webrender
    PUBLIC
        ZLIB::ZLIB
    PRIVATE
        ffcpp_warnings
)

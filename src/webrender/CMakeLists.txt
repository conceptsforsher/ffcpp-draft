# Библиотека WebRender и программного растеризатора SWGL (аналог gfx/wr/)

add_library(webrender STATIC
    swgl.cpp
    renderer.cpp
    image_decoder.cpp
    font_engine.cpp
    pdf_export.cpp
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

if(Freetype_FOUND)
    target_link_libraries(webrender PUBLIC Freetype::Freetype)
    target_compile_definitions(webrender PUBLIC FFCPP_HAS_FREETYPE=1)
endif()

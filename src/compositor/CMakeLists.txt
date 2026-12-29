# Библиотека композитора APZ, VSync и тройной буферизации (аналог gfx/layers/)

add_library(compositor STATIC
    compositor.cpp
)

target_include_directories(compositor
    PUBLIC
        ${CMAKE_SOURCE_DIR}/src
)

target_link_libraries(compositor
    PUBLIC
        layout
        webrender
    PRIVATE
        ffcpp_warnings
)

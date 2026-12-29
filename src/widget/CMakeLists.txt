# Библиотека оконного слоя (Headless + X11) и UI-виджетов (аналог widget/)

add_library(widget STATIC
    widget.cpp
)

target_include_directories(widget
    PUBLIC
        ${CMAKE_SOURCE_DIR}/src
)

target_link_libraries(widget
    PUBLIC
        webrender
    PRIVATE
        ffcpp_warnings
)

if(X11_FOUND)
    target_compile_definitions(widget PUBLIC FFCPP_HAS_X11=1)
    target_include_directories(widget PRIVATE ${X11_INCLUDE_DIR})
    target_link_libraries(widget PRIVATE ${X11_LIBRARIES})
endif()

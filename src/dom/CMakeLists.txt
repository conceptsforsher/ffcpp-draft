# Библиотека DOM и парсера HTML5 (аналог dom/ + parser/html/ из Gecko)

add_library(dom STATIC
    dom.cpp
    html_parser.cpp
    a11y_tree.cpp
    forms.cpp
)

target_include_directories(dom
    PUBLIC
        ${CMAKE_SOURCE_DIR}/src
)

target_link_libraries(dom
    PUBLIC
        style
    PRIVATE
        ffcpp_warnings
)

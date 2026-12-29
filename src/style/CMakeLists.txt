# CSS-движок Stylo (перевод servo/components/style, selectors, cssparser на C++20)
add_library(style STATIC
    cssparser/tokenizer.cpp
    color/convert.cpp
    properties/properties.cpp
    selectors/selector.cpp
    stylesheets/stylesheets.cpp
    stylist.cpp
)
target_include_directories(style PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(style PUBLIC ffcpp_warnings)

# Подсистема расширений WebExtensions (аналог toolkit/components/extensions/ в Firefox)
add_library(extensions STATIC
    match_pattern.cpp
    extension_manager.cpp
)

target_include_directories(extensions PUBLIC
    ${CMAKE_SOURCE_DIR}/src
)

target_link_libraries(extensions PUBLIC
    chrome
    ffcpp_warnings
)

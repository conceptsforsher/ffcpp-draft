# Библиотека верхнего слоя браузера Firefox Chrome, Places, DevTools и SessionStore

add_library(chrome STATIC
    chrome.cpp
    fission_content_process.cpp
)

target_include_directories(chrome
    PUBLIC
        ${CMAKE_SOURCE_DIR}/src
)

target_link_libraries(chrome
    PUBLIC
        compositor
        ipc
        js
        layout
        network
        platform
        security
        widget
    PRIVATE
        ffcpp_warnings
)

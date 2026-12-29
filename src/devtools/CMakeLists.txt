# Сервер инструментов разработчика и профилировщик (аналог devtools/server/ + tools/profiler/)
add_library(devtools STATIC
    devtools_server.cpp
)

target_include_directories(devtools PUBLIC
    ${CMAKE_SOURCE_DIR}/src
)

target_link_libraries(devtools PUBLIC
    chrome
    storage
    ffcpp_warnings
)

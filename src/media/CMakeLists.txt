# Подсистема медиа и Web Audio DSP (аналог dom/media/ + dom/media/webaudio/ в Firefox)
add_library(media STATIC
    wav_codec.cpp
    web_audio.cpp
    containers.cpp
)

target_include_directories(media PUBLIC
    ${CMAKE_SOURCE_DIR}/src
)

target_link_libraries(media PUBLIC
    ffcpp_warnings
)

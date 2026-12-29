# Базовая платформенная библиотека Firefox-CPP
# (аналог mfbt/, modules/libpref/, xpcom/threads/, intl/locale/, xpcom/io/, third_party/rust/encoding_rs/)
add_library(platform STATIC
    mfbt/atom.cpp
    prefs/preferences.cpp
    threads/event_loop.cpp
    locale/locale.cpp
    io/path_utils.cpp
    encoding/data_tables.cpp
    encoding/encoding_rs.cpp
)

target_include_directories(platform PUBLIC
    ${CMAKE_SOURCE_DIR}/src
)

target_link_libraries(platform PUBLIC
    Threads::Threads
    ffcpp_warnings
)

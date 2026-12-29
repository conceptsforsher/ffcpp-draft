# Автономный headless-бинарь Firefox-CPP

add_executable(firefox-headless
    main.cpp
)

target_link_libraries(firefox-headless
    PRIVATE
        chrome
        devtools
        extensions
        platform
        ffcpp_warnings
)

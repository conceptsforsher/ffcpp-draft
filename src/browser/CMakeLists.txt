# Графический браузер Firefox-CPP (с панелью Chrome, вкладками и X11/Headless окном)

add_executable(firefox-browser
    main.cpp
)

target_link_libraries(firefox-browser
    PRIVATE
        chrome
        devtools
        extensions
        ffcpp_warnings
)

# Библиотека мультипроцессного IPC (AF_UNIX + SCM_RIGHTS + SharedMemory) и Linux Sandbox

add_library(ipc STATIC
    ipc.cpp
)

target_include_directories(ipc
    PUBLIC
        ${CMAKE_SOURCE_DIR}/src
)

target_link_libraries(ipc
    PRIVATE
        ffcpp_warnings
)

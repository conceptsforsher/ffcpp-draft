# Подсистема персистентного хранилища (аналог dom/indexedDB/ + dom/quota/ + storage/)
add_library(storage STATIC
    indexed_db.cpp
    quota_manager.cpp
)

target_include_directories(storage PUBLIC
    ${CMAKE_SOURCE_DIR}/src
)

target_link_libraries(storage PUBLIC
    security
    ffcpp_warnings
)

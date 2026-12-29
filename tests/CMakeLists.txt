# Набор модульных, интеграционных и сквозных тестов Firefox-CPP

add_executable(network_url_test network_url_test.cpp)
target_link_libraries(network_url_test PRIVATE network)
add_test(NAME network_url_test COMMAND network_url_test)

add_executable(network_http_test network_http_test.cpp)
target_link_libraries(network_http_test PRIVATE network)
add_test(NAME network_http_test COMMAND network_http_test)

add_executable(network_protocols_test network_protocols_test.cpp)
target_link_libraries(network_protocols_test PRIVATE network)
add_test(NAME network_protocols_test COMMAND network_protocols_test)

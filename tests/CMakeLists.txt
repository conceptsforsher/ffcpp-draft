# Набор модульных, интеграционных и сквозных тестов Firefox-CPP

add_executable(network_url_test network_url_test.cpp)
target_link_libraries(network_url_test PRIVATE network)
add_test(NAME network_url_test COMMAND network_url_test)

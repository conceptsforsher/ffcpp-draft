# Набор модульных, интеграционных и сквозных тестов Firefox-CPP

add_executable(platform_core_test platform_core_test.cpp)
target_link_libraries(platform_core_test PRIVATE platform)
add_test(NAME platform_core_test COMMAND platform_core_test)

add_executable(platform_encoding_test platform_encoding_test.cpp)
target_link_libraries(platform_encoding_test PRIVATE platform)
add_test(NAME platform_encoding_test COMMAND platform_encoding_test)

add_executable(network_url_test network_url_test.cpp)
target_link_libraries(network_url_test PRIVATE network)
add_test(NAME network_url_test COMMAND network_url_test)

add_executable(network_standard_url_test network_standard_url_test.cpp)
target_link_libraries(network_standard_url_test PRIVATE network)
add_test(NAME network_standard_url_test COMMAND network_standard_url_test)

add_executable(network_http_test network_http_test.cpp)
target_link_libraries(network_http_test PRIVATE network)
add_test(NAME network_http_test COMMAND network_http_test)

add_executable(network_protocols_test network_protocols_test.cpp)
target_link_libraries(network_protocols_test PRIVATE network)
add_test(NAME network_protocols_test COMMAND network_protocols_test)

add_executable(security_crypto_test security_crypto_test.cpp)
target_link_libraries(security_crypto_test PRIVATE security)
add_test(NAME security_crypto_test COMMAND security_crypto_test)

add_executable(style_test style_test.cpp)
target_link_libraries(style_test PRIVATE style)
add_test(NAME style_test COMMAND style_test)

add_executable(style_engine_test style_engine_test.cpp)
target_link_libraries(style_engine_test PRIVATE style)
add_test(NAME style_engine_test COMMAND style_engine_test)

add_executable(style_full_test style_full_test.cpp)
target_link_libraries(style_full_test PRIVATE style)
add_test(NAME style_full_test COMMAND style_full_test)

add_executable(dom_test dom_test.cpp)
target_link_libraries(dom_test PRIVATE dom)
add_test(NAME dom_test COMMAND dom_test)

add_executable(js_test js_test.cpp)
target_link_libraries(js_test PRIVATE js)
add_test(NAME js_test COMMAND js_test)

add_executable(webrender_test webrender_test.cpp)
target_link_libraries(webrender_test PRIVATE webrender)
add_test(NAME webrender_test COMMAND webrender_test)

add_executable(layout_test layout_test.cpp)
target_link_libraries(layout_test PRIVATE layout js)
add_test(NAME layout_test COMMAND layout_test)

add_executable(compositor_ipc_widget_test compositor_ipc_widget_test.cpp)
target_link_libraries(compositor_ipc_widget_test PRIVATE compositor ipc widget)
add_test(NAME compositor_ipc_widget_test COMMAND compositor_ipc_widget_test)

add_executable(browser_e2e_test browser_e2e_test.cpp)
target_link_libraries(browser_e2e_test PRIVATE chrome)
add_test(NAME browser_e2e_test COMMAND browser_e2e_test)

add_executable(storage_forms_test storage_forms_test.cpp)
target_link_libraries(storage_forms_test PRIVATE storage dom)
add_test(NAME storage_forms_test COMMAND storage_forms_test)

add_executable(devtools_test devtools_test.cpp)
target_link_libraries(devtools_test PRIVATE devtools)
add_test(NAME devtools_test COMMAND devtools_test)

add_executable(media_audio_test media_audio_test.cpp)
target_link_libraries(media_audio_test PRIVATE media)
add_test(NAME media_audio_test COMMAND media_audio_test)

add_executable(wasm_test wasm_test.cpp)
target_link_libraries(wasm_test PRIVATE wasm js)
add_test(NAME wasm_test COMMAND wasm_test)

add_executable(extensions_test extensions_test.cpp)
target_link_libraries(extensions_test PRIVATE extensions)
add_test(NAME extensions_test COMMAND extensions_test)

add_executable(wpt_conformance_test wpt_conformance_test.cpp)
target_link_libraries(wpt_conformance_test PRIVATE chrome)
add_test(NAME wpt_conformance_test COMMAND wpt_conformance_test)

add_executable(fission_multiprocess_test fission_multiprocess_test.cpp)
target_link_libraries(fission_multiprocess_test PRIVATE chrome)
add_test(NAME fission_multiprocess_test COMMAND fission_multiprocess_test)

add_executable(layout_reftest layout_reftest.cpp)
target_link_libraries(layout_reftest PRIVATE chrome)
add_test(NAME layout_reftest COMMAND layout_reftest)

add_executable(js_es2023_conformance_test js_es2023_conformance_test.cpp)
target_link_libraries(js_es2023_conformance_test PRIVATE js dom)
add_test(NAME js_es2023_conformance_test COMMAND js_es2023_conformance_test)

# Сеть Necko (перевод netwerk/ и neqo/ на C++20)
add_library(network STATIC
    url/url_helper.cpp
    url/url_params.cpp
    url/url_parser.cpp
    url/escape.cpp
    url/idna.cpp
    url/standard_url.cpp
    mime/mime_sniffer.cpp
    http/http_header_array.cpp
    http/http_head.cpp
    http/chunked_decoder.cpp
    http/hpack.cpp
    http/http2.cpp
    http/proxy_and_pool.cpp
    http/http_client.cpp
    websocket/websocket.cpp
    cookie/cookie_service.cpp
    dns/dns_resolver.cpp
    cache/http_cache.cpp
    quic/neqo_quic.cpp
    quic/neqo_qpack.cpp
)
target_include_directories(network PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(network PUBLIC ffcpp_warnings Threads::Threads)
if(OpenSSL_FOUND)
    target_link_libraries(network PUBLIC OpenSSL::SSL OpenSSL::Crypto)
    target_compile_definitions(network PUBLIC FFCPP_HAS_OPENSSL=1)
endif()
if(ZLIB_FOUND)
    target_link_libraries(network PUBLIC ZLIB::ZLIB)
    target_compile_definitions(network PUBLIC FFCPP_HAS_ZLIB=1)
endif()

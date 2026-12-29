# Подсистема безопасности и криптографии (аналог dom/security/ + dom/crypto/ в Firefox)
add_library(security STATIC
    origin.cpp
    webcrypto.cpp
    csp.cpp
    cors_sri.cpp
    site_security.cpp
    url_classifier.cpp
    referrer_policy.cpp
    cert_verifier.cpp
    isolation_and_webauthn.cpp
)

target_include_directories(security PUBLIC
    ${CMAKE_SOURCE_DIR}/src
)

target_link_libraries(security PUBLIC
    ffcpp_warnings
)

if(OpenSSL_FOUND)
    target_link_libraries(security PUBLIC OpenSSL::Crypto)
    target_compile_definitions(security PUBLIC FFCPP_HAS_OPENSSL=1)
endif()

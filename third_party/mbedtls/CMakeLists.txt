# Vendored mbedTLS v3.6.3 LTS — minimal Thetis26 config.
#
# Uses thetis_mbedtls_config.h instead of the default mbedtls_config.h.
# This strips ~60% of modules (no server, DTLS, PSK, ARIA, Camellia,
# DES, RIPEMD-160, DHM, CBC, self-tests, debug, etc.).

file(GLOB MBEDTLS_SOURCES library/*.c)

# Remove net_sockets.c — we provide our own I/O
list(FILTER MBEDTLS_SOURCES EXCLUDE REGEX "net_sockets\\.c$")

add_library(mbedtls_vendor STATIC ${MBEDTLS_SOURCES})

target_include_directories(mbedtls_vendor PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

# Use our stripped-down config instead of the default.
# MBEDTLS_CONFIG_FILE is a quoted include path, so the header must be
# reachable. We add the directory containing the config to the include path.
target_compile_definitions(mbedtls_vendor PUBLIC
    MBEDTLS_CONFIG_FILE="thetis_mbedtls_config.h"
)
target_include_directories(mbedtls_vendor PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

# Suppress warnings in vendored code
target_compile_options(mbedtls_vendor PRIVATE -w)

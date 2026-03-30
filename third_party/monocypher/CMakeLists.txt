# Monocypher 4.0.2 — BSD-2-Clause
# Vendorized from https://monocypher.org
add_library(monocypher STATIC
    monocypher.c
    monocypher-ed25519.c
)
target_include_directories(monocypher PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

# Suppress warnings in vendored code
target_compile_options(monocypher PRIVATE -w)

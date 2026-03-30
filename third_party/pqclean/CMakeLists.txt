# PQClean — CC0 Public Domain
# Vendorized from https://github.com/PQClean/PQClean
# Algorithms: ML-KEM-768 (FIPS 203), ML-DSA-65 (FIPS 204), FIPS 202 (SHA-3/SHAKE)

# --- Common (SHA-3 / SHAKE / randombytes) ---
add_library(pqclean_common STATIC
    common/fips202.c
    common/randombytes.c
)
target_include_directories(pqclean_common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/common)
target_compile_options(pqclean_common PRIVATE -w)

# --- ML-KEM-768 (Key Encapsulation) ---
add_library(pqclean_mlkem768 STATIC
    ml-kem-768/cbd.c
    ml-kem-768/indcpa.c
    ml-kem-768/kem.c
    ml-kem-768/ntt.c
    ml-kem-768/poly.c
    ml-kem-768/polyvec.c
    ml-kem-768/reduce.c
    ml-kem-768/symmetric-shake.c
    ml-kem-768/verify.c
)
target_include_directories(pqclean_mlkem768 PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/ml-kem-768)
target_link_libraries(pqclean_mlkem768 PRIVATE pqclean_common)
target_compile_options(pqclean_mlkem768 PRIVATE -w)

# --- ML-DSA-65 (Digital Signatures) ---
add_library(pqclean_mldsa65 STATIC
    ml-dsa-65/ntt.c
    ml-dsa-65/packing.c
    ml-dsa-65/poly.c
    ml-dsa-65/polyvec.c
    ml-dsa-65/reduce.c
    ml-dsa-65/rounding.c
    ml-dsa-65/sign.c
    ml-dsa-65/symmetric-shake.c
)
target_include_directories(pqclean_mldsa65 PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/ml-dsa-65)
target_link_libraries(pqclean_mldsa65 PRIVATE pqclean_common)
target_compile_options(pqclean_mldsa65 PRIVATE -w)

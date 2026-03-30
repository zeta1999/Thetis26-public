# AFL++ / libFuzzer harnesses for crypto primitives.
#
# Build with AFL++:
#   CC=afl-clang-fast CXX=afl-clang-fast++ cmake -B build-fuzz \
#       -DCMAKE_BUILD_TYPE=Release -DTHETIS_FUZZ=ON
#   cmake --build build-fuzz
#
# Build with libFuzzer (Clang only):
#   cmake -B build-fuzz -DCMAKE_BUILD_TYPE=Release \
#       -DTHETIS_FUZZ=ON -DTHETIS_FUZZ_ENGINE=libfuzzer
#   cmake --build build-fuzz
#
# Run (AFL++):
#   mkdir -p corpus/aead
#   afl-fuzz -i corpus/aead -o findings/aead -- ./build-fuzz/fuzz/fuzz_aead
#
# Run (libFuzzer):
#   ./build-fuzz/fuzz/fuzz_aead corpus/aead

if(NOT THETIS_FUZZ)
    return()
endif()

# Determine fuzzer link flags
if(THETIS_FUZZ_ENGINE STREQUAL "libfuzzer")
    set(FUZZ_FLAGS "-fsanitize=fuzzer,address")
else()
    # AFL++ provides its own main via afl-clang-fast
    set(FUZZ_FLAGS "-fsanitize=address")
endif()

function(thetis_add_fuzz_target name source)
    add_executable(${name} ${source})
    target_link_libraries(${name} PRIVATE thetis monocypher pqclean_common)
    target_compile_options(${name} PRIVATE ${FUZZ_FLAGS})
    target_link_options(${name} PRIVATE ${FUZZ_FLAGS})
    # Additional libs passed as extra args
    foreach(lib ${ARGN})
        target_link_libraries(${name} PRIVATE ${lib})
    endforeach()
endfunction()

thetis_add_fuzz_target(fuzz_aead         fuzz_aead.cpp)
thetis_add_fuzz_target(fuzz_hash         fuzz_hash.cpp)
thetis_add_fuzz_target(fuzz_sign         fuzz_sign.cpp         pqclean_mldsa65)
thetis_add_fuzz_target(fuzz_kem          fuzz_kem.cpp          pqclean_mlkem768)
thetis_add_fuzz_target(fuzz_secret_store fuzz_secret_store.cpp)

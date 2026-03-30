# Vendored yyjson v0.10.0 — fast JSON parser (MIT, 2 files)
add_library(yyjson STATIC yyjson.c)
target_include_directories(yyjson PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(yyjson PRIVATE -w)

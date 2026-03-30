/// @file net_lwip.cpp
/// @brief lwIP/FreeRTOS backend translation unit.
///
/// The lwIP backend is header-only (detail/lwip_backend.hpp).
/// This TU ensures the headers compile cleanly as a standalone unit
/// and provides a place for any future non-template implementations.

#include "thetis/net/event_loop.hpp"

// Explicit template instantiation is not needed (no templates in backend).
// This file exists for build system hygiene and future expansion.

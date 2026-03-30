/// @file net_xdp.cpp
/// @brief AF_XDP backend translation unit.
///
/// The XDP backend is header-only (detail/xdp_backend.hpp).
/// This TU ensures the headers compile cleanly as a standalone unit
/// and provides a place for any future non-template implementations.

#include "thetis/net/event_loop.hpp"

// Explicit template instantiation is not needed (no templates in backend).
// This file exists for build system hygiene and future expansion.

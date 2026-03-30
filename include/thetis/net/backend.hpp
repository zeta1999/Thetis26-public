#pragma once

/// @file backend.hpp
/// @brief Compile-time backend selection for the networking layer.
///
/// CMake sets THETIS_NET_BACKEND_CMAKE_EPOLL or THETIS_NET_BACKEND_CMAKE_IOURING
/// etc. to override auto-detection. Use -DTHETIS_NET_FORCE_BACKEND=epoll|iouring.

#if defined(THETIS_NET_BACKEND_CMAKE_DPDK)
#  define THETIS_NET_BACKEND_DPDK 1
#elif defined(THETIS_NET_BACKEND_CMAKE_XDP)
#  define THETIS_NET_BACKEND_XDP 1
#elif defined(THETIS_NET_BACKEND_CMAKE_IOURING)
#  define THETIS_NET_BACKEND_IOURING 1
#elif defined(THETIS_NET_BACKEND_CMAKE_EPOLL)
#  define THETIS_NET_BACKEND_EPOLL 1
#elif defined(THETIS_NET_BACKEND_CMAKE_KQUEUE)
#  define THETIS_NET_BACKEND_KQUEUE 1
#elif defined(THETIS_NET_BACKEND_CMAKE_LWIP)
#  define THETIS_NET_BACKEND_LWIP 1
#elif defined(__linux__)
#  if __has_include(<liburing.h>)
#    define THETIS_NET_BACKEND_IOURING 1
#  else
#    define THETIS_NET_BACKEND_EPOLL 1
#  endif
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
#  define THETIS_NET_BACKEND_KQUEUE 1
#elif defined(ESP_PLATFORM)
#  define THETIS_NET_BACKEND_LWIP 1
#else
#  error "Unsupported platform for thetis::net"
#endif

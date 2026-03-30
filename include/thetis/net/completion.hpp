#pragma once

/// @file completion.hpp
/// @brief Completion token for async UDP operations.

#include "endpoint.hpp"

#include <cstddef>
#include <cstdint>
#include <sys/types.h>

namespace thetis::net {

enum class op_type : uint8_t { recv_from, send_to, connect, read, write, timer, none };

struct completion {
    void*       user_data{nullptr};
    ssize_t     bytes_transferred{0};
    int         error{0};           // errno on failure, 0 on success
    endpoint    remote{};
    op_type     type{op_type::none};
};

// Callback signature: void(completion&)
using completion_cb = void(*)(completion&);

} // namespace thetis::net

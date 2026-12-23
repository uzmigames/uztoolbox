#pragma once

#include <atomic>
#include <cstdint>
#include <string>

namespace uzasset {
class JobService;

// Blocks on IPv4 loopback. The caller owns the service and optional stop flag.
void run_http_server(JobService& service, std::uint16_t port, const std::string& token,
                     const std::atomic_bool* stop = nullptr);
}

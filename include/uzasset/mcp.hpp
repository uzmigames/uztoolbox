#pragma once

namespace uzasset {

class JobService;

// Serves MCP 2025-06-18 over newline-delimited JSON-RPC 2.0 on stdin/stdout until EOF,
// then calls service.shutdown(). stdout carries protocol messages only.
void run_mcp_stdio(JobService& service);

} // namespace uzasset

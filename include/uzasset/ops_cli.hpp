#pragma once
// Command-line frontend of the native mesh operations: uv-islands, validate, lod and bake.
#include <optional>

namespace uzasset::cli {

// Runs argv[1] when it names one of these operations and returns its exit code (0 pass, 2 diagnostics failed);
// returns nullopt for any other command. Throws on invalid arguments or input.
std::optional<int> run_operation_command(int argc, wchar_t** argv);

// The usage lines of these operations, for --help.
const char* operation_usage();

} // namespace uzasset::cli

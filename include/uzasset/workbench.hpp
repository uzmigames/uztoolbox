#pragma once
#include <filesystem>

namespace uzasset {

struct WorkbenchOptions {
    std::filesystem::path input;    // Optional GLB/glTF opened at start.
    std::filesystem::path renderer; // Optional absolute trusted UzEngine runtime DLL for the 3D preview.
};

// Native Win32 workbench (window class UzAsset3DWorkbench). Runs its own message loop on the
// calling thread and returns the process exit code. The 3D preview runs in a separate process
// of this executable (`preview <scene> --renderer <dll>`); the DLL is never loaded here.
int run_workbench(const WorkbenchOptions& options);

} // namespace uzasset

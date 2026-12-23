#include "uzasset/inspection.hpp"
#include "uzasset/notices.hpp"
#include "uzasset/jobs.hpp"
#include "uzasset/mcp.hpp"
#include "uzasset/server.hpp"
#include "uzasset/preview.hpp"
#include "uzasset/cook_preview.hpp"
#include "uzasset/workbench.hpp"
#include "uzasset/cli_support.hpp"
#include "uzasset/ops_cli.hpp"
#include "uzasset/operations.hpp"
#include "uzasset/production_writer.hpp"

#include <nlohmann/json.hpp>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using Json = nlohmann::json;
using uzasset::cli::utf8;
using uzasset::cli::publish_report;
std::atomic_bool service_stop{false};

BOOL WINAPI console_control(DWORD event) {
    if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT && event != CTRL_CLOSE_EVENT &&
        event != CTRL_SHUTDOWN_EVENT) return FALSE;
    service_stop.store(true);
    return TRUE;
}

struct ConsoleHandler {
    ConsoleHandler() {
        service_stop.store(false);
        if (!SetConsoleCtrlHandler(console_control, TRUE))
            throw std::runtime_error("Cannot register service shutdown handler");
    }
    ~ConsoleHandler() { SetConsoleCtrlHandler(console_control, FALSE); }
};

std::filesystem::path executable_path() {
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) throw std::runtime_error("Cannot resolve executable path");
    path.resize(length);
    return path;
}

std::uint64_t unsigned_number(const std::string& text, std::uint64_t maximum) {
    std::uint64_t value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || !value || value > maximum)
        throw std::invalid_argument("Expected a positive integer within the supported range: " + text);
    return value;
}

double positive_number(const std::string& text, bool allow_zero = false) {
    double value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || !std::isfinite(value) ||
        value < 0 || (!allow_zero && value == 0))
        throw std::invalid_argument(std::string(allow_zero ? "Expected a finite nonnegative number: " :
                                                            "Expected a finite positive number: ") + text);
    return value;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    // DLL search-order hardening (phase28 1.3): a LoadLibrary without explicit flags searches System32 only, never
    // the current or application directory. The optional renderer is loaded by absolute path with its own flags.
    if (!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        std::cerr << "Cannot restrict the DLL search path\n";
        return 1;
    }
    try {
        if (argc == 1) { // Headless by default: the native workbench opens only with the explicit workbench command.
            std::cout << "UzAsset3D Toolbox 0.1.0 - headless native asset tools\n"
                         "Run UzAsset3D --help for the commands; the native workbench opens only with UzAsset3D workbench.\n";
            return 0;
        }
        if (argc == 2 && utf8(argv[1]) == "--help") {
            std::cout << "UzAsset3D Toolbox 0.1.0 - native asset tools\n"
                "Usage: UzAsset3D inspect <scene.glb|scene.gltf> [options]\n"
                "  --width N                      Texture width, default 4096\n"
                "  --height N                     Texture height, default 4096\n"
                "  --density-floor N              Area density floor in px/cm, default 30\n"
                "  --max-overlap-candidates N     Bound broad-phase pair visits, default 2000000\n"
                "  --output report.json           Publish new report; never overwrite\n"
                "  TEXCOORD_0 is read in the UDIM convention (v' = 1 - v), like every native mesh operation\n"
                "Usage: UzAsset3D serve --root <project> --store <state> --port <port>\n"
                "  Authentication: UZASSET_TOKEN environment variable (32..512 ASCII characters)\n"
                "Usage: UzAsset3D mcp --root <project> --store <state>\n"
                "  MCP JSON-RPC on private stdin/stdout; no network listener\n"
                "Usage: UzAsset3D production <command> ROOT LOG [--option value]...\n"
                "  Native production runner; init takes ROOT --creature C --recipes R ...\n"
                "Usage: UzAsset3D preview <scene.uzscene> --renderer <trusted-runtime.dll>\n"
                "  --capture new.png [--frames N] Hidden capture; default 120 frames\n"
                "  --reference ref.png [--difference new.png] [--tolerance 0..255]  Compare the capture with a reference\n"
                "Usage: UzAsset3D compare-captures a.png b.png [--difference new.png] [--tolerance 0..255]\n"
                "  CPU comparison of two 8-bit PNGs; exit 0 same, 2 different\n"
                "Usage: UzAsset3D cook-preview <scene.glb|scene.gltf> --output <new-directory>\n"
                "  [--camera three-quarter|front|back|left|right|top|bottom|custom] [--camera-eye x,y,z --camera-look-at x,y,z]\n"
                "  [--distance-factor F] [--fov DEG] [--yaw DEG] [--pitch DEG] [--select-face N]... [--highlight-intensity F]\n"
                "  [--channel none|material|base_color|normal|occlusion|roughness|metallic|emissive]\n"
                "  Preview only, no production export; default channel none = flat-shaded geometry without materials;\n"
                "  material = the source GLB material (embedded textures); presets are named by the camera's side of the\n"
                "  model in glTF axes, yaw +90 turns front into right; --select-face adds the PreviewSelection highlight\n"
                "Usage: UzAsset3D workbench [scene.glb|scene.gltf] [--renderer <trusted-runtime.dll>]\n"
                "  Native UV inspection window, opened only by this command; without a source it restores the saved result\n"
                "Native mesh operations (glTF UVs read in the UDIM convention, v' = 1 - v):\n"
                << uzasset::cli::operation_usage() <<
                "  --version | --licenses | --help\n"
                "Exit codes: 0 diagnostic subset clean; 2 defects/incomplete; 1 input/runtime error.\n"
                "Preview requires optional UzEngine runtime. Reports are diagnostics, never production approval.\n";
            return 0;
        }
        if (argc == 2 && utf8(argv[1]) == "--version") {
            std::cout << "UzAsset3D Toolbox 0.1.0 (asset.inspect@1; Windows x64; C++20)\n";
            return 0;
        }
        if (argc == 2 && utf8(argv[1]) == "--licenses") {
            std::cout << uzasset::third_party_notices << '\n';
            return 0;
        }
        if (utf8(argv[1]) == "workbench") {
            uzasset::WorkbenchOptions options;
            bool renderer_seen{};
            for (int i = 2; i < argc; ++i) {
                const auto argument = utf8(argv[i]);
                if (argument == "--renderer") {
                    if (renderer_seen) throw std::invalid_argument("Duplicate option: --renderer");
                    renderer_seen = true;
                    if (++i == argc) throw std::invalid_argument("Missing option value: --renderer");
                    options.renderer = argv[i];
                    if (!options.renderer.is_absolute() || !std::filesystem::is_regular_file(options.renderer))
                        throw std::invalid_argument("--renderer requires an existing absolute trusted DLL path");
                } else if (argument.starts_with("--")) {
                    throw std::invalid_argument("Unknown option: " + argument);
                } else {
                    if (!options.input.empty() || argument.empty())
                        throw std::invalid_argument("workbench accepts one input path");
                    options.input = argv[i];
                }
            }
            FreeConsole();
            return uzasset::run_workbench(options);
        }
        if (argc >= 2 && (utf8(argv[1]) == "serve" || utf8(argv[1]) == "mcp")) {
            const bool mcp = utf8(argv[1]) == "mcp";
            uzasset::JobConfig config;
            std::uint16_t port{};
            std::set<std::string> seen;
            for (int i = 2; i < argc; ++i) {
                const auto flag = utf8(argv[i]);
                if (!seen.insert(flag).second) throw std::invalid_argument("Duplicate option: " + flag);
                if (flag != "--root" && flag != "--store" && flag != "--max-jobs" && (mcp || flag != "--port"))
                    throw std::invalid_argument("Unknown option: " + flag);
                if (++i == argc) throw std::invalid_argument("Missing option value: " + flag);
                if (flag == "--root") config.root = argv[i];
                else if (flag == "--store") config.store = argv[i];
                else if (flag == "--max-jobs") config.max_jobs = static_cast<std::size_t>(unsigned_number(utf8(argv[i]), 100000));
                else port = static_cast<std::uint16_t>(unsigned_number(utf8(argv[i]), 65535));
            }
            if (config.root.empty() || config.store.empty() || (!mcp && !port))
                throw std::invalid_argument(mcp ? "mcp requires --root and --store" :
                                                "serve requires --root, --store and --port");
            config.executable = executable_path();
            if (mcp) {
                uzasset::JobService service(std::move(config));
                uzasset::run_mcp_stdio(service);
                return 0;
            }
            const DWORD length = GetEnvironmentVariableW(L"UZASSET_TOKEN", nullptr, 0);
            if (length < 33 || length > 513)
                throw std::invalid_argument("UZASSET_TOKEN must contain 32..512 printable non-space ASCII characters");
            std::wstring wide_token(length, L'\0');
            const DWORD copied = GetEnvironmentVariableW(L"UZASSET_TOKEN", wide_token.data(), length);
            if (!copied || copied >= length) throw std::runtime_error("Cannot read UZASSET_TOKEN");
            wide_token.resize(copied);
            const auto token = utf8(wide_token);
            if (!std::all_of(token.begin(), token.end(), [](unsigned char c) { return c >= 33 && c <= 126; }))
                throw std::invalid_argument("UZASSET_TOKEN must contain printable non-space ASCII characters");
            ConsoleHandler handler;
            uzasset::JobService service(std::move(config));
            uzasset::run_http_server(service, port, token, &service_stop);
            service.shutdown();
            return 0;
        }
        if (argc >= 3 && utf8(argv[1]) == "cook-preview") {
            // phase18: camera presets/custom camera and the linked face selection are cook options (cook_preview.hpp).
            std::filesystem::path output;
            uzasset::CookOptions cook;
            std::set<std::string> seen;
            const auto triple = [](const std::string& text) {
                std::array<double, 3> out{};
                std::size_t start = 0;
                for (int i = 0; i < 3; ++i) {
                    const auto comma = i < 2 ? text.find(',', start) : text.size();
                    if (comma == std::string::npos) throw std::invalid_argument("Expected x,y,z: " + text);
                    const auto [end, error] = std::from_chars(text.data() + start, text.data() + comma, out[static_cast<std::size_t>(i)]);
                    if (error != std::errc{} || end != text.data() + comma || !std::isfinite(out[static_cast<std::size_t>(i)]))
                        throw std::invalid_argument("Expected x,y,z: " + text);
                    start = comma + 1;
                }
                return out;
            };
            for (int i = 3; i < argc; ++i) {
                const auto flag = utf8(argv[i]);
                if (flag != "--select-face" && !seen.insert(flag).second) throw std::invalid_argument("Duplicate option: " + flag);
                if (flag != "--output" && flag != "--camera" && flag != "--camera-eye" && flag != "--camera-look-at" &&
                    flag != "--distance-factor" && flag != "--fov" && flag != "--select-face" && flag != "--highlight-intensity" &&
                    flag != "--channel" && flag != "--yaw" && flag != "--pitch")
                    throw std::invalid_argument("Unknown option: " + flag);
                if (++i == argc) throw std::invalid_argument("Missing option value: " + flag);
                const auto value = utf8(argv[i]);
                const auto signed_degrees = [&value] { // yaw/pitch: finite, either sign; the cook checks the range
                    double degrees{};
                    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), degrees);
                    if (error != std::errc{} || end != value.data() + value.size() || !std::isfinite(degrees))
                        throw std::invalid_argument("Expected a finite number of degrees: " + value);
                    return degrees;
                };
                if (flag == "--output") output = argv[i];
                else if (flag == "--channel") cook.channel = value;
                else if (flag == "--yaw") cook.camera.yaw_deg = signed_degrees();
                else if (flag == "--pitch") cook.camera.pitch_deg = signed_degrees();
                else if (flag == "--camera") cook.camera.preset = value;
                else if (flag == "--camera-eye") cook.camera.eye = triple(value);
                else if (flag == "--camera-look-at") cook.camera.look_at = triple(value);
                else if (flag == "--distance-factor") cook.camera.distance_factor = positive_number(value);
                else if (flag == "--fov") cook.camera.fov_deg = positive_number(value);
                else if (flag == "--highlight-intensity") cook.highlight_intensity = positive_number(value, true);
                else { // a source triangle index: 0 is valid, so not unsigned_number
                    std::uint64_t face{};
                    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), face);
                    if (error != std::errc{} || end != value.data() + value.size() || face > 2000000)
                        throw std::invalid_argument("Expected a source triangle index 0..2000000: " + value);
                    cook.selected_faces.push_back(static_cast<std::size_t>(face));
                }
            }
            if (output.empty()) throw std::invalid_argument("cook-preview requires <scene.glb|scene.gltf> --output <new-directory>");
            const auto manifest = uzasset::cook_preview(argv[2], output, cook);
            std::cout << manifest.dump(2, ' ', true) << '\n';
            if (!std::cout) throw std::runtime_error("Cannot write standard output");
            return 0;
        }
        if (argc >= 3 && utf8(argv[1]) == "preview") {
            std::filesystem::path renderer, capture;
            uzasset::CaptureOptions options;
            std::uintptr_t embed_parent = 0;
            std::set<std::string> seen;
            for (int i = 3; i < argc; ++i) {
                const auto flag = utf8(argv[i]);
                if (!seen.insert(flag).second) throw std::invalid_argument("Duplicate option: " + flag);
                // --embed-parent <window handle, decimal> is private to the workbench's docked 3D pane (not in --help).
                if (flag != "--renderer" && flag != "--capture" && flag != "--frames" && flag != "--reference" &&
                    flag != "--difference" && flag != "--tolerance" && flag != "--embed-parent")
                    throw std::invalid_argument("Unknown option: " + flag);
                if (++i == argc) throw std::invalid_argument("Missing option value: " + flag);
                if (flag == "--renderer") renderer = argv[i];
                else if (flag == "--embed-parent") {
                    const auto value = utf8(argv[i]);
                    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), embed_parent);
                    if (value.empty() || parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || !embed_parent)
                        throw std::invalid_argument("--embed-parent needs a nonzero decimal window handle");
                }
                else if (flag == "--capture") capture = argv[i];
                else if (flag == "--reference") options.reference = argv[i];
                else if (flag == "--difference") options.difference = argv[i];
                else if (flag == "--tolerance") {
                    const auto value = utf8(argv[i]);
                    if (value != "0") options.tolerance = static_cast<std::uint8_t>(unsigned_number(value, 255));
                } else options.frames = static_cast<unsigned>(unsigned_number(utf8(argv[i]), 600));
            }
            if (renderer.empty()) throw std::invalid_argument("preview requires --renderer");
            if ((seen.contains("--frames") || seen.contains("--reference") || seen.contains("--tolerance")) && capture.empty())
                throw std::invalid_argument("--frames, --reference and --tolerance require --capture");
            if ((seen.contains("--difference") || seen.contains("--tolerance")) && options.reference.empty())
                throw std::invalid_argument("--difference and --tolerance require --reference");
            if (embed_parent && seen.size() != 2) throw std::invalid_argument("--embed-parent takes only --renderer");
            if (embed_parent) return uzasset::run_embedded_preview(renderer, argv[2], embed_parent);
            if (!capture.empty()) return uzasset::capture_preview(renderer, argv[2], capture, options);
            return uzasset::run_preview(renderer, argv[2]);
        }
        if (argc >= 4 && utf8(argv[1]) == "compare-captures") {
            // CPU comparison of two capture PNGs (no renderer): a JSON summary on stdout; exit 0 when they match
            // within the tolerance, 2 when they differ, 1 on an invalid input.
            std::filesystem::path difference;
            std::uint8_t tolerance = 0;
            std::set<std::string> seen;
            for (int i = 4; i < argc; ++i) {
                const auto flag = utf8(argv[i]);
                if (!seen.insert(flag).second) throw std::invalid_argument("Duplicate option: " + flag);
                if (flag != "--difference" && flag != "--tolerance") throw std::invalid_argument("Unknown option: " + flag);
                if (++i == argc) throw std::invalid_argument("Missing option value: " + flag);
                if (flag == "--difference") difference = argv[i];
                else if (utf8(argv[i]) != "0") tolerance = static_cast<std::uint8_t>(unsigned_number(utf8(argv[i]), 255));
            }
            const auto result = uzasset::compare_png_files(argv[2], argv[3], difference, tolerance);
            std::cout << Json({{"schema", "uzasset-capture-comparison-v1"}, {"first_path", utf8(std::filesystem::absolute(argv[2]).wstring())},
                {"first_sha256", result.first_sha256}, {"second_path", utf8(std::filesystem::absolute(argv[3]).wstring())},
                {"second_sha256", result.second_sha256}, {"tolerance", tolerance}, {"width", result.width}, {"height", result.height},
                {"compared_pixels", result.compared_pixels}, {"mismatching_pixels", result.mismatching_pixels},
                {"mismatch_fraction", result.mismatch_fraction}, {"max_abs_difference", result.max_abs_difference},
                {"mean_abs_difference", result.mean_abs_difference},
                {"mismatch_box", result.box_left < 0 ? Json(nullptr) : Json{{"left", result.box_left}, {"top", result.box_top}, {"right", result.box_right}, {"bottom", result.box_bottom}}},
                {"difference_path", difference.empty() ? Json(nullptr) : Json(utf8(std::filesystem::absolute(difference).wstring()))},
                {"difference_sha256", result.difference_sha256.empty() ? Json(nullptr) : Json(result.difference_sha256)}}).dump(2, ' ', true) << '\n';
            if (!std::cout) throw std::runtime_error("Cannot write standard output");
            return result.mismatching_pixels ? 2 : 0;
        }
        if (argc >= 2 && utf8(argv[1]) == "production") {
            std::vector<std::string> args;
            args.reserve(static_cast<std::size_t>(argc - 2));
            for (int i = 2; i < argc; ++i) args.push_back(utf8(argv[i]));
            return uzasset::production::production_cli(args, std::cout);
        }
        if (const auto code = uzasset::cli::run_operation_command(argc, argv)) return *code;
        if (argc < 3 || utf8(argv[1]) != "inspect")
            throw std::invalid_argument("Expected inspect, uv-islands, validate, lod, bake, serve, mcp, cook-preview, "
                                        "preview, compare-captures, production or workbench; see --help");
        uzasset::InspectionOptions options;
        std::optional<std::filesystem::path> output;
        std::set<std::string> seen;
        for (int i = 3; i < argc; ++i) {
            const auto flag = utf8(argv[i]);
            if (!seen.insert(flag).second) throw std::invalid_argument("Duplicate option: " + flag);
            if (flag != "--width" && flag != "--height" && flag != "--density-floor" &&
                flag != "--max-overlap-candidates" && flag != "--output")
                throw std::invalid_argument("Unknown option: " + flag);
            if (++i == argc) throw std::invalid_argument("Missing option value: " + flag);
            const auto value = utf8(argv[i]);
            if (flag == "--width") options.texture_width = static_cast<std::uint32_t>(unsigned_number(value, 65536));
            else if (flag == "--height") options.texture_height = static_cast<std::uint32_t>(unsigned_number(value, 65536));
            else if (flag == "--density-floor") options.density_floor_px_cm = positive_number(value);
            else if (flag == "--max-overlap-candidates") options.max_overlap_candidates = unsigned_number(value, 100000000);
            else output = std::filesystem::path(argv[i]);
        }
        if (output && std::filesystem::exists(*output))
            throw std::runtime_error("Output already exists; existing files are never overwritten");
        const Json parameters{{"texture_width", options.texture_width}, {"texture_height", options.texture_height},
            {"density_floor_px_cm", options.density_floor_px_cm}, {"max_overlap_candidates", options.max_overlap_candidates}};
        const auto json = uzasset::ops::run("asset.inspect", parameters,
                                            {{"input", std::filesystem::path(argv[2])}}, {}).report;
        const auto serialized = json.dump(2, ' ', true) + '\n';
        if (output) {
            publish_report(*output, serialized);
            std::cout << Json({{"report", utf8(std::filesystem::absolute(*output).wstring())},
                {"diagnostics_pass", json.at("diagnostics_pass")}}).dump(-1, ' ', true) << '\n';
        } else {
            std::cout << serialized;
        }
        if (!std::cout) throw std::runtime_error("Cannot write standard output");
        return json.at("diagnostics_pass").get<bool>() ? 0 : 2;
    } catch (const std::exception& error) {
        std::cerr << Json({{"schema_version", 1}, {"error", { {"code", "inspection_error"},
            {"message", error.what()} }}}).dump(-1, ' ', true, Json::error_handler_t::replace) << '\n';
        return 1;
    }
}

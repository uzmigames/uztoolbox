#include "uzasset/workbench.hpp"
#include "uzasset/assembly.hpp"
#include "uzasset/cook_preview.hpp"
#include "uzasset/gltf_import.hpp"
#include "uzasset/inspection.hpp"
#include "uzasset/jobs.hpp"
#include "uzasset/operations.hpp"
#include "uzasset/preview.hpp"
#include "uzasset/uv_view.hpp"

#include <nlohmann/json.hpp>
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <objbase.h>
#include <shobjidl.h>
#define SPNG_STATIC
#include "spng/spng.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <cwchar>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' " \
    "version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace uzasset {
namespace {
namespace fs = std::filesystem;

constexpr wchar_t kClassName[] = L"UzAsset3DWorkbench";
constexpr wchar_t kSubmitClassName[] = L"UzAsset3DSubmitForm";
// The docked 3D pane (the preview child process embeds its window here; preview.cpp validates this class name) and
// the splitter between it and the UV view.
constexpr wchar_t kPaneClassName[] = L"UzAsset3DPreviewPane";
constexpr wchar_t kSplitterClassName[] = L"UzAsset3DSplitter";
constexpr int kFormOperationId = 1201, kFormRequestId = 1202, kFormHintId = 1203, kFormSubmitId = 1204,
              kFormOperationLabelId = 1205, kFormRequestLabelId = 1206, kFormHintLabelId = 1207;
constexpr wchar_t kTitle[] = L"UzAsset3D Workbench";
constexpr int kToolbarId = 1000, kOpenId = 1001, kReloadId = 1002, kFitId = 1003, kPreviewId = 1004,
              kMaterialId = 1005, kFaceListId = 1006, kStatusId = 1007, kUvId = 1008,
              kMaterialLabelId = 1009, kFaceLabelId = 1010, kOpsLabelId = 1011, kOpsListId = 1012,
              kJobsLabelId = 1013, kJobsListId = 1014, kDetailsId = 1015, kOpenStoreId = 1016, kOpenJobId = 1017,
              kServiceId = 1018, kSubmitId = 1019, kCancelSubmitId = 1020, kRepairFaceId = 1021,
              kCameraLabelId = 1022, kCameraId = 1023, kCaptureId = 1024, kCompareId = 1025,
              kChannelLabelId = 1026, kChannelId = 1027, kOrbitLeftId = 1028, kOrbitRightId = 1029, kOrbitUpId = 1030,
              kOrbitDownId = 1031, kZoomInId = 1032, kZoomOutId = 1033, kCameraResetId = 1034,
              kSplitterId = 1035, kPaneId = 1036, kClosePreviewId = 1037, kDetailsLabelId = 1038,
              kRendererId = 1101, kExitId = 1102;
constexpr std::size_t kMaxReceiptBytes = 16u << 20; // A capture receipt read back for the summary.
constexpr std::size_t kMaxDetails = 12000; // Characters of job details shown; the report excerpt is cut first.
constexpr UINT kJobDone = WM_APP + 1;
constexpr UINT kUvSelection = WM_APP + 42;
// Test hook (UZASSET_TEST_HIDDEN runs only): focus the control whose ID is wParam, so a harness can qualify keyboard
// focus by window messages without touching the user's keyboard.
constexpr UINT kTestFocus = WM_APP + 70;
constexpr int kMaxRows = 5000;
constexpr LPARAM kAllMaterials = -1;

std::wstring widen(const std::string& text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) return L"(text not valid UTF-8)";
    std::wstring out(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
    return out;
}

std::wstring number(double value, int decimals) {
    wchar_t buffer[64]{};
    swprintf_s(buffer, L"%.*f", decimals, value);
    return buffer;
}

fs::path executable_path() {
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) throw std::runtime_error("Cannot resolve executable path");
    path.resize(length);
    return path;
}

// Quoting that CommandLineToArgvW and the CRT parse back to the exact argument.
std::wstring quote(const std::wstring& argument) {
    std::wstring out = L"\"";
    std::size_t backslashes = 0;
    for (const wchar_t c : argument) {
        if (c == L'\\') { ++backslashes; continue; }
        if (c == L'"') out.append(backslashes * 2 + 1, L'\\');
        else out.append(backslashes, L'\\');
        out += c;
        backslashes = 0;
    }
    out.append(backslashes * 2, L'\\');
    return out + L'"';
}

struct Handle {
    HANDLE value{};
    Handle() = default;
    explicit Handle(HANDLE h) : value(h == INVALID_HANDLE_VALUE ? nullptr : h) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { if (value) CloseHandle(value); }
    HANDLE release() { return std::exchange(value, nullptr); }
};

// Removes a folder this process created; never called with a user path.
void remove_owned(const fs::path& folder) noexcept {
    if (folder.empty()) return;
    std::error_code error;
    fs::remove_all(folder, error);
}

fs::path create_owned_folder() {
    const auto base = fs::temp_directory_path();
    for (unsigned attempt = 0; attempt < 100; ++attempt) {
        const auto folder = base / (L"UzAsset3D-preview-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                                    std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(attempt));
        if (CreateDirectoryW(folder.c_str(), nullptr)) return folder;
        if (GetLastError() != ERROR_ALREADY_EXISTS) break;
    }
    throw std::runtime_error("Cannot create a private preview folder under the temporary directory");
}

// The pid in an exact create_owned_folder name (UzAsset3D-preview-<pid>-<tick>-<attempt>), or 0 when the name could
// not have been produced there: canonical decimals only (no sign, no leading zero), pid 1..MAXDWORD, tick a uint64,
// attempt 0..99, checked accumulation. Anything else is not ours and is never removed.
DWORD preview_folder_pid(const std::wstring& name) {
    static constexpr std::wstring_view prefix = L"UzAsset3D-preview-";
    if (!name.starts_with(prefix)) return 0;
    static constexpr std::uint64_t limits[3] = {MAXDWORD, UINT64_MAX, 99};
    std::uint64_t parts[3]{};
    std::size_t at = prefix.size();
    for (int part = 0; part < 3; ++part) {
        const std::size_t begin = at;
        while (at < name.size() && name[at] >= L'0' && name[at] <= L'9') {
            const auto digit = static_cast<std::uint64_t>(name[at++] - L'0');
            if (parts[part] > (limits[part] - digit) / 10) return 0; // would exceed the component's range
            parts[part] = parts[part] * 10 + digit;
        }
        if (at == begin || (at - begin > 1 && name[begin] == L'0')) return 0; // empty or noncanonical
        if (part < 2 && (at >= name.size() || name[at++] != L'-')) return 0;
    }
    if (at != name.size() || parts[0] == 0) return 0;
    return static_cast<DWORD>(parts[0]);
}

// True only when no live process can still own a folder made by `pid` at `created`: the process is gone, or the pid
// now belongs to a process started after the folder (reused). Any doubt keeps the folder.
bool preview_owner_gone(DWORD pid, const FILETIME& created) {
    Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!process.value) return GetLastError() == ERROR_INVALID_PARAMETER;
    DWORD code = 0;
    if (!GetExitCodeProcess(process.value, &code)) return false;
    if (code != STILL_ACTIVE) return true;
    FILETIME start{}, exit{}, kernel{}, user{};
    if (!GetProcessTimes(process.value, &start, &exit, &kernel, &user)) return false;
    return CompareFileTime(&start, &created) > 0;
}

// Reclaims preview folders orphaned when an earlier workbench died (phase17 1.2): exact create_owned_folder names
// only, real directories only (never a reparse point), at most 256 per start; failures leave the folder.
void reclaim_orphaned_preview_folders() noexcept {
    std::error_code error;
    const auto base = fs::temp_directory_path(error);
    if (error) return;
    std::vector<fs::path> orphaned;
    for (fs::directory_iterator it(base, fs::directory_options::skip_permission_denied, error), end;
         !error && it != end && orphaned.size() < 256; it.increment(error)) {
        const DWORD pid = preview_folder_pid(it->path().filename().wstring());
        WIN32_FILE_ATTRIBUTE_DATA data{};
        if (pid == 0 || !GetFileAttributesExW(it->path().c_str(), GetFileExInfoStandard, &data)) continue;
        if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
            continue;
        if (preview_owner_gone(pid, data.ftCreationTime)) orphaned.push_back(it->path());
    }
    for (const auto& folder : orphaned) remove_owned(folder);
}

std::string narrow(const std::wstring& text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr,
                                         nullptr);
    if (size <= 0) throw std::runtime_error("Path is not representable as UTF-8");
    std::string out(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}

// A job output the user opened: the store, the job and the output file, with the hash its receipt records.
struct JobSelection {
    fs::path store;
    std::string job, output, sha256;
};

// Per-user selection record: %LOCALAPPDATA%\UzAsset3D\workbench-settings.json (schema uzasset.workbench-settings/1).
fs::path settings_path() {
    wchar_t buffer[32768]{};
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, static_cast<DWORD>(std::size(buffer)));
    if (!length || length >= std::size(buffer)) throw std::runtime_error("LOCALAPPDATA is not set");
    return fs::path(buffer) / L"UzAsset3D" / L"workbench-settings.json";
}

std::optional<JobSelection> load_settings() {
    const auto path = settings_path();
    std::error_code error;
    if (!fs::is_regular_file(path, error)) return std::nullopt;
    if (fs::file_size(path, error) > 65536 || error) throw std::runtime_error("Workbench settings file is too large");
    std::ifstream file(path, std::ios::binary);
    const auto json = nlohmann::json::parse(file, nullptr, false);
    if (json.is_discarded() || !json.is_object() || json.value("schema", "") != "uzasset.workbench-settings/1")
        throw std::runtime_error("Workbench settings file is not uzasset.workbench-settings/1");
    const auto& selected = json.at("selected_result");
    if (!selected.is_object()) return std::nullopt;
    JobSelection out;
    out.store = fs::path(widen(selected.at("store").get<std::string>()));
    out.job = selected.at("job").get<std::string>();
    out.output = selected.at("output").get<std::string>();
    out.sha256 = selected.at("sha256").get<std::string>();
    return out;
}

void save_settings(const JobSelection& selection) {
    const auto path = settings_path();
    fs::create_directories(path.parent_path());
    const nlohmann::json json{{"schema", "uzasset.workbench-settings/1"},
                              {"selected_result", {{"store", narrow(selection.store.wstring())}, {"job", selection.job},
                                                   {"output", selection.output}, {"sha256", selection.sha256}}}};
    const auto temporary = path.wstring() + L".tmp";
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file << json.dump(2) << '\n';
        if (!file.flush()) throw std::runtime_error("Cannot write the workbench settings");
    }
    if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        throw std::runtime_error("Cannot replace the workbench settings");
}

bool is_mesh_output(const std::string& name) {
    const auto dot = name.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string extension = name.substr(dot);
    for (auto& c : extension) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    return extension == ".glb"; // Self-contained only: a .gltf's external files have no loaded-bytes check here.
}

std::string text_of(const nlohmann::json& value) {
    if (value.is_null()) return "none";
    return value.is_string() ? value.get<std::string>() : value.dump();
}

// Provenance text of one stored job; integrity failures are spelled out, never hidden.
std::wstring job_details(const StoredJob& job) {
    std::string text = "Job " + job.id + "\r\n";
    if (!job.receipt.is_object()) return widen(text + "INTEGRITY FAILURE: receipt rejected: " + job.problem + "\r\n");
    const auto& r = job.receipt;
    const auto state = r.at("state").get<std::string>();
    text += "State: " + state + " (receipt revision " + r.at("revision").dump() + ")\r\n";
    text += "Operation: " + r.at("operation").get<std::string>() + " v" + r.at("operation_version").dump() + "\r\n";
    if (r.contains("event") && r.at("event").is_object()) {
        const auto& e = r.at("event");
        text += "Event: " + text_of(e.value("schema", nlohmann::json())) + " " + text_of(e.value("type", nlohmann::json())) +
                " " + text_of(e.value("from", nlohmann::json())) + " -> " + text_of(e.value("to", nlohmann::json())) +
                " (revision " + text_of(e.value("revision", nlohmann::json())) + ", error " +
                text_of(e.value("error", nlohmann::json())) + ")\r\n";
    } else {
        text += "Event: none recorded\r\n";
    }
    if (r.contains("error")) text += "Error: " + text_of(r.at("error")) + "\r\n";
    const auto& request = r.at("request");
    text += "Sources:\r\n";
    if (request.contains("input"))
        text += "  input " + text_of(request.at("input")) + " sha256 " + text_of(request.at("source_sha256")) + "\r\n";
    if (request.contains("sources") && request.at("sources").is_object())
        for (const auto& [name, source] : request.at("sources").items())
            text += "  " + name + " " + text_of(source.value("input", nlohmann::json())) + " sha256 " +
                    text_of(source.value("source_sha256", nlohmann::json())) + "\r\n";
    if (r.contains("source_trees"))
        for (const auto& [name, tree] : r.at("source_trees").items())
            text += "  " + name + " tree: " + std::to_string(tree.at("files").size()) + " snapshotted files\r\n";
    if (state == "succeeded" && !job.verified) {
        text += "Report: report.json sha256 " + text_of(r.value("report_sha256", nlohmann::json())) + " [" +
                (job.limit.empty() ? std::string("not verified yet") : job.limit) + "]\r\n";
    } else if (state == "succeeded") {
        text += "Report: report.json sha256 " + text_of(r.value("report_sha256", nlohmann::json())) +
                (job.report_ok ? " [verified]" : " [INTEGRITY FAILURE: report.json does not match report_sha256]") + "\r\n";
        text += std::string("Outputs:") + (job.outputs_ok ? " [verified]" : " [INTEGRITY FAILURE: outputs do not match the receipt]") +
                "\r\n";
        if (r.contains("outputs"))
            for (const auto& output : r.at("outputs"))
                text += "  " + text_of(output.value("name", nlohmann::json())) + "  " +
                        text_of(output.value("bytes", nlohmann::json())) + " bytes  sha256 " +
                        text_of(output.value("sha256", nlohmann::json())) + "\r\n";
        if (job.report_ok) { // The exact bytes that hashed to report_sha256; never a second read.
            std::string excerpt;
            for (const char c : job.report_text) {
                if (c == '\n') excerpt += "\r\n";
                else if (c != '\r') excerpt += c;
            }
            const std::size_t room = kMaxDetails > text.size() + 200 ? kMaxDetails - text.size() - 200 : 0;
            if (excerpt.size() > room) excerpt = excerpt.substr(0, room) + "\r\n... (report truncated)";
            text += "Report contents:\r\n" + excerpt + "\r\n";
        }
    }
    return widen(text);
}

// The PBR textures of a GLB as the UV view can show them (phase18 1.4 "PBR channels"): embedded PNG images decoded
// once at load; an image that cannot be shown keeps the reason instead of pixels.
struct TextureImage {
    std::uint32_t width{}, height{};
    std::vector<std::uint8_t> rgba;   // top row first
    std::string mime, error;
};
struct MaterialTextures {
    std::optional<std::size_t> base_color, normal, metallic_roughness, occlusion, emissive; // image indices
};
constexpr std::size_t kMaxTextureImages = 64, kMaxTextureMaterials = 256;
constexpr std::uint32_t kMaxTextureSide = 4096;
constexpr std::uintmax_t kMaxGlbBytes = 64u << 20;

struct Document {
    fs::path path;
    LoadedMesh loaded;
    InspectionReport report;
    std::vector<std::uint32_t> overlaps;  // Overlap pairs per source triangle.
    std::vector<std::size_t> diagnostic;  // Indices into report.faces, ascending triangle.
    struct Domain { std::uint32_t id{}; std::size_t faces{}, diagnostic{}; };
    std::vector<Domain> domains;
    std::vector<TextureImage> images;         // glTF image index -> decoded pixels or the reason
    std::vector<MaterialTextures> materials;  // glTF material index -> its texture images
    std::string texture_note;                 // why no texture is available, when none is
    // Source material features the UV channels and the 3D material views do not render (cook_preview.hpp).
    std::vector<PreviewMaterialNotice> material_notices;
    std::size_t material_notices_omitted{};
};

TextureImage decode_png_image(const std::uint8_t* bytes, std::size_t size) {
    TextureImage image;
    image.mime = "image/png";
    std::unique_ptr<spng_ctx, decltype(&spng_ctx_free)> ctx(spng_ctx_new(0), spng_ctx_free);
    if (!ctx) { image.error = "PNG decoder unavailable"; return image; }
    int err = spng_set_png_buffer(ctx.get(), bytes, size);
    spng_ihdr ihdr{};
    if (!err) err = spng_get_ihdr(ctx.get(), &ihdr);
    if (err) { image.error = std::string("not a readable PNG: ") + spng_strerror(err); return image; }
    if (ihdr.width == 0 || ihdr.height == 0 || ihdr.width > kMaxTextureSide || ihdr.height > kMaxTextureSide) {
        image.error = "larger than " + std::to_string(kMaxTextureSide) + " pixels per side (" + std::to_string(ihdr.width) + "x" + std::to_string(ihdr.height) + ")";
        return image;
    }
    std::size_t decoded = 0;
    if (!err) err = spng_decoded_image_size(ctx.get(), SPNG_FMT_RGBA8, &decoded);
    image.rgba.resize(decoded);
    if (!err) err = spng_decode_image(ctx.get(), image.rgba.data(), decoded, SPNG_FMT_RGBA8, 0);
    if (err || decoded != std::size_t(ihdr.width) * ihdr.height * 4) { image.rgba.clear(); image.error = std::string("PNG decode failed: ") + (err ? spng_strerror(err) : "size mismatch"); return image; }
    image.width = ihdr.width;
    image.height = ihdr.height;
    return image;
}

// Reads the images and material texture slots of a GLB (embedded buffer views only; a .gltf or an image with a
// `uri` is reported, not read). Never throws: problems become the document's texture_note or an image's error.
void load_glb_textures(Document& document) {
    std::error_code error;
    if (document.path.extension() != L".glb" && document.path.extension() != L".GLB") { document.texture_note = "textures: only GLB-embedded PNG images are shown in the UV view"; return; }
    const auto size = fs::file_size(document.path, error);
    if (error || size > kMaxGlbBytes) { document.texture_note = "textures: file not readable or over 64 MiB"; return; }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    std::ifstream file(document.path, std::ios::binary);
    if (!file || (size && !file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size)))) { document.texture_note = "textures: GLB not readable"; return; }
    if (bytes.size() < 20 || std::memcmp(bytes.data(), "glTF", 4) != 0) { document.texture_note = "textures: not a GLB container"; return; }
    const auto u32 = [&](std::size_t at) { std::uint32_t v; std::memcpy(&v, bytes.data() + at, 4); return v; };
    const std::uint32_t json_length = u32(12);
    if (u32(16) != 0x4E4F534A || 20ull + json_length > bytes.size()) { document.texture_note = "textures: GLB JSON chunk malformed"; return; }
    try {
        require_bounded_gltf_json(bytes.data() + 20, json_length);
    } catch (const std::exception& failure) { document.texture_note = std::string("textures: ") + failure.what(); return; }
    const auto json = nlohmann::json::parse(bytes.begin() + 20, bytes.begin() + 20 + json_length, nullptr, false);
    if (json.is_discarded() || !json.is_object()) { document.texture_note = "textures: GLB JSON unreadable"; return; }
    std::size_t bin_offset = 0, bin_length = 0;
    const std::size_t bin_header = 20 + json_length;
    if (bin_header + 8 <= bytes.size() && u32(bin_header + 4) == 0x004E4942) {
        bin_length = u32(bin_header);
        bin_offset = bin_header + 8;
        if (bin_offset + bin_length > bytes.size()) { document.texture_note = "textures: GLB BIN chunk malformed"; return; }
    }
    const auto images = json.value("images", nlohmann::json::array()), textures = json.value("textures", nlohmann::json::array()),
               materials = json.value("materials", nlohmann::json::array()), views = json.value("bufferViews", nlohmann::json::array());
    if (!images.is_array() || !textures.is_array() || !materials.is_array() || !views.is_array()) { document.texture_note = "textures: GLB arrays malformed"; return; }
    if (images.empty() || materials.empty()) { document.texture_note = "textures: the GLB has no images or no materials"; return; }
    if (images.size() > kMaxTextureImages || materials.size() > kMaxTextureMaterials) { document.texture_note = "textures: more than 64 images or 256 materials"; return; }
    for (const auto& image : images) {
        TextureImage decoded;
        const std::string mime = image.is_object() ? image.value("mimeType", "") : "";
        if (!image.is_object()) decoded.error = "image entry malformed";
        else if (image.contains("uri")) decoded.error = "external or data URI images are not read";
        else if (!image.contains("bufferView") || !image.at("bufferView").is_number_unsigned()) decoded.error = "image without bufferView";
        else {
            const auto view_index = image.at("bufferView").get<std::size_t>();
            if (view_index >= views.size() || !views[view_index].is_object()) decoded.error = "image bufferView out of range";
            else {
                const auto& view = views[view_index];
                const auto offset = view.value("byteOffset", std::uint64_t{0}), length = view.value("byteLength", std::uint64_t{0});
                if (view.value("buffer", std::uint64_t{0}) != 0 || !bin_length || offset > bin_length || length > bin_length - offset) decoded.error = "image bytes outside the GLB BIN chunk";
                else if (mime != "image/png" && mime != "") decoded.error = mime + " is not decoded by the UV view (PNG only)";
                else decoded = decode_png_image(bytes.data() + bin_offset + offset, static_cast<std::size_t>(length));
            }
        }
        if (decoded.mime.empty()) decoded.mime = mime;
        document.images.push_back(std::move(decoded));
    }
    const auto image_of = [&](const nlohmann::json& material, const char* group, const char* key) -> std::optional<std::size_t> {
        const nlohmann::json* holder = &material;
        if (group) {
            if (!material.contains(group) || !material.at(group).is_object()) return std::nullopt;
            holder = &material.at(group);
        }
        if (!holder->contains(key) || !holder->at(key).is_object() || !holder->at(key).contains("index")) return std::nullopt;
        const auto& index = holder->at(key).at("index");
        if (!index.is_number_unsigned() || index.get<std::size_t>() >= textures.size()) return std::nullopt;
        const auto& texture = textures[index.get<std::size_t>()];
        if (!texture.is_object() || !texture.contains("source") || !texture.at("source").is_number_unsigned()) return std::nullopt;
        const auto source = texture.at("source").get<std::size_t>();
        return source < document.images.size() ? std::optional<std::size_t>(source) : std::nullopt;
    };
    for (const auto& material : materials) {
        MaterialTextures slots;
        if (material.is_object()) {
            slots.base_color = image_of(material, "pbrMetallicRoughness", "baseColorTexture");
            slots.metallic_roughness = image_of(material, "pbrMetallicRoughness", "metallicRoughnessTexture");
            slots.normal = image_of(material, nullptr, "normalTexture");
            slots.occlusion = image_of(material, nullptr, "occlusionTexture");
            slots.emissive = image_of(material, nullptr, "emissiveTexture");
        }
        document.materials.push_back(slots);
    }
}

// The texture channels a material offers to the UV view: name, image, the channel extraction (0 = RGB, 1..3 = one
// channel as grey) and the cook channel the 3D preview shows for it (cook_preview.hpp kCookChannels).
struct TextureChannel { std::wstring name; std::size_t image{}; int channel{}; const char* cook{}; };
std::vector<TextureChannel> texture_channels(const Document& document, std::uint32_t material) {
    std::vector<TextureChannel> out;
    if (material >= document.materials.size()) return out;
    const auto& slots = document.materials[material];
    const auto add = [&](const std::optional<std::size_t>& image, const wchar_t* name, int channel, const char* cook) {
        if (image && *image < document.images.size()) out.push_back({name, *image, channel, cook});
    };
    add(slots.base_color, L"Base colour", 0, "base_color");
    add(slots.normal, L"Normal", 0, "normal");
    add(slots.occlusion, L"Occlusion (R)", 1, "occlusion");
    add(slots.metallic_roughness, L"Roughness (G)", 2, "roughness");
    add(slots.metallic_roughness, L"Metallic (B)", 3, "metallic");
    add(slots.emissive, L"Emissive", 0, "emissive");
    return out;
}

std::unique_ptr<Document> load_document(const fs::path& path) {
    auto document = std::make_unique<Document>();
    document->path = path;
    // Same loader as asset.inspect: UVs in the bottom-left UDIM convention, so the canvas reads like Blender's.
    document->loaded = load_gltf_udim(path);
    document->report = inspect_uv(document->loaded.mesh);
    const auto count = document->loaded.mesh.triangles.size();
    document->overlaps.assign(count, 0);
    for (const auto& pair : document->report.overlaps) {
        if (pair.first < count) ++document->overlaps[pair.first];
        if (pair.second < count) ++document->overlaps[pair.second];
    }
    std::map<std::uint32_t, Document::Domain> domains;
    const auto& faces = document->report.faces;
    for (std::size_t i = 0; i < faces.size(); ++i) {
        auto& domain = domains[faces[i].material_domain];
        domain.id = faces[i].material_domain;
        ++domain.faces;
        const bool overlapped = faces[i].triangle < count && document->overlaps[faces[i].triangle];
        if (faces[i].issues.empty() && !overlapped) continue;
        ++domain.diagnostic;
        document->diagnostic.push_back(i);
    }
    std::sort(document->diagnostic.begin(), document->diagnostic.end(),
              [&](std::size_t a, std::size_t b) { return faces[a].triangle < faces[b].triangle; });
    for (const auto& [id, domain] : domains) document->domains.push_back(domain);
    load_glb_textures(*document);
    // The notices count only when they were read from the bytes the importer hashed.
    auto materials = read_preview_glb_materials(path);
    if (materials.note.empty() && !document->loaded.source_files.empty() && materials.sha256 == document->loaded.source_files.front().sha256) {
        document->material_notices = std::move(materials.notices);
        document->material_notices_omitted = materials.notices_omitted;
    }
    return document;
}

enum class JobKind { load, cook, store, verify, service, submit, compare };
enum class Intent { show, open, restore };
constexpr std::uint64_t kMaxVerifyBytes = 2ull << 30; // Report plus outputs hashed per job selection.

struct JobResult {
    JobKind kind{};
    std::unique_ptr<Document> document;
    nlohmann::json manifest;
    std::string error;
    fs::path store;
    std::vector<StoredJob> jobs;          // store listing
    std::optional<StoredJob> job;         // verified job
    Intent intent{};
    std::optional<JobSelection> wanted;   // restore: the exact saved output and hash
    bool cancelled{};
    std::uint64_t generation{};          // request generation that started this job
    std::unique_ptr<JobService> service;  // service: the writable service opened on the worker
    std::string job_id, job_state;        // submit: the submitted job and its terminal state
    ImageComparison comparison;           // compare: the CPU comparison of two capture PNGs
    fs::path first, second, difference;   // compare: its inputs and the published difference image
};

// Shared with the worker; the worker posts only while the window is not closing.
struct Shared {
    std::mutex mutex;
    HWND hwnd{};
    bool closing{};
    std::unique_ptr<JobResult> result;
};

struct PreviewChild {
    HANDLE process{};
    HANDLE job{};
    DWORD pid{};
    fs::path folder;
    fs::path capture;   // Nonempty: a hidden capture child writing this PNG (and its .json receipt).
    HWND view{};        // Docked preview: the child's window in the 3D pane, once it announced itself and was checked.
    bool reopen{};      // Docked preview closing for a refresh: start it again after a clean exit.
};

// Text of the comparison the details pane shows; the same numbers the CLI prints.
std::wstring comparison_text(const ImageComparison& c, const fs::path& first, const fs::path& second, const fs::path& difference) {
    std::string text = "Capture comparison (per-pixel RGB, alpha ignored)\r\n";
    text += "First:  " + narrow(first.wstring()) + " sha256 " + c.first_sha256 + "\r\n";
    text += "Second: " + narrow(second.wstring()) + " sha256 " + c.second_sha256 + "\r\n";
    text += "Size: " + std::to_string(c.width) + " x " + std::to_string(c.height) + " (" + std::to_string(c.compared_pixels) + " pixels)\r\n";
    text += "Mismatching pixels: " + std::to_string(c.mismatching_pixels) + " (" + narrow(number(c.mismatch_fraction * 100.0, 4)) + " %)\r\n";
    text += "Maximum absolute difference: " + std::to_string(c.max_abs_difference) + "; mean: " + narrow(number(c.mean_abs_difference, 4)) + "\r\n";
    if (c.box_left >= 0)
        text += "Mismatch box: left " + std::to_string(c.box_left) + ", top " + std::to_string(c.box_top) + ", right " +
                std::to_string(c.box_right) + ", bottom " + std::to_string(c.box_bottom) + "\r\n";
    if (!difference.empty()) text += "Difference image: " + narrow(difference.wstring()) + " sha256 " + c.difference_sha256 + "\r\n";
    return widen(text);
}

// Test hook: when <variable> names a folder, the worker that finished job <id> creates <folder>/<id>.held and
// waits until <folder>/<id>.release exists (bounded to 60 s) before posting its completion.
void test_barrier(const wchar_t* variable, const std::string& id) {
    wchar_t folder[1024]{};
    const DWORD length = GetEnvironmentVariableW(variable, folder, 1024);
    if (!length || length >= 1024) return;
    const fs::path base(folder);
    std::error_code error;
    { std::ofstream held(base / (widen(id) + L".held")); }
    for (int i = 0; i < 1200 && !fs::exists(base / (widen(id) + L".release"), error); ++i) Sleep(50);
}

// Test hook: the value of an environment variable, or nullopt when unset (UZASSET_TEST_* switches only).
std::optional<std::wstring> test_value(const wchar_t* variable) {
    wchar_t value[1024]{};
    const DWORD length = GetEnvironmentVariableW(variable, value, 1024);
    if (!length || length >= 1024) return std::nullopt;
    return std::wstring(value, length);
}

// Submits one request through `service` and waits for its terminal state off the UI thread; a raised cancel flag
// (closing, a newer request) cancels the owned job so no worker outlives the window.
JobResult run_submission(JobService& service, const fs::path& root, std::string operation, nlohmann::json sources,
                         nlohmann::json parameters, std::shared_ptr<std::atomic<bool>> cancel) {
    JobResult result;
    result.kind = JobKind::submit;
    try {
        const ops::Descriptor* descriptor = ops::find(operation);
        if (!descriptor) throw std::invalid_argument("Unknown operation " + operation);
        parameters = ops::normalize_parameters(operation, parameters); // the registry's types, ranges and defaults
        if (cancel->load()) throw std::runtime_error("cancelled before submission");
        nlohmann::json request{{"schema_version", 1}, {"operation", operation}, {"operation_version", descriptor->version},
                               {"timeout_ms", 300000}, {"options", parameters}};
        nlohmann::json named = nlohmann::json::object();
        for (const auto& name : descriptor->sources) {
            if (!sources.contains(name) || !sources.at(name).is_string() || sources.at(name).get<std::string>().empty())
                throw std::invalid_argument("Missing source path: " + name);
            fs::path given(widen(sources.at(name).get<std::string>()));
            if (given.is_relative()) given = root / given; // root-relative, like the service request's input
            const fs::path path = fs::absolute(given).lexically_normal();
            const fs::path relative = path.lexically_relative(fs::absolute(root).lexically_normal());
            if (relative.empty() || *relative.begin() == L"..")
                throw std::invalid_argument("Source " + name + " is outside the service root");
            named[name] = {{"input", narrow(relative.generic_wstring())}, {"source_sha256", assembly::sha256_file(path)}};
        }
        if (descriptor->sources.size() == 1 && descriptor->sources[0] == "input") {
            request["input"] = named["input"]["input"];
            request["source_sha256"] = named["input"]["source_sha256"];
        } else {
            request["sources"] = named;
        }
        request["idempotency_key"] = "workbench-" + std::to_string(GetTickCount64()) + "-" + std::to_string(GetCurrentProcessId());
        if (cancel->load()) throw std::runtime_error("cancelled before submission");
        const nlohmann::json receipt = service.submit(request);
        result.job_id = receipt.at("id").get<std::string>();
        for (;;) {
            const nlohmann::json state = service.get(result.job_id);
            result.job_state = state.at("state").get<std::string>();
            if (result.job_state == "succeeded" || result.job_state == "failed" || result.job_state == "cancelled") break;
            if (cancel->load() && !result.cancelled) { // the service API is called here, on the worker
                service.cancel(result.job_id);
                result.cancelled = true;
            }
            Sleep(100);
        }
        if (result.job_state == "failed")
            result.error = "Job " + result.job_id + " failed: " + service.get(result.job_id).value("error", std::string("unknown"));
    } catch (const std::exception& failure) {
        result.error = failure.what();
    }
    return result;
}

// Test hook: UZASSET_TEST_OPEN_STORE names the folder File > Open Job Store opens instead of showing the dialog.
std::optional<fs::path> test_store_folder() {
    wchar_t folder[1024]{};
    const DWORD length = GetEnvironmentVariableW(L"UZASSET_TEST_OPEN_STORE", folder, 1024);
    if (!length || length >= 1024) return std::nullopt;
    return fs::path(folder);
}

class Workbench {
public:
    explicit Workbench(const WorkbenchOptions& options) : renderer_(options.renderer), input_(options.input) {}
    Workbench(const Workbench&) = delete;
    Workbench& operator=(const Workbench&) = delete;
    ~Workbench() {
        shutdown();
        if (accelerators_) DestroyAcceleratorTable(accelerators_);
        if (font_) DeleteObject(font_);
    }

    int run() {
        const HINSTANCE instance = GetModuleHandleW(nullptr);
        INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES};
        InitCommonControlsEx(&controls);
        WNDCLASSEXW window_class{sizeof(window_class)};
        window_class.lpfnWndProc = &Workbench::procedure;
        window_class.hInstance = instance;
        window_class.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        window_class.hIconSm = LoadIconW(nullptr, IDI_APPLICATION);
        window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        window_class.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        window_class.lpszClassName = kClassName;
        if (!RegisterClassExW(&window_class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            throw std::runtime_error("Cannot register the workbench window class");
        for (const auto& [name, cursor] : {std::pair{kPaneClassName, IDC_ARROW}, std::pair{kSplitterClassName, IDC_SIZEWE}}) {
            WNDCLASSEXW part{sizeof(part)};
            part.lpfnWndProc = &Workbench::part_procedure;
            part.hInstance = instance;
            part.hCursor = LoadCursorW(nullptr, cursor);
            part.lpszClassName = name;
            if (!RegisterClassExW(&part) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
                throw std::runtime_error("Cannot register the 3D pane classes");
        }
        // The docked preview child announces its window and hands the keyboard focus back with these messages.
        ready_message_ = RegisterWindowMessageW(L"UzAsset3D.PreviewEmbed.Ready");
        focus_message_ = RegisterWindowMessageW(L"UzAsset3D.PreviewEmbed.Focus");
        if (!ready_message_ || !focus_message_) throw std::runtime_error("Cannot register the 3D pane messages");

        // Test hook: UZASSET_TEST_DPI=<96..384> lays the window out as if the monitor had that DPI, so the scaling
        // path is measurable without a high-DPI display.
        if (const auto value = test_value(L"UZASSET_TEST_DPI")) {
            const auto dpi = wcstoul(value->c_str(), nullptr, 10);
            if (dpi >= 96 && dpi <= 384) test_dpi_ = static_cast<UINT>(dpi);
        }
        const UINT system_dpi = test_dpi_ ? test_dpi_ : GetDpiForSystem();
        // Test hook: UZASSET_TEST_HIDDEN keeps every window of this process hidden and never activated, so automated
        // runs never appear on or take focus from the user's desktop; the harness drives it by window messages only.
        hidden_ = test_value(L"UZASSET_TEST_HIDDEN").has_value();
        if (!CreateWindowExW(WS_EX_CONTROLPARENT | (hidden_ ? WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE : 0), kClassName, kTitle,
                             WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
                             MulDiv(1000, system_dpi, 96), MulDiv(700, system_dpi, 96), nullptr, nullptr, instance, this) ||
            !hwnd_)
            throw std::runtime_error("Cannot create the workbench window: " + narrow_message());
        if (dpi_ != system_dpi)
            SetWindowPos(hwnd_, nullptr, 0, 0, scale(1000), scale(700), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

        const ACCEL keys[] = {{FVIRTKEY | FCONTROL, 'O', kOpenId}, {FVIRTKEY, VK_F5, kReloadId},
                              {FVIRTKEY | FCONTROL, '0', kFitId}, {FVIRTKEY | FCONTROL, 'P', kPreviewId},
                              {FVIRTKEY | FCONTROL | FSHIFT, 'P', kCaptureId},
                              {FVIRTKEY | FCONTROL | FSHIFT, VK_LEFT, kOrbitLeftId}, {FVIRTKEY | FCONTROL | FSHIFT, VK_RIGHT, kOrbitRightId},
                              {FVIRTKEY | FCONTROL | FSHIFT, VK_UP, kOrbitUpId}, {FVIRTKEY | FCONTROL | FSHIFT, VK_DOWN, kOrbitDownId},
                              {FVIRTKEY | FCONTROL | FSHIFT, VK_OEM_PLUS, kZoomInId}, {FVIRTKEY | FCONTROL | FSHIFT, VK_OEM_MINUS, kZoomOutId}};
        accelerators_ = CreateAcceleratorTableW(const_cast<ACCEL*>(keys), static_cast<int>(std::size(keys)));

        if (!hidden_) {
            ShowWindow(hwnd_, SW_SHOWDEFAULT);
            UpdateWindow(hwnd_);
            SetFocus(faces_);
        }
        std::error_code folder_error;
        if (!input_.empty() && fs::is_directory(input_, folder_error)) guarded([&] { open_store(input_); });
        else if (!input_.empty()) guarded([&] { start_load(input_); });
        else guarded([&] { restore_selection(); });

        for (;;) {
            HANDLE process = preview_.process;
            const DWORD count = process ? 1 : 0;
            const DWORD wait = MsgWaitForMultipleObjectsEx(count, count ? &process : nullptr, INFINITE,
                                                           QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (count && wait == WAIT_OBJECT_0) {
                guarded([&] { on_preview_exit(); });
                continue;
            }
            if (wait == WAIT_FAILED) return 1;
            MSG message;
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                if (message.message == WM_QUIT) return static_cast<int>(message.wParam);
                const HWND window = hwnd_;
                if (window && accelerators_ && TranslateAcceleratorW(window, accelerators_, &message)) continue;
                if (window && IsDialogMessageW(window, &message)) continue;
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
    }

private:
    std::shared_ptr<Shared> shared_ = std::make_shared<Shared>();
    fs::path renderer_, input_, path_, cook_folder_, capture_output_;
    std::unique_ptr<Document> document_;
    std::thread worker_;
    std::shared_ptr<std::atomic<bool>> cancel_ = std::make_shared<std::atomic<bool>>(false);
    std::function<void()> next_;  // Store/verify request waiting for a cancelled one to report back.
    std::uint64_t generation_{};  // Bumped by every store/verify request; older completions are superseded.
    JobKind job_kind_{};
    bool busy_{}, shut_down_{}, hidden_{};
    PreviewChild preview_;
    std::wstring message_;
    std::unordered_map<std::size_t, int> rows_;
    std::size_t shown_{}, matching_{};
    std::optional<std::uint32_t> material_;
    fs::path store_;                              // Job store being browsed (read-only).
    std::unique_ptr<JobService> service_;         // Writable service deliberately opened here (holds the store lock).
    fs::path service_root_, service_store_;
    std::string open_after_listing_;              // Submitted job to select (and open when it succeeded) once listed.
    bool open_submitted_{};
    HWND form_{}, form_operation_{}, form_request_{}, form_hint_{}; // Submission form (operation, sources, parameters).
    std::vector<StoredJob> jobs_;                 // Its jobs as last listed; reread before any use.
    std::optional<JobSelection> pending_job_;     // Job output being loaded; checked against its receipt hash.
    std::optional<JobSelection> loaded_job_;      // Job output currently shown.
    HWND hwnd_{}, toolbar_{}, status_{}, material_label_{}, material_combo_{}, face_label_{}, faces_{}, uv_{},
         focus_{}, ops_label_{}, ops_list_{}, jobs_label_{}, jobs_list_{}, details_{}, camera_label_{}, camera_combo_{},
         channel_label_{}, channel_combo_{}, details_label_{}, splitter_{}, pane_{};
    // Docked 3D pane: the UV view's share of the width it shares with the pane (the splitter moves it), and the
    // messages of the embedded preview child (preview.cpp registers the same names).
    double split_{0.5};
    int split_shared_{};          // Width the UV view and the pane share, as last laid out.
    int drag_origin_{-1};         // Splitter drag: the grab point inside the splitter, -1 when not dragging.
    UINT ready_message_{}, focus_message_{};
    std::vector<TextureChannel> channels_;   // The channel combo's entries after "Checker", for the chosen material.
    UvBackground background_;                // The texture channel the UV view borrows while a channel is chosen.
    HMENU menu_{};
    HACCEL accelerators_{};
    HFONT font_{};
    UINT dpi_{96}, test_dpi_{};
    int text_height_{16};
    std::wstring last_capture_;   // Status text of the last hidden capture (published path or failure).
    // Reference camera of the 3D preview and captures (View > Orbit/Zoom): offsets from the chosen preset, reproduced
    // exactly by the cook (CookCamera yaw_deg, pitch_deg, distance_factor) and recorded in every capture receipt.
    double yaw_deg_{0}, pitch_deg_{0}, distance_factor_{1.2};

    // The camera preset the combo shows (cook_preview.hpp presets without "custom").
    std::string camera_preset() const {
        const auto row = camera_combo_ ? SendMessageW(camera_combo_, CB_GETCURSEL, 0, 0) : CB_ERR;
        if (row == CB_ERR) return "three-quarter";
        int index = 0;
        for (const char* preset : kCookCameraPresets) {
            if (std::string(preset) == "custom") continue;
            if (index++ == row) return preset;
        }
        return "three-quarter";
    }

    std::wstring camera_text() const {
        return widen(camera_preset()) + L" yaw " + number(yaw_deg_, 0) + L" pitch " + number(pitch_deg_, 0) + L" zoom " + number(distance_factor_, 3);
    }

    // The cook channel of the 3D preview: the UV background channel when one is chosen, else the full material.
    std::string cook_channel() const {
        const auto row = channel_combo_ ? SendMessageW(channel_combo_, CB_GETCURSEL, 0, 0) : CB_ERR;
        if (row == CB_ERR || row == 0 || static_cast<std::size_t>(row) > channels_.size()) return "material";
        return channels_[static_cast<std::size_t>(row) - 1].cook;
    }

    // Orbit and zoom steps: yaw wraps into -180..180, pitch stays within -85..85, the distance factor within 0.3..10.
    void orbit(double yaw, double pitch, double zoom) {
        yaw_deg_ = std::remainder(yaw_deg_ + yaw, 360.0);
        if (yaw_deg_ <= -180.0) yaw_deg_ += 360.0;
        pitch_deg_ = std::clamp(pitch_deg_ + pitch, -85.0, 85.0);
        distance_factor_ = std::clamp(distance_factor_ * zoom, 0.3, 10.0);
        message_ = L"3D camera " + camera_text() + L" (applies to the next 3D preview or capture)";
        update_status();
    }

    int scale(int value) const { return MulDiv(value, static_cast<int>(dpi_), 96); }

    std::string narrow_message() const {
        std::string out;
        for (const wchar_t c : message_) out += c < 128 ? static_cast<char>(c) : '?';
        return out;
    }

    // Commands report failures in the status bar; nothing escapes a window procedure.
    template<class F> void guarded(F&& action) noexcept {
        try {
            action();
        } catch (const std::exception& error) {
            report_error(widen(error.what()));
        } catch (...) {
            report_error(L"Unexpected internal error");
        }
    }

    void report_error(const std::wstring& text) noexcept {
        try {
            message_ = L"Error: " + text;
            update_commands();
            update_status();
        } catch (...) {
            if (status_) SendMessageW(status_, SB_SETTEXTW, 0, reinterpret_cast<LPARAM>(L"Error"));
        }
    }

    static LRESULT CALLBACK procedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
        auto* self = reinterpret_cast<Workbench*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            self = static_cast<Workbench*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            self->hwnd_ = hwnd;
            self->shared_->hwnd = hwnd;
        }
        if (!self) return DefWindowProcW(hwnd, message, wparam, lparam);
        if (message == WM_NCDESTROY) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            self->hwnd_ = nullptr;
            return DefWindowProcW(hwnd, message, wparam, lparam);
        }
        try {
            return self->handle(message, wparam, lparam);
        } catch (const std::exception& error) {
            self->report_error(widen(error.what()));
        } catch (...) {
            self->report_error(L"Unexpected internal error");
        }
        return message == WM_CREATE ? -1 : 0;
    }

    LRESULT handle(UINT message, WPARAM wparam, LPARAM lparam) {
        switch (message) {
        case WM_CREATE:
            create_controls();
            return 0;
        case WM_SIZE:
            layout();
            return 0;
        case WM_GETMINMAXINFO: {
            auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
            info->ptMinTrackSize = {scale(800), scale(520)};
            return 0;
        }
        case WM_DPICHANGED: {
            if (test_dpi_) return 0; // A forced test DPI ignores the monitor's.
            dpi_ = HIWORD(wparam);
            update_font();
            const auto* rect = reinterpret_cast<const RECT*>(lparam);
            SetWindowPos(hwnd_, nullptr, rect->left, rect->top, rect->right - rect->left, rect->bottom - rect->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            layout();
            return 0;
        }
        case WM_ACTIVATE:
            if (LOWORD(wparam) == WA_INACTIVE) {
                const HWND focus = GetFocus();
                if (focus && IsChild(hwnd_, focus)) focus_ = focus;
            }
            break;
        case WM_SETFOCUS:
            SetFocus(focus_ && IsWindow(focus_) && IsWindowEnabled(focus_) ? focus_ : faces_);
            return 0;
        case WM_SETCURSOR:
            if (busy_ && LOWORD(lparam) == HTCLIENT) {
                SetCursor(LoadCursorW(nullptr, IDC_APPSTARTING));
                return TRUE;
            }
            break;
        case WM_COMMAND:
            on_command(LOWORD(wparam), HIWORD(wparam), reinterpret_cast<HWND>(lparam));
            return 0;
        case kJobDone:
            on_job_done();
            return 0;
        case kUvSelection:
            on_uv_selection(static_cast<std::size_t>(wparam));
            return 0;
        case kTestFocus:
            if (hidden_)
                if (const HWND target = GetDlgItem(hwnd_, static_cast<int>(wparam))) SetFocus(target);
            return 0;
        case WM_CLOSE:
            shutdown();
            DestroyWindow(hwnd_);
            return 0;
        case WM_DESTROY:
            if (uv_) uv_view_set_mesh(uv_, nullptr, nullptr);
            PostQuitMessage(0);
            return 0;
        default:
            break;
        }
        return DefWindowProcW(hwnd_, message, wparam, lparam);
    }

    HWND child(DWORD ex_style, const wchar_t* type, const wchar_t* text, DWORD style, int id) {
        const HWND window = CreateWindowExW(ex_style, type, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, hwnd_,
                                            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                            GetModuleHandleW(nullptr), nullptr);
        if (!window) throw std::runtime_error("Cannot create a workbench control");
        return window;
    }

    void create_controls() {
        dpi_ = test_dpi_ ? test_dpi_ : GetDpiForWindow(hwnd_);

        menu_ = CreateMenu();
        const HMENU file = CreatePopupMenu(), view = CreatePopupMenu();
        AppendMenuW(file, MF_STRING, kOpenId, L"&Open GLB/glTF...\tCtrl+O");
        AppendMenuW(file, MF_STRING, kReloadId, L"&Reload\tF5");
        AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(file, MF_STRING, kOpenStoreId, L"Open &Job Store...");
        AppendMenuW(file, MF_STRING, kOpenJobId, L"Open Selected Job Res&ult");
        AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(file, MF_STRING, kServiceId, L"Open &Writable Job Service...");
        AppendMenuW(file, MF_STRING, kSubmitId, L"&Submit Operation...");
        AppendMenuW(file, MF_STRING, kCancelSubmitId, L"&Cancel Submitted Job");
        AppendMenuW(file, MF_STRING, kRepairFaceId, L"Repair Selected UV &Face");
        AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(file, MF_STRING, kCompareId, L"Co&mpare Capture With Reference...");
        AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(file, MF_STRING, kRendererId, L"Choose &Renderer DLL...");
        AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(file, MF_STRING, kExitId, L"E&xit");
        AppendMenuW(view, MF_STRING, kFitId, L"&Fit UV View\tCtrl+0");
        AppendMenuW(view, MF_STRING, kPreviewId, L"3D &Preview (show or refresh in the 3D pane)\tCtrl+P");
        AppendMenuW(view, MF_STRING, kClosePreviewId, L"Clo&se 3D Preview");
        AppendMenuW(view, MF_STRING, kCaptureId, L"&Capture 3D Preview...\tCtrl+Shift+P");
        AppendMenuW(view, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(view, MF_STRING, kOrbitLeftId, L"3D Orbit &Left 15 deg\tCtrl+Shift+Left");
        AppendMenuW(view, MF_STRING, kOrbitRightId, L"3D Orbit &Right 15 deg\tCtrl+Shift+Right");
        AppendMenuW(view, MF_STRING, kOrbitUpId, L"3D Orbit &Up 15 deg\tCtrl+Shift+Up");
        AppendMenuW(view, MF_STRING, kOrbitDownId, L"3D Orbit &Down 15 deg\tCtrl+Shift+Down");
        AppendMenuW(view, MF_STRING, kZoomInId, L"3D Zoom &In\tCtrl+Shift+Plus");
        AppendMenuW(view, MF_STRING, kZoomOutId, L"3D Zoom &Out\tCtrl+Shift+Minus");
        AppendMenuW(view, MF_STRING, kCameraResetId, L"3D Camera R&eset");
        AppendMenuW(menu_, MF_POPUP, reinterpret_cast<UINT_PTR>(file), L"&File");
        AppendMenuW(menu_, MF_POPUP, reinterpret_cast<UINT_PTR>(view), L"&View");
        SetMenu(hwnd_, menu_);

        toolbar_ = child(0, TOOLBARCLASSNAMEW, nullptr, TBSTYLE_FLAT | TBSTYLE_TOOLTIPS | CCS_TOP, kToolbarId);
        SendMessageW(toolbar_, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
        SendMessageW(toolbar_, TB_LOADIMAGES, dpi_ >= 144 ? IDB_STD_LARGE_COLOR : IDB_STD_SMALL_COLOR,
                     reinterpret_cast<LPARAM>(HINST_COMMCTRL));
        SendMessageW(toolbar_, TB_SETMAXTEXTROWS, 0, 0); // Button strings become tooltips.
        TBBUTTON buttons[] = {
            {STD_FILEOPEN, kOpenId, TBSTATE_ENABLED, BTNS_BUTTON, {}, 0,
             reinterpret_cast<INT_PTR>(L"Open GLB/glTF (Ctrl+O)")},
            {STD_REDOW, kReloadId, 0, BTNS_BUTTON, {}, 0, reinterpret_cast<INT_PTR>(L"Reload from disk (F5)")},
            {0, 0, TBSTATE_ENABLED, BTNS_SEP, {}, 0, 0},
            {STD_FIND, kFitId, 0, BTNS_BUTTON, {}, 0, reinterpret_cast<INT_PTR>(L"Fit UV view (Ctrl+0)")},
            {STD_PRINTPRE, kPreviewId, 0, BTNS_BUTTON, {}, 0,
             reinterpret_cast<INT_PTR>(L"Show or refresh the 3D preview in the 3D pane (Ctrl+P)")},
        };
        SendMessageW(toolbar_, TB_ADDBUTTONSW, std::size(buttons), reinterpret_cast<LPARAM>(buttons));
        SendMessageW(toolbar_, TB_AUTOSIZE, 0, 0);

        status_ = child(0, STATUSCLASSNAMEW, L"", SBARS_SIZEGRIP | SBT_TOOLTIPS, kStatusId);
        int parts[] = {-1};
        SendMessageW(status_, SB_SETPARTS, 1, reinterpret_cast<LPARAM>(parts));

        ops_label_ = child(0, WC_STATICW, L"Registered &operations", SS_LEFT, kOpsLabelId);
        ops_list_ = child(WS_EX_CLIENTEDGE, WC_LISTBOXW, L"",
                          WS_TABSTOP | WS_VSCROLL | LBS_NOINTEGRALHEIGHT | LBS_HASSTRINGS, kOpsListId);
        jobs_label_ = child(0, WC_STATICW, L"&Jobs (no store open)", SS_LEFT, kJobsLabelId);
        jobs_list_ = child(WS_EX_CLIENTEDGE, WC_LISTBOXW, L"",
                           WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | LBS_HASSTRINGS, kJobsListId);
        // Each list, combo and edit follows its label, which names it for UI Automation and screen readers.
        details_label_ = child(0, WC_STATICW, L"&Details", SS_LEFT, kDetailsLabelId);
        details_ = child(WS_EX_CLIENTEDGE, WC_EDITW, L"",
                         WS_TABSTOP | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL |
                             ES_AUTOHSCROLL, kDetailsId);
        SendMessageW(details_, EM_SETLIMITTEXT, 65536, 0);
        for (const auto& descriptor : ops::registry()) {
            const auto text = widen(descriptor.name) + L" v" + std::to_wstring(descriptor.version);
            SendMessageW(ops_list_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
        }
        material_label_ = child(0, WC_STATICW, L"&Material", SS_LEFT, kMaterialLabelId);
        material_combo_ = child(0, WC_COMBOBOXW, L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, kMaterialId);
        camera_label_ = child(0, WC_STATICW, L"3D &camera (preset, by the camera's side of the model)", SS_LEFT, kCameraLabelId);
        camera_combo_ = child(0, WC_COMBOBOXW, L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, kCameraId);
        for (const char* preset : kCookCameraPresets)
            if (std::string(preset) != "custom") SendMessageW(camera_combo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(widen(preset).c_str()));
        SendMessageW(camera_combo_, CB_SETCURSEL, 0, 0);
        channel_label_ = child(0, WC_STATICW, L"UV background (&texture channel of the material)", SS_LEFT, kChannelLabelId);
        channel_combo_ = child(0, WC_COMBOBOXW, L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, kChannelId);
        face_label_ = child(0, WC_STATICW, L"Diagnostic &faces", SS_LEFT, kFaceLabelId);
        faces_ = child(WS_EX_CLIENTEDGE, WC_LISTBOXW, L"",
                       WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | LBS_HASSTRINGS, kFaceListId);
        uv_ = create_uv_view(hwnd_, kUvId);
        if (!uv_) throw std::runtime_error("Cannot create the UV view");
        const auto style = GetWindowLongPtrW(uv_, GWL_STYLE);
        if (!(style & WS_TABSTOP)) SetWindowLongPtrW(uv_, GWL_STYLE, style | WS_TABSTOP);
        // The docked 3D pane beside the UV view, with the splitter between them; both are tab stops and their window
        // text is their accessible name (the pane's text also tells the preview state).
        splitter_ = child(0, kSplitterClassName, L"Splitter between the UV view and the 3D preview", WS_TABSTOP, kSplitterId);
        pane_ = child(0, kPaneClassName, L"3D preview: not running", WS_TABSTOP | WS_CLIPCHILDREN, kPaneId);

        update_font();
        populate_materials();
        update_commands();
        update_status();
        layout(); // A window that is never shown (hidden test runs) receives no first WM_SIZE.
    }

    void update_font() {
        NONCLIENTMETRICSW metrics{sizeof(metrics)};
        if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi_))
            throw std::runtime_error("Cannot read the system message font");
        const HFONT font = CreateFontIndirectW(&metrics.lfMessageFont);
        if (!font) throw std::runtime_error("Cannot create the interface font");
        for (const HWND window : {toolbar_, status_, material_label_, material_combo_, face_label_, faces_, uv_,
                                  ops_label_, ops_list_, jobs_label_, jobs_list_, details_, camera_label_, camera_combo_,
                                  channel_label_, channel_combo_, details_label_})
            if (window) SendMessageW(window, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        if (font_) DeleteObject(font_);
        font_ = font;
        if (const HDC dc = GetDC(hwnd_)) {
            const HGDIOBJ old = SelectObject(dc, font_);
            TEXTMETRICW text{};
            if (GetTextMetricsW(dc, &text)) text_height_ = text.tmHeight;
            SelectObject(dc, old);
            ReleaseDC(hwnd_, dc);
        }
    }

    void layout() {
        if (!toolbar_ || !status_) return;
        SendMessageW(toolbar_, TB_AUTOSIZE, 0, 0);
        SendMessageW(status_, WM_SIZE, 0, 0);
        RECT client{}, bar{}, status{};
        GetClientRect(hwnd_, &client);
        GetWindowRect(toolbar_, &bar);
        GetWindowRect(status_, &status);
        const int top = bar.bottom - bar.top, bottom = client.bottom - (status.bottom - status.top);
        const int margin = scale(8), label = text_height_ + scale(4);
        // Job column (operations, jobs, provenance) on the left; the asset columns keep their layout in the rest.
        const int jobs = std::clamp(static_cast<int>(client.right) * 26 / 100, scale(180), scale(360));
        const int height = std::max(bottom - top - 2 * margin - 4 * label, scale(60));
        int y = top + margin;
        MoveWindow(ops_label_, margin, y, jobs, label, TRUE);
        y += label;
        MoveWindow(ops_list_, margin, y, jobs, height * 22 / 100, TRUE);
        y += height * 22 / 100;
        MoveWindow(jobs_label_, margin, y, jobs, label, TRUE);
        y += label;
        MoveWindow(jobs_list_, margin, y, jobs, height * 28 / 100, TRUE);
        y += height * 28 / 100 + margin;
        MoveWindow(details_label_, margin, y, jobs, label, TRUE);
        y += label;
        MoveWindow(details_, margin, y, jobs, std::max(bottom - margin - y, scale(40)), TRUE);
        const int origin = margin + jobs, width = client.right - origin;
        const int left = std::max(scale(160), std::min(std::clamp(width * 34 / 100, scale(220), scale(440)),
                                                        width - scale(240)));
        y = top + margin;
        MoveWindow(material_label_, origin + margin, y, left, label, TRUE);
        y += label;
        MoveWindow(material_combo_, origin + margin, y, left, scale(320), TRUE);
        RECT combo{};
        GetWindowRect(material_combo_, &combo);
        y += combo.bottom - combo.top + margin;
        MoveWindow(camera_label_, origin + margin, y, left, label, TRUE);
        y += label;
        MoveWindow(camera_combo_, origin + margin, y, left, scale(240), TRUE);
        GetWindowRect(camera_combo_, &combo);
        y += combo.bottom - combo.top + margin;
        MoveWindow(channel_label_, origin + margin, y, left, label, TRUE);
        y += label;
        MoveWindow(channel_combo_, origin + margin, y, left, scale(240), TRUE);
        GetWindowRect(channel_combo_, &combo);
        y += combo.bottom - combo.top + margin;
        MoveWindow(face_label_, origin + margin, y, left, label, TRUE);
        y += label;
        MoveWindow(faces_, origin + margin, y, left, std::max(bottom - margin - y, scale(40)), TRUE);
        const int x = origin + margin + left + margin;
        // The UV view and the docked 3D pane share the rest, split by the splitter; each keeps at least 32 px (DPI-
        // scaled) when there is room for both.
        const int rest = std::max(static_cast<int>(client.right) - x - margin, 1), tall = std::max(bottom - top - 2 * margin, 1);
        const int grip = scale(6), least = scale(32);
        split_shared_ = std::max(rest - grip, 2);
        int uv_width = split_shared_ / 2;
        if (split_shared_ >= 2 * least)
            uv_width = std::clamp(static_cast<int>(std::lround(split_shared_ * split_)), least, split_shared_ - least);
        MoveWindow(uv_, x, top + margin, uv_width, tall, TRUE);
        MoveWindow(splitter_, x + uv_width, top + margin, grip, tall, TRUE);
        MoveWindow(pane_, x + uv_width + grip, top + margin, split_shared_ - uv_width, tall, TRUE);
    }

    // The splitter puts the UV view's right edge at `uv_width` pixels (clamped by layout).
    void set_split(int uv_width) {
        if (split_shared_ <= 0) return;
        split_ = std::clamp(static_cast<double>(uv_width) / split_shared_, 0.0, 1.0);
        layout();
        RECT uv{};
        GetWindowRect(uv_, &uv);
        message_ = L"UV view " + std::to_wstring(uv.right - uv.left) + L" px, 3D pane " +
                   std::to_wstring(std::max(split_shared_ - static_cast<int>(uv.right - uv.left), 0)) + L" px wide";
        update_status();
    }

    int uv_width() const {
        RECT uv{};
        GetWindowRect(uv_, &uv);
        return uv.right - uv.left;
    }

    // Splitter: drag with the mouse (captured while the button is down) or move with the arrow keys (16 px, DPI-
    // scaled), Home (smallest UV view) and End (smallest 3D pane).
    LRESULT splitter_message(UINT message, WPARAM wparam, LPARAM lparam) {
        switch (message) {
        case WM_GETDLGCODE:
            return DLGC_WANTARROWS;
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
            InvalidateRect(splitter_, nullptr, TRUE);
            return 0;
        case WM_LBUTTONDOWN:
            SetFocus(splitter_);
            SetCapture(splitter_);
            drag_origin_ = static_cast<short>(LOWORD(lparam));
            return 0;
        case WM_MOUSEMOVE:
            if (drag_origin_ >= 0 && (wparam & MK_LBUTTON)) set_split(uv_width() + static_cast<short>(LOWORD(lparam)) - drag_origin_);
            return 0;
        case WM_LBUTTONUP:
            if (drag_origin_ >= 0) {
                drag_origin_ = -1;
                ReleaseCapture();
            }
            return 0;
        case WM_CAPTURECHANGED:
            drag_origin_ = -1;
            return 0;
        case WM_KEYDOWN:
            if (wparam == VK_LEFT) set_split(uv_width() - scale(16));
            else if (wparam == VK_RIGHT) set_split(uv_width() + scale(16));
            else if (wparam == VK_HOME) set_split(0);
            else if (wparam == VK_END) set_split(split_shared_);
            else break;
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            const HDC dc = BeginPaint(splitter_, &paint);
            RECT area{};
            GetClientRect(splitter_, &area);
            FillRect(dc, &area, GetSysColorBrush(COLOR_BTNFACE));
            RECT line{area.right / 2, area.top, area.right / 2 + 1, area.bottom};
            FillRect(dc, &line, GetSysColorBrush(COLOR_BTNSHADOW));
            if (GetFocus() == splitter_) DrawFocusRect(dc, &area);
            EndPaint(splitter_, &paint);
            return 0;
        }
        default:
            break;
        }
        return DefWindowProcW(splitter_, message, wparam, lparam);
    }

    // The docked 3D pane: the preview child's window fills it while one runs; otherwise it shows its state. Focus
    // entering the pane goes on to the child's window; the child hands it back with focus_message_ on Tab.
    LRESULT pane_message(UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == ready_message_ && ready_message_) {
            on_preview_ready(reinterpret_cast<HWND>(wparam), static_cast<DWORD>(lparam));
            return 0;
        }
        if (message == focus_message_ && focus_message_) {
            if (const HWND next = GetNextDlgTabItem(hwnd_, pane_, wparam != 0)) SetFocus(next);
            return 0;
        }
        switch (message) {
        case WM_GETDLGCODE: {
            const auto* key = reinterpret_cast<const MSG*>(lparam);
            return key && key->message == WM_KEYDOWN && key->wParam == VK_RETURN ? DLGC_WANTMESSAGE : 0;
        }
        case WM_SETFOCUS:
            if (preview_.view && IsWindow(preview_.view)) SetFocus(preview_.view);
            else InvalidateRect(pane_, nullptr, TRUE);
            return 0;
        case WM_KILLFOCUS:
            InvalidateRect(pane_, nullptr, TRUE);
            return 0;
        case WM_LBUTTONDOWN:
            SetFocus(pane_);
            return 0;
        case WM_KEYDOWN:
            if (wparam == VK_RETURN) {
                PostMessageW(hwnd_, WM_COMMAND, kPreviewId, 0);
                return 0;
            }
            break;
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            const HDC dc = BeginPaint(pane_, &paint);
            RECT area{};
            GetClientRect(pane_, &area);
            FillRect(dc, &area, GetSysColorBrush(COLOR_BTNFACE));
            DrawEdge(dc, &area, EDGE_SUNKEN, BF_RECT);
            if (!preview_.view) {
                wchar_t text[256]{};
                GetWindowTextW(pane_, text, static_cast<int>(std::size(text)));
                const std::wstring shown = std::wstring(text) + (document_ && !preview_.process ? L"\nPress Enter or Ctrl+P to show the loaded asset here." : L"");
                const HGDIOBJ old = SelectObject(dc, font_);
                SetBkMode(dc, TRANSPARENT);
                SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
                RECT box = area;
                InflateRect(&box, -scale(8), -scale(8));
                DrawTextW(dc, shown.c_str(), -1, &box, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
                SelectObject(dc, old);
                if (GetFocus() == pane_) DrawFocusRect(dc, &area);
            }
            EndPaint(pane_, &paint);
            return 0;
        }
        default:
            break;
        }
        return DefWindowProcW(pane_, message, wparam, lparam);
    }

    // Window procedure of the pane and the splitter: the workbench is their parent's GWLP_USERDATA.
    static LRESULT CALLBACK part_procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        auto* self = reinterpret_cast<Workbench*>(GetWindowLongPtrW(GetParent(window), GWLP_USERDATA));
        if (!self || (window != self->pane_ && window != self->splitter_)) return DefWindowProcW(window, message, wparam, lparam);
        try {
            return window == self->pane_ ? self->pane_message(message, wparam, lparam) : self->splitter_message(message, wparam, lparam);
        } catch (const std::exception& error) {
            self->report_error(widen(error.what()));
        } catch (...) {
            self->report_error(L"Unexpected internal error");
        }
        return 0;
    }

    void set_pane_text(const std::wstring& text) {
        if (!pane_) return;
        SetWindowTextW(pane_, text.c_str());
        InvalidateRect(pane_, nullptr, TRUE);
    }

    // The child's window announced itself: it must be the launched preview's own window, a child of the pane.
    void on_preview_ready(HWND view, DWORD pid) {
        DWORD owner{};
        if (!preview_.process || !preview_.capture.empty() || !view || pid != preview_.pid ||
            !GetWindowThreadProcessId(view, &owner) || owner != preview_.pid || GetParent(view) != pane_) {
            message_ = L"Error: a window that is not the launched 3D preview tried to join the 3D pane; ignored";
            update_status();
            return;
        }
        preview_.view = view;
        set_pane_text(L"3D preview: running (PID " + std::to_wstring(preview_.pid) + L")");
        if (GetFocus() == pane_) SetFocus(view);
        update_commands();
        update_status();
    }

    void enable(int id, bool on) {
        SendMessageW(toolbar_, TB_ENABLEBUTTON, id, MAKELPARAM(on ? TRUE : FALSE, 0));
        EnableMenuItem(menu_, id, MF_BYCOMMAND | (on ? MF_ENABLED : MF_GRAYED));
    }

    void update_commands() {
        if (!toolbar_ || !menu_) return;
        const bool loaded = document_ != nullptr;
        enable(kOpenId, !busy_ && !preview_.process);
        enable(kReloadId, !busy_ && !preview_.process && !path_.empty());
        enable(kFitId, loaded);
        // Ctrl+P while the docked preview runs refreshes it (close, cook again, reopen).
        enable(kPreviewId, !busy_ && loaded && (!preview_.process || preview_.view));
        EnableMenuItem(menu_, kClosePreviewId, MF_BYCOMMAND | (preview_.view ? MF_ENABLED : MF_GRAYED));
        EnableMenuItem(menu_, kCaptureId, MF_BYCOMMAND | (!busy_ && loaded && !preview_.process ? MF_ENABLED : MF_GRAYED));
        EnableMenuItem(menu_, kCompareId, MF_BYCOMMAND | (busy_ ? MF_GRAYED : MF_ENABLED));
        EnableMenuItem(menu_, kRendererId, MF_BYCOMMAND | (busy_ ? MF_GRAYED : MF_ENABLED));
        if (camera_combo_) EnableWindow(camera_combo_, !preview_.process);
        EnableMenuItem(menu_, kOpenStoreId, MF_BYCOMMAND | (busy_ ? MF_GRAYED : MF_ENABLED));
        const bool job = jobs_list_ && SendMessageW(jobs_list_, LB_GETCURSEL, 0, 0) != LB_ERR;
        EnableMenuItem(menu_, kOpenJobId, MF_BYCOMMAND | (!busy_ && !preview_.process && job ? MF_ENABLED : MF_GRAYED));
        EnableWindow(material_combo_, loaded);
        if (channel_combo_) EnableWindow(channel_combo_, loaded && !channels_.empty());
    }

    // The material the texture channels belong to: the chosen domain, or the first domain under "All materials".
    std::optional<std::uint32_t> texture_material() const {
        if (!document_) return std::nullopt;
        if (material_) return material_;
        if (document_->domains.empty()) return std::nullopt;
        return document_->domains.front().id;
    }

    // Rebuilds the channel combo for the current material and restores the checker.
    void populate_channels() {
        if (!channel_combo_) return;
        SendMessageW(channel_combo_, CB_RESETCONTENT, 0, 0);
        channels_.clear();
        if (uv_) uv_view_set_background(uv_, nullptr);
        background_ = {};
        SendMessageW(channel_combo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Checker"));
        if (const auto material = texture_material()) {
            channels_ = texture_channels(*document_, *material);
            for (const auto& channel : channels_)
                SendMessageW(channel_combo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>((channel.name + L" (material " + std::to_wstring(*material) + L")").c_str()));
        }
        SendMessageW(channel_combo_, CB_SETCURSEL, 0, 0);
        EnableWindow(channel_combo_, document_ && !channels_.empty());
    }

    // The chosen channel becomes the UV view's background: RGB as is, or one channel as grey; an image that could not
    // be decoded shows the reason in the status bar and keeps the checker.
    void on_channel_change() {
        const auto row = SendMessageW(channel_combo_, CB_GETCURSEL, 0, 0);
        if (uv_) uv_view_set_background(uv_, nullptr);
        background_ = {};
        if (row == CB_ERR || row == 0 || !document_ || static_cast<std::size_t>(row) > channels_.size()) {
            update_status();
            return;
        }
        const auto& channel = channels_[static_cast<std::size_t>(row) - 1];
        const auto& image = document_->images[channel.image];
        const auto material = texture_material();
        if (!image.error.empty() || image.rgba.empty()) {
            message_ = L"Error: texture " + channel.name + L" of material " + std::to_wstring(material.value_or(0)) + L": " + widen(image.error.empty() ? "no pixels" : image.error);
            SendMessageW(channel_combo_, CB_SETCURSEL, 0, 0);
            update_status();
            return;
        }
        background_.width = image.width;
        background_.height = image.height;
        background_.bgra.resize(std::size_t(image.width) * image.height * 4);
        for (std::size_t i = 0; i < std::size_t(image.width) * image.height; ++i) {
            const std::uint8_t* p = image.rgba.data() + i * 4;
            std::uint8_t* q = background_.bgra.data() + i * 4;
            if (channel.channel == 0) { q[0] = p[2]; q[1] = p[1]; q[2] = p[0]; }
            else { const std::uint8_t value = p[channel.channel - 1]; q[0] = q[1] = q[2] = value; }
            q[3] = 255;
        }
        std::wstring name = channel.name;
        for (auto& c : name) c = static_cast<wchar_t>(towlower(c));
        background_.label = L"texture " + name + L" of material " + std::to_wstring(material.value_or(0)) + L" (" + std::to_wstring(image.width) + L"x" + std::to_wstring(image.height) + L")";
        if (uv_) uv_view_set_background(uv_, &background_);
        message_.clear();
        update_status();
    }

    void update_status() {
        if (!status_) return;
        std::vector<std::wstring> parts;
        if (!message_.empty()) parts.push_back(message_);
        if (busy_) parts.emplace_back(job_kind_ == JobKind::load ? L"Busy: loading and inspecting"
                                      : job_kind_ == JobKind::compare ? L"Busy: comparing captures"
                                                                      : L"Busy: cooking 3D preview");
        if (document_) {
            const auto& report = document_->report;
            parts.push_back(document_->path.filename().wstring());
            parts.push_back(std::to_wstring(document_->loaded.mesh.triangles.size()) + L" triangles");
            parts.push_back(std::to_wstring(document_->diagnostic.size()) + L" diagnostic faces");
            parts.push_back(std::to_wstring(report.overlaps.size()) + L" overlap pairs" +
                            (report.overlap_complete ? L"" : L" (overlap check incomplete: candidate cap)"));
            if (report.minimum_density_px_cm)
                parts.push_back(L"min density " + number(*report.minimum_density_px_cm, 2) + L" px/cm");
            parts.push_back(matching_ > shown_
                ? L"list truncated: showing " + std::to_wstring(shown_) + L" of " + std::to_wstring(matching_)
                : L"list " + std::to_wstring(shown_) + L" faces");
            if (const auto selected = uv_ ? uv_view_selected_face(uv_) : std::nullopt)
                parts.push_back(L"selected triangle " + std::to_wstring(*selected) + L" (linked to the 3D highlight)");
            parts.push_back(L"camera " + camera_text());
            parts.push_back(L"3D shows " + widen(cook_channel()));
            if (!background_.label.empty()) parts.push_back(background_.label);
            else if (!document_->texture_note.empty()) parts.push_back(widen(document_->texture_note));
            if (const auto notices = document_->material_notices.size() + document_->material_notices_omitted)
                parts.push_back(std::to_wstring(notices) + L" material notices: the UV and 3D material views are not full material parity");
        } else if (!busy_ && message_.empty()) {
            parts.emplace_back(L"No asset loaded");
        }
        if (preview_.process)
            parts.push_back((preview_.capture.empty() ? L"3D preview running (PID " : L"3D capture running (PID ") + std::to_wstring(preview_.pid) + L")");
        if (!last_capture_.empty()) parts.push_back(last_capture_);
        if (!store_.empty()) parts.push_back(L"store " + std::to_wstring(jobs_.size()) + L" jobs");
        if (loaded_job_)
            parts.push_back(L"result job " + widen(loaded_job_->job) + L" output " + widen(loaded_job_->output) +
                            L" from " + loaded_job_->store.filename().wstring() + L" (hash verified)");
        if (document_ && !document_->loaded.source_files.empty()) {
            const auto& sources = document_->loaded.source_files;
            parts.push_back(L"SHA-256 " + widen(sources.front().sha256) +
                            (sources.size() > 1 ? L" (+" + std::to_wstring(sources.size() - 1) + L" files)"
                                                : std::wstring()));
        }
        std::wstring text;
        for (const auto& part : parts) text += (text.empty() ? L"" : L" | ") + part;
        SendMessageW(status_, SB_SETTEXTW, 0, reinterpret_cast<LPARAM>(text.c_str()));
    }

    std::optional<fs::path> choose_file(const wchar_t* filter, const wchar_t* title) {
        if (hidden_) return std::nullopt; // hidden test runs never open a dialog
        std::wstring buffer(32768, L'\0');
        OPENFILENAMEW dialog{sizeof(dialog)};
        dialog.hwndOwner = hwnd_;
        dialog.lpstrFilter = filter;
        dialog.lpstrFile = buffer.data();
        dialog.nMaxFile = static_cast<DWORD>(buffer.size());
        dialog.lpstrTitle = title;
        dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_DONTADDTORECENT | OFN_EXPLORER;
        if (!GetOpenFileNameW(&dialog)) {
            if (const DWORD error = CommDlgExtendedError())
                throw std::runtime_error("File dialog failed with code " + std::to_string(error));
            return std::nullopt;
        }
        buffer.resize(wcslen(buffer.c_str()));
        return fs::path(buffer);
    }

    bool choose_renderer() {
        const auto chosen = choose_file(L"UzEngine runtime (*.dll)\0*.dll\0", L"Choose trusted UzEngine runtime DLL");
        if (!chosen) return false;
        renderer_ = *chosen;
        message_ = L"Renderer for this session: " + renderer_.wstring();
        update_status();
        return true;
    }

    void on_command(int id, int code, HWND control) {
        if (control == material_combo_ && id == kMaterialId) {
            if (code == CBN_SELCHANGE) on_material_change();
            return;
        }
        if (control == camera_combo_ && id == kCameraId) {
            if (code == CBN_SELCHANGE) update_status();
            return;
        }
        if (control == channel_combo_ && id == kChannelId) {
            if (code == CBN_SELCHANGE) on_channel_change();
            return;
        }
        if (control == faces_ && id == kFaceListId) {
            if (code == LBN_SELCHANGE) on_face_selection();
            return;
        }
        if (control == jobs_list_ && id == kJobsListId) {
            if (code == LBN_SELCHANGE) show_selected_job();
            else if (code == LBN_DBLCLK) open_selected_job();
            return;
        }
        switch (id) {
        case kOpenId:
            if (!busy_)
                if (const auto path = choose_file(L"glTF assets (*.glb;*.gltf)\0*.glb;*.gltf\0", L"Open GLB/glTF"))
                    start_load(*path);
            break;
        case kReloadId: // A job result reloads through its receipt checks again.
            if (!busy_ && loaded_job_) {
                const auto selection = *loaded_job_;
                schedule([this, selection] { start_verify(selection.store, selection.job, Intent::restore, selection); });
            }
            else if (!busy_ && !path_.empty()) start_load(path_);
            break;
        case kOpenStoreId:
            if (!busy_)
                if (const auto folder = test_store_folder() ? test_store_folder() : choose_folder()) open_store(*folder);
            break;
        case kOpenJobId:
            open_selected_job();
            break;
        case kServiceId:
            if (!busy_) open_service();
            else {
                message_ = L"Busy: wait for the current job before opening a writable job service";
                update_status();
            }
            break;
        case kSubmitId:
            if (!busy_) submit_from_request();
            else {
                message_ = L"Busy: wait for the current job before submitting";
                update_status();
            }
            break;
        case kRepairFaceId:
            if (!busy_) guarded([&] { repair_selected_face(); });
            else {
                message_ = L"Busy: wait for the current job before repairing a face";
                update_status();
            }
            break;
        case kCancelSubmitId: // The submission worker cancels its job through the service at its next poll.
            if (busy_ && job_kind_ == JobKind::submit) {
                cancel_->store(true);
                message_ = L"Cancelling the submitted job";
                update_status();
            }
            break;
        case kFitId:
            if (document_) uv_view_fit(uv_);
            break;
        case kPreviewId:
            start_preview(false);
            break;
        case kClosePreviewId:
            if (preview_.view && IsWindow(preview_.view)) {
                preview_.reopen = false;
                PostMessageW(preview_.view, WM_CLOSE, 0, 0);
                message_ = L"Closing the 3D preview";
                update_status();
            }
            break;
        case kCaptureId:
            start_preview(true);
            break;
        case kOrbitLeftId: orbit(-15, 0, 1); break;
        case kOrbitRightId: orbit(15, 0, 1); break;
        case kOrbitUpId: orbit(0, 15, 1); break;
        case kOrbitDownId: orbit(0, -15, 1); break;
        case kZoomInId: orbit(0, 0, 1 / 1.25); break;
        case kZoomOutId: orbit(0, 0, 1.25); break;
        case kCameraResetId:
            yaw_deg_ = pitch_deg_ = 0;
            distance_factor_ = 1.2;
            orbit(0, 0, 1);
            break;
        case kCompareId:
            if (!busy_) guarded([&] { compare_captures(); });
            else {
                message_ = L"Busy: wait for the current job before comparing captures";
                update_status();
            }
            break;
        case kRendererId:
            if (!busy_) choose_renderer();
            break;
        case kExitId:
            PostMessageW(hwnd_, WM_CLOSE, 0, 0);
            break;
        default: // IDOK/IDCANCEL from dialog keyboard routing need no action.
            break;
        }
    }

    void clear_document() {
        if (uv_) uv_view_set_mesh(uv_, nullptr, nullptr); // Before the borrowed data goes away.
        document_.reset();
        material_.reset();
        populate_materials();
        populate_channels();
        populate_faces();
        SetWindowTextW(hwnd_, kTitle);
    }

    void begin_job(JobKind kind, std::function<JobResult()> work) {
        if (worker_.joinable()) worker_.join();
        job_kind_ = kind;
        busy_ = true;
        next_ = nullptr;
        try {
            worker_ = std::thread([shared = shared_, work = std::move(work)]() noexcept {
                std::unique_ptr<JobResult> result;
                try {
                    result = std::make_unique<JobResult>(work());
                } catch (...) {
                }
                std::lock_guard lock(shared->mutex);
                if (shared->closing) return;
                shared->result = std::move(result);
                PostMessageW(shared->hwnd, kJobDone, 0, 0);
            });
        } catch (...) {
            busy_ = false;
            update_commands();
            throw;
        }
        update_commands();
        update_status();
    }

    void start_load(const fs::path& requested, std::optional<JobSelection> job = std::nullopt) {
        if (busy_) return;
        if (preview_.process) {
            message_ = L"Close the current 3D preview (View > Close 3D Preview) before changing the asset";
            update_status();
            return;
        }
        std::error_code error;
        auto path = fs::absolute(requested, error);
        if (error) path = requested;
        clear_document();
        loaded_job_.reset();
        pending_job_ = std::move(job);
        path_ = path;
        message_ = L"Loading " + path.filename().wstring();
        begin_job(JobKind::load, [path] {
            JobResult result;
            result.kind = JobKind::load;
            try {
                result.document = load_document(path);
            } catch (const std::exception& failure) {
                result.error = failure.what();
            } catch (...) {
                result.error = "Unknown load failure";
            }
            return result;
        });
    }

    void on_job_done() {
        std::unique_ptr<JobResult> result;
        {
            std::lock_guard lock(shared_->mutex);
            result = std::move(shared_->result);
        }
        if (worker_.joinable()) worker_.join();
        busy_ = false;
        if (!result) {
            if (job_kind_ == JobKind::cook) remove_owned(std::exchange(cook_folder_, {}));
            message_ = L"Error: background job failed (out of memory?)";
        } else if (result->kind == JobKind::load) {
            finish_load(*result);
        } else if (result->kind == JobKind::cook) {
            finish_cook(*result);
        } else if (result->kind == JobKind::service) {
            finish_service(*result);
        } else if (result->kind == JobKind::submit) {
            finish_submit(*result);
        } else if (result->kind == JobKind::compare) {
            finish_compare(*result);
        } else if (result->cancelled || result->generation != generation_) {
            message_ = L"Store verification cancelled";
        } else if (result->kind == JobKind::store) {
            finish_store(*result);
        } else {
            finish_verify(*result);
        }
        if (auto next = std::exchange(next_, nullptr); next && !busy_) next();
        update_commands();
        update_status();
    }

    // Store listing and verification share the one owned worker. A newer request cancels a running one and
    // runs after it reports back; load and cook are not cancellable and make the request wait for the user.
    bool schedule(std::function<void()> action) {
        ++generation_; // Any completion started before this request is superseded.
        if (!busy_) {
            action();
            return true;
        }
        if (job_kind_ == JobKind::store || job_kind_ == JobKind::verify) {
            cancel_->store(true);
            next_ = std::move(action);
            return true;
        }
        message_ = L"Busy: wait for the current load or preview cook";
        update_status();
        return false;
    }

    // A writable service is a deliberate choice, separate from read-only browsing: root and store folders come from
    // UZASSET_TEST_SERVICE_ROOT/_STORE in tests, else two folder dialogs. Opening (recovery included) runs on the
    // worker; a store another service owns is refused by its lock.
    void open_service() {
        std::optional<fs::path> root, store;
        if (const auto value = test_value(L"UZASSET_TEST_SERVICE_ROOT")) root = fs::path(*value);
        else root = choose_folder();
        if (!root) return;
        if (const auto value = test_value(L"UZASSET_TEST_SERVICE_STORE")) store = fs::path(*value);
        else store = choose_folder();
        if (!store) return;
        wchar_t module[MAX_PATH]{};
        GetModuleFileNameW(nullptr, module, MAX_PATH);
        JobConfig config{*root, *store, fs::path(module)};
        service_.reset();
        message_ = L"Opening writable job service on " + store->wstring();
        begin_job(JobKind::service, [config] {
            JobResult result;
            result.kind = JobKind::service;
            result.store = config.store;
            try {
                result.service = std::make_unique<JobService>(config);
            } catch (const std::exception& failure) {
                result.error = failure.what();
            }
            return result;
        });
        service_root_ = *root;
        service_store_ = *store;
    }

    void finish_service(JobResult& result) {
        if (!result.error.empty() || !result.service) {
            message_ = L"Error: cannot open the writable job service: " + widen(result.error);
            service_root_.clear();
            service_store_.clear();
            return;
        }
        service_ = std::move(result.service);
        message_ = L"Writable job service: store " + service_store_.wstring() + L", root " + service_root_.wstring();
        open_store(service_store_);
    }

    // The request (operation, named source paths, parameters) comes from UZASSET_TEST_SUBMIT in tests; parameters are
    // normalized by the registry before anything is hashed or submitted.
    void submit_from_request() {
        if (!service_) {
            message_ = L"Error: open a writable job service first";
            update_status();
            return;
        }
        const auto file = test_value(L"UZASSET_TEST_SUBMIT");
        if (!file) {
            show_submit_form();
            return;
        }
        try {
            std::ifstream in{fs::path(*file)};
            submit_spec(nlohmann::json::parse(in));
        } catch (const std::exception& failure) {
            message_ = L"Error: submission refused: " + widen(failure.what());
            update_status();
        }
    }

    // One submission path for the form and the test hook: {operation, sources: {name: path}, parameters}. The
    // registry normalizes the parameters (types, ranges, defaults) before any hashing or service work.
    void submit_spec(const nlohmann::json& spec) {
        if (!service_ || busy_) throw std::runtime_error("no idle writable job service");
        const std::string operation = spec.at("operation").get<std::string>();
        const nlohmann::json sources = spec.value("sources", nlohmann::json::object());
        const nlohmann::json parameters = spec.value("parameters", nlohmann::json::object());
        cancel_ = std::make_shared<std::atomic<bool>>(false);
        message_ = L"Submitting " + widen(operation);
        JobService* service = service_.get();
        begin_job(JobKind::submit, [service, root = service_root_, operation, sources, parameters, cancel = cancel_] {
            return run_submission(*service, root, operation, sources, parameters, cancel);
        });
    }

    // Interactive UV edit: the selected source triangle becomes a uzasset.uv-changes/1 request for uv.repair on the
    // loaded file (mesh and previous), written as a new file under <service root>/.uzasset-edits (never overwritten)
    // and submitted through the same validated path; the repaired result opens through the verified receipt path.
    void repair_selected_face() {
        if (!service_) throw std::runtime_error("open a writable job service first");
        if (!document_ || path_.empty()) throw std::runtime_error("load a mesh with UVs first");
        const auto face = uv_view_selected_face(uv_);
        if (!face) throw std::runtime_error("select a UV face to repair");
        const fs::path folder = service_root_ / L".uzasset-edits";
        fs::create_directories(folder);
        fs::path changes;
        for (unsigned attempt = 0; attempt < 100 && changes.empty(); ++attempt) {
            const fs::path candidate = folder / (L"uv-changes-" + std::to_wstring(GetTickCount64()) + L"-" +
                                                 std::to_wstring(attempt) + L".json");
            const HANDLE file = CreateFileW(candidate.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE) continue;
            const std::string body = nlohmann::json{{"schema", "uzasset.uv-changes/1"}, {"triangles", {*face}}}.dump() + "\n";
            DWORD written = 0;
            const bool ok = WriteFile(file, body.data(), static_cast<DWORD>(body.size()), &written, nullptr) && written == body.size();
            CloseHandle(file);
            if (!ok) throw std::runtime_error("cannot write the UV change request");
            changes = candidate;
        }
        if (changes.empty()) throw std::runtime_error("cannot create a new UV change request file");
        const std::string mesh = narrow(path_.wstring());
        submit_spec({{"operation", "uv.repair"},
                     {"sources", {{"mesh", mesh}, {"previous", mesh}, {"changes", narrow(changes.wstring())}}},
                     {"parameters", nlohmann::json::object()}});
        message_ = L"Repairing UV face " + std::to_wstring(*face);
        update_status();
    }

    // The form lists the registry's operations; choosing one fills the request with its source names and the
    // registry's parameter defaults, and the hint shows each parameter's kind, default and range.
    void show_submit_form() {
        if (form_) {
            if (!hidden_) SetForegroundWindow(form_);
            return;
        }
        const HINSTANCE instance = GetModuleHandleW(nullptr);
        WNDCLASSEXW form_class{sizeof(form_class)};
        form_class.lpfnWndProc = &Workbench::form_procedure;
        form_class.hInstance = instance;
        form_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        form_class.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        form_class.lpszClassName = kSubmitClassName;
        if (!RegisterClassExW(&form_class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            throw std::runtime_error("Cannot register the submission form class");
        form_ = CreateWindowExW(WS_EX_DLGMODALFRAME, kSubmitClassName, L"Submit Operation", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                                CW_USEDEFAULT, CW_USEDEFAULT, scale(640), scale(520), hwnd_, nullptr, instance, this);
        if (!form_) throw std::runtime_error("Cannot create the submission form");
        const auto child = [&](const wchar_t* type, DWORD style, int id, int x, int y, int w, int h, const wchar_t* text = L"") {
            HWND control = CreateWindowExW(0, type, text, WS_CHILD | WS_VISIBLE | style, scale(x), scale(y), scale(w), scale(h),
                                           form_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
            return control;
        };
        // Each control follows its label, which names it for UI Automation and screen readers.
        child(WC_STATICW, SS_LEFT, kFormOperationLabelId, 10, 6, 610, 18, L"&Operation");
        form_operation_ = child(WC_COMBOBOXW, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, kFormOperationId, 10, 24, 610, 300);
        child(WC_STATICW, SS_LEFT, kFormRequestLabelId, 10, 58, 610, 18, L"&Request (JSON: sources and parameters)");
        form_request_ = child(WC_EDITW, WS_BORDER | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN | WS_VSCROLL | WS_TABSTOP,
                              kFormRequestId, 10, 76, 610, 200);
        child(WC_STATICW, SS_LEFT, kFormHintLabelId, 10, 284, 610, 18, L"Parameter &hints");
        form_hint_ = child(WC_EDITW, WS_BORDER | ES_MULTILINE | ES_READONLY | WS_VSCROLL, kFormHintId, 10, 302, 610, 133);
        child(WC_BUTTONW, BS_DEFPUSHBUTTON | WS_TABSTOP, kFormSubmitId, 520, 445, 100, 28, L"Submit");
        for (const auto& descriptor : ops::registry())
            SendMessageW(form_operation_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(widen(descriptor.name).c_str()));
        SendMessageW(form_operation_, CB_SETCURSEL, 0, 0);
        fill_form_template();
        if (!hidden_) ShowWindow(form_, SW_SHOWNORMAL);
    }

    std::string form_operation() const {
        const LRESULT index = SendMessageW(form_operation_, CB_GETCURSEL, 0, 0);
        const auto& operations = ops::registry();
        return index >= 0 && static_cast<std::size_t>(index) < operations.size() ? operations[static_cast<std::size_t>(index)].name
                                                                                : std::string();
    }

    void fill_form_template() {
        const ops::Descriptor* descriptor = ops::find(form_operation());
        if (!descriptor) return;
        nlohmann::json request{{"sources", nlohmann::json::object()}, {"parameters", nlohmann::json::object()}};
        std::string hint = descriptor->description + "\r\nSources are paths inside the service root " +
                           narrow(service_root_.wstring()) + ".\r\n";
        for (const auto& name : descriptor->sources) request["sources"][name] = "";
        for (const auto& parameter : descriptor->parameters) {
            if (!parameter.default_value.is_null()) request["parameters"][parameter.name] = parameter.default_value;
            hint += parameter.name + ": " + ops::parameters_schema(*descriptor).at("properties").at(parameter.name).dump() + "\r\n";
        }
        std::string text = request.dump(2);
        std::string crlf;
        for (const char c : text) crlf += c == '\n' ? std::string("\r\n") : std::string(1, c);
        SetWindowTextW(form_request_, widen(crlf).c_str());
        SetWindowTextW(form_hint_, widen(hint).c_str());
    }

    void submit_form() {
        const int length = GetWindowTextLengthW(form_request_);
        std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
        GetWindowTextW(form_request_, text.data(), length + 1);
        text.resize(static_cast<std::size_t>(length));
        try {
            nlohmann::json spec = nlohmann::json::parse(narrow(text));
            spec["operation"] = form_operation();
            submit_spec(spec);
            DestroyWindow(form_);
        } catch (const std::exception& failure) {
            SetWindowTextW(form_hint_, (L"Refused: " + widen(failure.what())).c_str());
        }
    }

    static LRESULT CALLBACK form_procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }
        auto* self = reinterpret_cast<Workbench*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (self && message == WM_COMMAND) {
            if (LOWORD(wparam) == kFormOperationId && HIWORD(wparam) == CBN_SELCHANGE) self->fill_form_template();
            if (LOWORD(wparam) == kFormSubmitId) self->submit_form();
            return 0;
        }
        if (self && message == WM_DESTROY) {
            self->form_ = self->form_operation_ = self->form_request_ = self->form_hint_ = nullptr;
            return 0;
        }
        return DefWindowProcW(window, message, wparam, lparam);
    }

    void finish_submit(JobResult& result) {
        if (result.job_id.empty()) { // refused before the service accepted anything
            message_ = L"Error: submission: " + widen(result.error);
            return;
        }
        // Every terminal job is listed from the owned store; a success then opens through the verified path.
        open_after_listing_ = result.job_id;
        open_submitted_ = result.job_state == "succeeded";
        const std::wstring outcome = L"Job " + widen(result.job_id) + L" ended " + widen(result.job_state) +
                                     (result.error.empty() ? L"" : L": " + widen(result.error));
        schedule([this, store = service_store_] { start_store(store, std::nullopt); });
        message_ = outcome;
    }

    void start_store(const fs::path& folder, std::optional<JobSelection> restore) {
        cancel_ = std::make_shared<std::atomic<bool>>(false);
        message_ = L"Reading job store " + folder.wstring();
        const auto generation = generation_;
        begin_job(JobKind::store, [folder, restore, generation, cancel = cancel_] {
            JobResult result;
            result.kind = JobKind::store;
            result.store = folder;
            result.wanted = restore;
            result.intent = restore ? Intent::restore : Intent::show;
            try {
                result.jobs = browse_job_store(folder);
            } catch (const std::exception& failure) {
                result.error = failure.what();
            }
            result.cancelled = cancel->load();
            result.generation = generation;
            return result;
        });
    }

    void start_verify(const fs::path& store, const std::string& id, Intent intent, std::optional<JobSelection> wanted) {
        cancel_ = std::make_shared<std::atomic<bool>>(false);
        message_ = L"Verifying job " + widen(id) + L" (report and outputs)";
        DWORD delay = 0; // Test hook: UZASSET_TEST_VERIFY_DELAY_MS holds verification so its responsiveness is testable.
        wchar_t value[32]{};
        if (GetEnvironmentVariableW(L"UZASSET_TEST_VERIFY_DELAY_MS", value, 32)) delay = wcstoul(value, nullptr, 10);
        std::uint64_t budget = kMaxVerifyBytes; // Test hook: UZASSET_TEST_VERIFY_BUDGET_BYTES lowers the byte budget.
        if (GetEnvironmentVariableW(L"UZASSET_TEST_VERIFY_BUDGET_BYTES", value, 32)) budget = wcstoull(value, nullptr, 10);
        const auto generation = generation_;
        begin_job(JobKind::verify, [store, id, intent, wanted, delay, budget, generation, cancel = cancel_] {
            JobResult result;
            result.kind = JobKind::verify;
            result.store = store;
            result.intent = intent;
            result.wanted = wanted;
            for (DWORD waited = 0; waited < delay && !cancel->load(); waited += 50) Sleep(50);
            try {
                if (cancel->load()) throw std::runtime_error("Verification cancelled");
                result.job = verify_stored_job(store, id, budget, cancel.get());
            } catch (const std::exception& failure) {
                result.error = failure.what();
            }
            result.cancelled = cancel->load();
            result.generation = generation;
            test_barrier(L"UZASSET_TEST_VERIFY_BARRIER", id);
            return result;
        });
        SetWindowTextW(details_, (L"Job " + widen(id) + L"\r\nVerifying report and outputs...").c_str());
    }

    void finish_load(JobResult& result) {
        const auto job = std::exchange(pending_job_, std::nullopt);
        if (!result.error.empty()) {
            message_ = L"Error: cannot load " + path_.filename().wstring() + L": " + widen(result.error);
            return;
        }
        // The loader hashed the bytes it parsed: they must be the bytes the receipt published.
        // Exactly one loaded file: a GLB that pulls external buffers/images is refused, not partly verified.
        if (job && (result.document->loaded.source_files.size() != 1 ||
                    result.document->loaded.source_files.front().sha256 != job->sha256)) {
            message_ = L"Error: INTEGRITY FAILURE: output " + widen(job->output) + L" of job " + widen(job->job) +
                       L" changed after its receipt check; not opened";
            return;
        }
        document_ = std::move(result.document);
        uv_view_set_mesh(uv_, &document_->loaded.mesh, &document_->report);
        populate_materials();
        populate_channels();
        populate_faces();
        uv_view_fit(uv_);
        message_ = document_->loaded.limitations.empty() ? std::wstring(L"Loaded")
            : L"Loaded with " + std::to_wstring(document_->loaded.limitations.size()) + L" importer limitations";
        SetWindowTextW(hwnd_, (std::wstring(kTitle) + L" - " + document_->path.filename().wstring()).c_str());
        if (job) {
            loaded_job_ = job;
            message_ += L"; job result opened";
            try {
                save_settings(*job);
            } catch (const std::exception& failure) {
                message_ += L"; Error: selection not saved: " + widen(failure.what());
            }
        }
    }

    std::optional<fs::path> choose_folder() {
        if (hidden_) return std::nullopt; // hidden test runs never open a dialog
        IFileOpenDialog* dialog = nullptr;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
            throw std::runtime_error("Cannot create the folder dialog");
        struct Release {
            IUnknown* item;
            ~Release() { if (item) item->Release(); }
        } release_dialog{dialog};
        DWORD options = 0;
        dialog->GetOptions(&options);
        dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        dialog->SetTitle(L"Open job store (the folder that holds jobs\\)");
        const HRESULT shown = dialog->Show(hwnd_);
        if (shown == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return std::nullopt;
        if (FAILED(shown)) throw std::runtime_error("Folder dialog failed");
        IShellItem* item = nullptr;
        if (FAILED(dialog->GetResult(&item))) throw std::runtime_error("Folder dialog returned no folder");
        Release release_item{item};
        PWSTR name = nullptr;
        if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &name))) throw std::runtime_error("Folder has no file path");
        fs::path folder(name);
        CoTaskMemFree(name);
        return folder;
    }

    // Read-only listing on the worker: receipts validated as the job service validates them; no writer runs.
    void open_store(const fs::path& requested, std::optional<JobSelection> restore = std::nullopt) {
        std::error_code error;
        auto folder = fs::absolute(requested, error);
        if (error) folder = requested;
        schedule([this, folder, restore] { start_store(folder, restore); });
    }

    void finish_store(JobResult& result) {
        if (!result.error.empty()) {
            message_ = L"Error: cannot open job store " + result.store.wstring() + L": " + widen(result.error);
            return;
        }
        store_ = result.store;
        jobs_ = std::move(result.jobs);
        SendMessageW(jobs_list_, LB_RESETCONTENT, 0, 0);
        for (std::size_t i = 0; i < jobs_.size(); ++i) {
            const auto& job = jobs_[i];
            const std::wstring text = job.receipt.is_object()
                ? widen(job.receipt.at("state").get<std::string>() + "  " + job.receipt.at("operation").get<std::string>() +
                        "  " + job.id)
                : L"INVALID RECEIPT  " + widen(job.id);
            const auto row = SendMessageW(jobs_list_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
            if (row < 0) throw std::runtime_error("Cannot fill the job list");
            SendMessageW(jobs_list_, LB_SETITEMDATA, static_cast<WPARAM>(row), static_cast<LPARAM>(i));
        }
        SetWindowTextW(jobs_label_, (L"&Jobs in " + store_.filename().wstring() + L" (" + std::to_wstring(jobs_.size()) +
                                     L")").c_str());
        SetWindowTextW(details_, L"");
        message_ = L"Job store opened read-only: " + store_.wstring();
        if (!open_after_listing_.empty() && store_ == service_store_) {
            const std::string id = std::exchange(open_after_listing_, {});
            select_job_row(id);
            message_ = L"Job " + widen(id) + L" listed";
            if (std::exchange(open_submitted_, false)) start_verify(store_, id, Intent::open, std::nullopt);
            return;
        }
        if (result.wanted) {
            select_job_row(result.wanted->job);
            const auto index = selected_job_index();
            if (!index || jobs_[*index].id != result.wanted->job) {
                message_ = L"Error: saved job " + widen(result.wanted->job) + L" is no longer in the store; nothing opened";
                return;
            }
            start_verify(store_, result.wanted->job, Intent::restore, result.wanted);
        }
    }

    std::optional<std::size_t> selected_job_index() const {
        const auto row = SendMessageW(jobs_list_, LB_GETCURSEL, 0, 0);
        if (row == LB_ERR) return std::nullopt;
        const auto data = SendMessageW(jobs_list_, LB_GETITEMDATA, static_cast<WPARAM>(row), 0);
        if (data == LB_ERR || static_cast<std::size_t>(data) >= jobs_.size()) return std::nullopt;
        return static_cast<std::size_t>(data);
    }

    void select_job_row(const std::string& id) {
        SendMessageW(jobs_list_, LB_SETCURSEL, static_cast<WPARAM>(-1), 0);
        for (std::size_t i = 0; i < jobs_.size(); ++i)
            if (jobs_[i].id == id) {
                const auto count = SendMessageW(jobs_list_, LB_GETCOUNT, 0, 0);
                for (LRESULT row = 0; row < count; ++row)
                    if (SendMessageW(jobs_list_, LB_GETITEMDATA, static_cast<WPARAM>(row), 0) == static_cast<LRESULT>(i))
                        SendMessageW(jobs_list_, LB_SETCURSEL, static_cast<WPARAM>(row), 0);
            }
    }

    // Every selection rereads the receipt and rehashes the report and outputs on the worker.
    void show_selected_job() {
        if (const auto index = selected_job_index()) {
            const auto id = jobs_[*index].id;
            schedule([this, id, store = store_] { start_verify(store, id, Intent::show, std::nullopt); });
        }
        update_commands();
        update_status();
    }

    void open_selected_job() {
        if (preview_.process) {
            message_ = L"Close the current 3D preview before changing the asset";
            update_status();
            return;
        }
        if (const auto index = selected_job_index()) {
            const auto id = jobs_[*index].id;
            schedule([this, id, store = store_] { start_verify(store, id, Intent::open, std::nullopt); });
        }
    }

    // Opens a succeeded job's GLB only when its receipt, report and outputs passed; a restore also requires the
    // exact saved output with the exact saved hash and never substitutes another output.
    void finish_verify(JobResult& result) {
        if (!result.error.empty() || !result.job) {
            message_ = L"Error: cannot verify job: " + widen(result.error);
            return;
        }
        const auto& job = *result.job;
        if (result.store == store_)
            for (auto& entry : jobs_)
                if (entry.id == job.id) entry = job;
        SetWindowTextW(details_, job_details(job).c_str());
        const auto id = widen(job.id);
        if (!job.receipt.is_object()) {
            message_ = L"Error: INTEGRITY FAILURE: job " + id + L" receipt rejected: " + widen(job.problem);
            return;
        }
        const auto state = job.receipt.at("state").get<std::string>();
        if (state == "succeeded" && !job.verified) {
            message_ = L"Error: job " + id + L" " + widen(job.limit) + L"; result not opened";
            return;
        }
        const bool broken = state == "succeeded" && (!job.report_ok || !job.outputs_ok);
        if (broken) {
            message_ = L"Error: INTEGRITY FAILURE: job " + id +
                       (!job.report_ok ? L" report.json does not match report_sha256" : L" outputs do not match the receipt") +
                       L"; result not opened";
            return;
        }
        if (result.intent == Intent::show) {
            message_ = L"Job " + id + L" selected; " + (state == "succeeded" ? L"report and outputs verified" : widen(state));
            return;
        }
        if (state != "succeeded") {
            message_ = L"Job " + id + L" is " + widen(state) + L": it has no result to open";
            return;
        }
        const nlohmann::json none = nlohmann::json::array();
        const nlohmann::json* chosen = nullptr;
        for (const auto& output : job.receipt.contains("outputs") ? job.receipt.at("outputs") : none) {
            const auto name = output.at("name").get<std::string>();
            if (result.wanted ? name == result.wanted->output : (!chosen && is_mesh_output(name))) chosen = &output;
        }
        if (result.wanted) {
            if (!chosen) {
                message_ = L"Error: saved output " + widen(result.wanted->output) + L" is no longer in job " + id +
                           L"; nothing opened";
                return;
            }
            if (chosen->at("sha256").get<std::string>() != result.wanted->sha256) {
                message_ = L"Error: saved output " + widen(result.wanted->output) + L" of job " + id +
                           L" has a different SHA-256 than the saved selection; nothing opened";
                return;
            }
            if (!is_mesh_output(result.wanted->output)) {
                message_ = L"Error: saved output " + widen(result.wanted->output) + L" is not a self-contained GLB";
                return;
            }
        }
        if (!chosen) {
            message_ = L"Job " + id + L" has no self-contained GLB output to open (.gltf results are not opened); "
                       L"its report is in the job details";
            return;
        }
        JobSelection selection{result.store, job.id, chosen->at("name").get<std::string>(), chosen->at("sha256").get<std::string>()};
        const auto path = result.store / L"jobs" / fs::path(job.id) / L"outputs" / fs::path(widen(selection.output));
        start_load(path, std::move(selection));
    }

    void restore_selection() {
        const auto selection = load_settings();
        if (!selection) return;
        std::error_code error;
        if (!fs::is_directory(selection->store, error)) {
            message_ = L"Error: saved job store no longer exists: " + selection->store.wstring();
            update_status();
            return;
        }
        open_store(selection->store, selection);
    }

    void populate_materials() {
        if (!material_combo_) return;
        SendMessageW(material_combo_, CB_RESETCONTENT, 0, 0);
        material_.reset();
        if (!document_) return;
        const auto add = [&](const std::wstring& text, LPARAM data) {
            const auto row = SendMessageW(material_combo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
            if (row < 0) throw std::runtime_error("Cannot fill the material list");
            SendMessageW(material_combo_, CB_SETITEMDATA, static_cast<WPARAM>(row), data);
        };
        add(L"All materials (" + std::to_wstring(document_->report.faces.size()) + L" triangles, " +
            std::to_wstring(document_->diagnostic.size()) + L" diagnostic)", kAllMaterials);
        for (const auto& domain : document_->domains)
            add(L"Material " + std::to_wstring(domain.id) + L" (" + std::to_wstring(domain.faces) + L" triangles, " +
                std::to_wstring(domain.diagnostic) + L" diagnostic)", static_cast<LPARAM>(domain.id));
        SendMessageW(material_combo_, CB_SETCURSEL, 0, 0);
        uv_view_set_material(uv_, std::nullopt);
    }

    void on_material_change() {
        const auto row = SendMessageW(material_combo_, CB_GETCURSEL, 0, 0);
        if (row < 0 || !document_) return;
        const auto data = SendMessageW(material_combo_, CB_GETITEMDATA, static_cast<WPARAM>(row), 0);
        material_ = data == kAllMaterials ? std::nullopt : std::optional<std::uint32_t>(static_cast<std::uint32_t>(data));
        uv_view_set_material(uv_, material_);
        populate_channels();
        populate_faces();
        update_status();
    }

    std::wstring row_text(const FaceDiagnostic& face) const {
        std::wstring text = L"#" + std::to_wstring(face.triangle) + L"  M" + std::to_wstring(face.material_domain) + L"  ";
        std::wstring issues;
        for (const auto& issue : face.issues) issues += (issues.empty() ? L"" : L", ") + widen(issue);
        if (face.triangle < document_->overlaps.size() && document_->overlaps[face.triangle])
            issues += (issues.empty() ? L"" : L", ") + std::wstring(L"overlap x") +
                      std::to_wstring(document_->overlaps[face.triangle]);
        text += issues;
        if (face.density_px_cm) text += L"  " + number(*face.density_px_cm, 1) + L" px/cm";
        return text;
    }

    void populate_faces() {
        if (!faces_) return;
        SendMessageW(faces_, WM_SETREDRAW, FALSE, 0);
        SendMessageW(faces_, LB_RESETCONTENT, 0, 0);
        rows_.clear();
        shown_ = matching_ = 0;
        bool failed = false;
        if (document_) {
            const auto& faces = document_->report.faces;
            SendMessageW(faces_, LB_INITSTORAGE, std::min<std::size_t>(document_->diagnostic.size(), kMaxRows), 64);
            for (const auto index : document_->diagnostic) {
                const auto& face = faces[index];
                if (material_ && face.material_domain != *material_) continue;
                ++matching_;
                if (shown_ >= kMaxRows || failed) continue;
                const auto text = row_text(face);
                const auto row = SendMessageW(faces_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
                if (row < 0) { failed = true; continue; }
                SendMessageW(faces_, LB_SETITEMDATA, static_cast<WPARAM>(row), static_cast<LPARAM>(face.triangle));
                rows_[face.triangle] = static_cast<int>(row);
                ++shown_;
            }
        }
        SendMessageW(faces_, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(faces_, nullptr, TRUE);
        if (document_)
            if (const auto selected = uv_view_selected_face(uv_)) select_row(*selected);
        if (failed) message_ = L"Error: the face list ran out of space; showing a partial list";
    }

    void select_row(std::size_t triangle) {
        const auto row = rows_.find(triangle);
        SendMessageW(faces_, LB_SETCURSEL,
                     row == rows_.end() ? static_cast<WPARAM>(-1) : static_cast<WPARAM>(row->second), 0);
    }

    void on_face_selection() {
        const auto row = SendMessageW(faces_, LB_GETCURSEL, 0, 0);
        if (row == LB_ERR) {
            uv_view_select_face(uv_, std::nullopt);
        } else {
            const auto data = SendMessageW(faces_, LB_GETITEMDATA, static_cast<WPARAM>(row), 0);
            if (data != LB_ERR) uv_view_select_face(uv_, static_cast<std::size_t>(data));
        }
        update_status();
    }

    void on_uv_selection(std::size_t triangle) {
        if (triangle == SIZE_MAX) SendMessageW(faces_, LB_SETCURSEL, static_cast<WPARAM>(-1), 0);
        else select_row(triangle);
        update_status();
    }

    // The hidden capture's destination: the test hook UZASSET_TEST_CAPTURE_OUTPUT, else a save dialog. The PNG and its
    // .json receipt must be new files in an existing folder (the preview child refuses to replace anything).
    std::optional<fs::path> choose_capture_output() {
        if (const auto value = test_value(L"UZASSET_TEST_CAPTURE_OUTPUT")) return fs::path(*value);
        if (hidden_) return std::nullopt;
        std::wstring buffer(32768, L'\0');
        OPENFILENAMEW dialog{sizeof(dialog)};
        dialog.hwndOwner = hwnd_;
        dialog.lpstrFilter = L"PNG capture (*.png)\0*.png\0";
        dialog.lpstrFile = buffer.data();
        dialog.nMaxFile = static_cast<DWORD>(buffer.size());
        dialog.lpstrTitle = L"Capture 3D preview to a new PNG (a .json receipt is written beside it)";
        dialog.lpstrDefExt = L"png";
        dialog.Flags = OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_DONTADDTORECENT | OFN_EXPLORER | OFN_NOREADONLYRETURN;
        if (!GetSaveFileNameW(&dialog)) {
            if (const DWORD error = CommDlgExtendedError())
                throw std::runtime_error("File dialog failed with code " + std::to_string(error));
            return std::nullopt;
        }
        buffer.resize(wcslen(buffer.c_str()));
        return fs::path(buffer);
    }

    // CPU comparison of two capture PNGs (phase18 1.4): inputs from UZASSET_TEST_COMPARE ("first;second[;difference]")
    // in tests, else two open dialogs and a save dialog for the optional difference image; runs on the owned worker.
    void compare_captures() {
        fs::path first, second, difference;
        if (const auto value = test_value(L"UZASSET_TEST_COMPARE")) {
            std::vector<std::wstring> parts;
            std::size_t start = 0;
            for (;;) {
                const auto at = value->find(L';', start);
                parts.push_back(value->substr(start, at == std::wstring::npos ? std::wstring::npos : at - start));
                if (at == std::wstring::npos) break;
                start = at + 1;
            }
            if (parts.size() < 2 || parts[0].empty() || parts[1].empty()) throw std::runtime_error("UZASSET_TEST_COMPARE needs first;second[;difference]");
            first = parts[0];
            second = parts[1];
            if (parts.size() > 2) difference = parts[2];
        } else {
            const auto a = choose_file(L"PNG capture (*.png)\0*.png\0", L"Compare: choose the capture");
            if (!a) return;
            const auto b = choose_file(L"PNG capture (*.png)\0*.png\0", L"Compare: choose the reference");
            if (!b) return;
            first = *a;
            second = *b;
        }
        message_ = L"Comparing " + first.filename().wstring() + L" with " + second.filename().wstring();
        begin_job(JobKind::compare, [first, second, difference] {
            JobResult result;
            result.kind = JobKind::compare;
            result.first = first;
            result.second = second;
            result.difference = difference;
            try {
                result.comparison = compare_png_files(first, second, difference);
            } catch (const std::exception& failure) {
                result.error = failure.what();
            }
            return result;
        });
    }

    void finish_compare(JobResult& result) {
        if (!result.error.empty()) {
            message_ = L"Error: capture comparison: " + widen(result.error);
            return;
        }
        const auto& c = result.comparison;
        SetWindowTextW(details_, comparison_text(c, result.first, result.second, result.difference).c_str());
        message_ = L"Compared " + result.first.filename().wstring() + L" with " + result.second.filename().wstring() + L": " +
                   std::to_wstring(c.mismatching_pixels) + L" of " + std::to_wstring(c.compared_pixels) + L" pixels differ (max " +
                   std::to_wstring(c.max_abs_difference) + L")" + (result.difference.empty() ? L"" : L"; difference image published");
    }

    // The capture receipt (<png>.json) the hidden child published, read back once for the summary; never trusted
    // beyond its own hash fields (the PNG is rehashed here).
    std::wstring capture_summary(const fs::path& png) {
        fs::path receipt_path = png;
        receipt_path += L".json";
        std::error_code error;
        if (!fs::is_regular_file(receipt_path, error) || !fs::is_regular_file(png, error)) return L"capture receipt not published";
        if (fs::file_size(receipt_path, error) > kMaxReceiptBytes) return L"capture receipt too large to summarise";
        std::ifstream file(receipt_path, std::ios::binary);
        const auto receipt = nlohmann::json::parse(file, nullptr, false);
        if (receipt.is_discarded() || !receipt.is_object() || receipt.value("schema", "") != "uzasset-preview-capture-v1")
            return L"capture receipt is not uzasset-preview-capture-v1";
        const std::string png_hash = assembly::sha256_file(png);
        if (png_hash != receipt.value("png_sha256", "")) return L"INTEGRITY FAILURE: the published PNG does not match its receipt";
        std::string text = "Capture " + narrow(png.wstring()) + "\r\nPNG sha256 " + png_hash + "\r\nState: " + receipt.value("state", "") + "\r\n";
        text += "Renderer: " + receipt.value("renderer_path", "") + " sha256 " + receipt.value("renderer_sha256", "") + "\r\n";
        text += "Scene: " + receipt.value("source_path", "") + " sha256 " + receipt.value("source_sha256", "") + "\r\n";
        if (receipt.contains("camera") && receipt.at("camera").is_object()) {
            const auto& camera = receipt.at("camera");
            text += "Camera: " + text_of(camera.value("entity", nlohmann::json())) + " position " + text_of(camera.value("position", nlohmann::json())) +
                    " look_at " + text_of(camera.value("look_at", nlohmann::json())) + " fov " + text_of(camera.value("fov", nlohmann::json())) + "\r\n";
        }
        if (receipt.contains("runtime_camera") && receipt.at("runtime_camera").is_object())
            text += "Runtime camera: entity " + text_of(receipt.at("runtime_camera").value("entity_id", nlohmann::json())) + " fov " +
                    text_of(receipt.at("runtime_camera").value("fov", nlohmann::json())) + "\r\n";
        if (receipt.contains("cook_manifest") && receipt.at("cook_manifest").is_object()) {
            const auto& manifest = receipt.at("cook_manifest");
            text += "Cook manifest: sha256 " + manifest.value("sha256", "") + "\r\n";
            if (manifest.contains("camera") && manifest.at("camera").is_object()) {
                const auto& camera = manifest.at("camera");
                text += "Camera preset: " + text_of(camera.value("preset", nlohmann::json())) + " yaw " + text_of(camera.value("yaw_deg", nlohmann::json())) +
                        " pitch " + text_of(camera.value("pitch_deg", nlohmann::json())) + " distance factor " +
                        text_of(camera.value("distance_factor", nlohmann::json())) + "\r\n";
            }
            text += "3D channel: " + text_of(manifest.value("channel", nlohmann::json("none"))) + "; mapping " +
                    text_of(manifest.value("coordinate_mapping", nlohmann::json())) + "\r\n";
            if (manifest.contains("source_files"))
                for (const auto& source : manifest.at("source_files"))
                    text += "Source artifact: " + text_of(source.value("path", nlohmann::json())) + " sha256 " + text_of(source.value("sha256", nlohmann::json())) + "\r\n";
        }
        if (receipt.contains("selection") && receipt.at("selection").is_object())
            text += "Selected source faces: " + text_of(receipt.at("selection").value("source_faces", nlohmann::json())) + " (entity id " +
                    text_of(receipt.at("selection").value("entity_id", nlohmann::json())) + ")\r\n";
        if (receipt.contains("resources"))
            for (const auto& resource : receipt.at("resources"))
                text += "Resource: " + text_of(resource.value("asset", nlohmann::json())) + " " + text_of(resource.value("kind", nlohmann::json())) +
                        (resource.contains("sha256") ? " sha256 " + text_of(resource.at("sha256")) : std::string()) + "\r\n";
        if (receipt.contains("runtime_errors") && receipt.at("runtime_errors").is_array() && !receipt.at("runtime_errors").empty())
            text += "Runtime errors: " + std::to_string(receipt.at("runtime_errors").size()) + "\r\n";
        // What the view does not render, per artifact, and the rendering assumptions the receipt states.
        if (receipt.contains("cook_manifest") && receipt.at("cook_manifest").is_object()) {
            const auto notices = receipt.at("cook_manifest").value("notices", nlohmann::json::array());
            if (notices.is_array() && !notices.empty()) {
                text += "Material notices (not rendered by this view): " + std::to_string(notices.size()) + "\r\n";
                for (std::size_t i = 0; i < notices.size() && i < 20; ++i)
                    if (notices[i].is_object())
                        text += "  " + text_of(notices[i].value("artifact", nlohmann::json())) + ": " + text_of(notices[i].value("detail", nlohmann::json())) + "\r\n";
            }
        }
        if (receipt.contains("rendering_assumptions") && receipt.at("rendering_assumptions").is_object())
            for (const char* key : {"texture_colour_spaces", "texture_sampling", "faces", "lighting", "output"})
                text += std::string("Rendering (") + key + "): " + text_of(receipt.at("rendering_assumptions").value(key, nlohmann::json())) + "\r\n";
        SetWindowTextW(details_, widen(text).c_str());
        return L"Capture published: " + png.wstring() + L" (sha256 " + widen(png_hash.substr(0, 16)) + L"...)";
    }

    void start_preview(bool capture) {
        if (busy_ || !document_) return;
        if (preview_.process) {
            if (!capture && preview_.view && IsWindow(preview_.view)) {
                // Refresh: the docked preview closes and opens again with the current camera, selection and channel.
                preview_.reopen = true;
                PostMessageW(preview_.view, WM_CLOSE, 0, 0);
                message_ = L"Refreshing the 3D preview";
            } else {
                message_ = L"3D preview is already open; close it first (View > Close 3D Preview)";
            }
            update_status();
            return;
        }
        fs::path capture_output;
        if (capture) {
            const auto chosen = choose_capture_output();
            if (!chosen) return;
            capture_output = fs::absolute(*chosen);
            fs::path receipt = capture_output;
            receipt += L".json";
            std::error_code error;
            if (fs::exists(capture_output, error) || fs::exists(receipt, error)) {
                message_ = L"Error: capture destination already exists (never replaced): " + capture_output.wstring();
                update_status();
                return;
            }
            if (!fs::is_directory(capture_output.parent_path(), error)) {
                message_ = L"Error: capture folder does not exist: " + capture_output.parent_path().wstring();
                update_status();
                return;
            }
        }
        if (renderer_.empty()) {
            const int answer = hidden_ ? IDNO : MessageBoxW(hwnd_,
                L"No UzEngine runtime DLL is configured for the 3D preview.\n\n"
                L"Choose the trusted runtime DLL now? It is loaded only by the separate preview process.",
                L"3D Preview", MB_YESNO | MB_ICONINFORMATION);
            if (answer != IDYES || !choose_renderer()) {
                message_ = L"3D preview needs a runtime DLL: start with --renderer <absolute path> or use "
                           L"File > Choose Renderer DLL";
                update_status();
                return;
            }
        }
        std::error_code error;
        auto extension = renderer_.extension().wstring();
        std::transform(extension.begin(), extension.end(), extension.begin(),
                       [](wchar_t c) { return c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c - L'A' + L'a') : c; });
        if (!renderer_.is_absolute() || extension != L".dll" || !fs::is_regular_file(renderer_, error)) {
            message_ = L"Error: renderer must be an existing absolute .dll path (" + renderer_.wstring() +
                       L"); use File > Choose Renderer DLL";
            update_status();
            return;
        }
        cook_folder_ = create_owned_folder();
        const auto source = document_->path, output = cook_folder_ / L"cook";
        // The cook carries the reference camera (preset, orbit, zoom), the UV view's selected face (the linked 3D
        // highlight) and what the 3D view shows: the source material, or the channel chosen as the UV background.
        CookOptions options;
        options.camera.preset = camera_preset();
        options.camera.yaw_deg = yaw_deg_;
        options.camera.pitch_deg = pitch_deg_;
        options.camera.distance_factor = distance_factor_;
        options.channel = cook_channel();
        if (const auto selected = uv_view_selected_face(uv_)) options.selected_faces.push_back(*selected);
        capture_output_ = capture_output;
        message_ = capture ? L"Cooking the 3D capture" : L"Cooking diagnostic 3D preview";
        try {
            begin_job(JobKind::cook, [source, output, options] {
                JobResult result;
                result.kind = JobKind::cook;
                try {
                    result.manifest = cook_preview(source, output, options);
                } catch (const std::exception& failure) {
                    result.error = failure.what();
                } catch (...) {
                    result.error = "Unknown cook failure";
                }
                return result;
            });
        } catch (...) {
            remove_owned(std::exchange(cook_folder_, {}));
            throw;
        }
    }

    void finish_cook(JobResult& result) {
        const auto folder = std::exchange(cook_folder_, {});
        try {
            if (!result.error.empty()) throw std::runtime_error("preview cook failed: " + result.error);
            if (!document_) throw std::runtime_error("no asset is loaded");
            const auto& files = result.manifest.at("source").at("files");
            const auto& sources = document_->loaded.source_files;
            bool same = files.size() == sources.size();
            for (std::size_t i = 0; same && i < sources.size(); ++i)
                same = files.at(i).at("sha256").get<std::string>() == sources[i].sha256;
            if (!same) throw std::runtime_error("source changed since it was loaded; reload (F5) before the preview");
            launch_preview(folder, folder / L"cook" / L"scene.uzscene", std::exchange(capture_output_, {}));
        } catch (...) {
            capture_output_.clear();
            remove_owned(folder);
            throw;
        }
        const std::wstring selection = result.manifest.contains("selection") && result.manifest.at("selection").is_object()
            ? L"; selected face highlighted" : L"";
        const std::string channel = result.manifest.contains("material_view") && result.manifest.at("material_view").is_object()
            ? result.manifest.at("material_view").value("channel", "none") : "none";
        const std::size_t notices = result.manifest.contains("material_view") && result.manifest.at("material_view").is_object()
            ? result.manifest.at("material_view").value("notices", nlohmann::json::array()).size() : 0;
        message_ = (preview_.capture.empty() ? L"3D preview opening in the 3D pane" : L"3D capture started (hidden)") + std::wstring(L": camera ") +
                   camera_text() + L", showing " + widen(channel) + selection +
                   (notices ? L"; " + std::to_wstring(notices) + L" material notices (not rendered)" : std::wstring()) +
                   L"; preview only (GLB-embedded textures on TEXCOORD_0), not production approval";
    }

    void launch_preview(const fs::path& folder, const fs::path& scene, const fs::path& capture) {
        const auto executable = executable_path();
        std::wstring command = quote(executable.wstring()) + L" preview " + quote(scene.wstring()) + L" --renderer " +
                               quote(renderer_.wstring());
        if (!capture.empty()) command += L" --capture " + quote(capture.wstring()) + L" --frames 120";
        // The docked preview's window becomes a child of the 3D pane (the child checks the pane, this process and
        // its DPI awareness before loading the runtime).
        else command += L" --embed-parent " + std::to_wstring(reinterpret_cast<std::uintptr_t>(pane_));

        SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
        Handle log(CreateFileW((folder / L"preview.log").c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit, CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!log.value) throw std::runtime_error("Cannot create the preview log");

        SIZE_T size{};
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        std::vector<unsigned char> storage(size);
        auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!InitializeProcThreadAttributeList(attributes, 1, 0, &size))
            throw std::runtime_error("Cannot prepare the preview process attributes");
        struct AttributeGuard {
            LPPROC_THREAD_ATTRIBUTE_LIST list;
            ~AttributeGuard() { DeleteProcThreadAttributeList(list); }
        } attribute_guard{attributes};
        HANDLE inherited = log.value; // Only the log handle reaches the child.
        if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &inherited, sizeof(inherited),
                                       nullptr, nullptr))
            throw std::runtime_error("Cannot restrict the preview process handles");

        Handle job(CreateJobObjectW(nullptr, nullptr));
        if (!job.value) throw std::runtime_error("Cannot create the preview job object");
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
            throw std::runtime_error("Cannot configure the preview job object");

        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdOutput = log.value;
        startup.StartupInfo.hStdError = log.value;
        startup.lpAttributeList = attributes;
        PROCESS_INFORMATION info{};
        if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
                            CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr,
                            folder.c_str(), &startup.StartupInfo, &info))
            throw std::runtime_error("Cannot start the preview process (error " + std::to_string(GetLastError()) + ")");
        Handle process(info.hProcess), thread(info.hThread);
        if (!AssignProcessToJobObject(job.value, process.value) || ResumeThread(thread.value) == static_cast<DWORD>(-1)) {
            TerminateProcess(process.value, 1);
            WaitForSingleObject(process.value, 5000);
            throw std::runtime_error("Cannot place the preview process in its job object");
        }
        preview_.process = process.release();
        preview_.job = job.release();
        preview_.pid = info.dwProcessId;
        preview_.folder = folder;
        preview_.capture = capture;
        if (capture.empty()) set_pane_text(L"3D preview: starting (PID " + std::to_wstring(preview_.pid) + L")");
    }

    std::wstring preview_failure(const fs::path& log) const {
        std::ifstream file(log, std::ios::binary | std::ios::ate);
        const auto end = file.tellg();
        if (end < 0) return L"error output unreadable";
        const auto count = std::min<std::streamoff>(static_cast<std::streamoff>(end), 65536);
        file.seekg(-count, std::ios::end);
        std::string text(static_cast<std::size_t>(count), '\0');
        file.read(text.data(), static_cast<std::streamsize>(count));
        text.resize(static_cast<std::size_t>(file.gcount()));
        while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
        const auto line = text.substr(text.find_last_of('\n') == std::string::npos ? 0 : text.find_last_of('\n') + 1);
        const auto parsed = nlohmann::json::parse(line, nullptr, false);
        if (!parsed.is_discarded() && parsed.contains("error") && parsed["error"].contains("message") &&
            parsed["error"]["message"].is_string())
            return widen(parsed["error"]["message"].get<std::string>());
        return line.empty() ? L"no error output" : widen(line.substr(0, 400));
    }

    void on_preview_exit() {
        DWORD code = 1;
        GetExitCodeProcess(preview_.process, &code);
        auto child = std::exchange(preview_, {});
        CloseHandle(child.process);
        CloseHandle(child.job);
        std::wstring failure;
        if (code != 0) {
            try {
                failure = preview_failure(child.folder / L"preview.log");
            } catch (...) {
                failure = L"error output unreadable";
            }
        }
        remove_owned(child.folder); // The child has exited, so the private folder is no longer in use.
        const bool captured = !child.capture.empty();
        if (!captured) {
            // The docked view went with the child; the keyboard focus it held returns to the pane.
            set_pane_text(code == 0 ? L"3D preview: closed" : L"3D preview: ended with exit code " + std::to_wstring(code));
            if (!GetFocus() && GetActiveWindow() == hwnd_) SetFocus(pane_);
        }
        if (code == 0 && captured) {
            try {
                last_capture_ = capture_summary(child.capture);
            } catch (const std::exception& error) {
                last_capture_ = L"capture receipt unreadable: " + widen(error.what());
            }
            message_ = last_capture_.starts_with(L"Capture published") ? last_capture_ : L"Error: " + last_capture_;
        } else if (code == 0) {
            message_ = L"3D preview closed";
        } else {
            message_ = (captured ? L"Error: 3D capture exited with code " : L"Error: 3D preview exited with code ") + std::to_wstring(code) + L": " + failure;
            if (captured) last_capture_.clear();
        }
        update_commands();
        update_status();
        if (code == 0 && child.reopen) start_preview(false);
    }

    // Waits for the preview child while answering only the messages other threads send to this one (a docked
    // child's window teardown can send to its parent), never the posted ones.
    bool wait_for_preview(DWORD milliseconds) {
        const ULONGLONG deadline = GetTickCount64() + milliseconds;
        for (;;) {
            const ULONGLONG now = GetTickCount64();
            if (now >= deadline) return false;
            const DWORD wait = MsgWaitForMultipleObjectsEx(1, &preview_.process, static_cast<DWORD>(deadline - now), QS_SENDMESSAGE, 0);
            if (wait == WAIT_OBJECT_0) return true;
            if (wait != WAIT_OBJECT_0 + 1) return false;
            MSG message;
            PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
        }
    }

    // Stop the owned preview first; never leave close blocked on non-cancellable import.
    void shutdown() noexcept {
        if (shut_down_) return;
        shut_down_ = true;
        {
            std::lock_guard lock(shared_->mutex);
            shared_->closing = true;
        }
        cancel_->store(true); // Store verification stops at its next 1 MiB chunk.
        if (preview_.process) {
            // A docked preview is asked to close first (it shuts its runtime down and exits 0); only one that does not
            // end within 3 s is ended by closing its kill-on-close job, like a capture child.
            if (preview_.view && IsWindow(preview_.view) && PostMessageW(preview_.view, WM_CLOSE, 0, 0)) wait_for_preview(3000);
            CloseHandle(preview_.job);
            const bool exited = WaitForSingleObject(preview_.process, 5000) == WAIT_OBJECT_0;
            CloseHandle(preview_.process);
            if (exited) remove_owned(preview_.folder);
            preview_ = {};
        }
        if (worker_.joinable()) {
            if (status_) {
                SendMessageW(status_, SB_SETTEXTW, 0, reinterpret_cast<LPARAM>(L"Closing: waiting for the background job"));
                UpdateWindow(status_);
            }
            if (WaitForSingleObject(worker_.native_handle(), 3000) != WAIT_OBJECT_0) {
                // Import owns no source writes. Preserve any unfinished private cook directory.
                OutputDebugStringW(L"UzAsset3D: forced-close-abandoned-worker (exit 1460)\n");
                TerminateProcess(GetCurrentProcess(), ERROR_TIMEOUT);
                std::abort();
            }
            worker_.join();
        }
        {
            std::lock_guard lock(shared_->mutex);
            shared_->result.reset();
        }
        if (form_) DestroyWindow(form_);
        if (service_) service_->shutdown(); // Ends its workers; the store lock goes with the service.
        service_.reset();
        remove_owned(std::exchange(cook_folder_, {}));
    }
};

} // namespace

int run_workbench(const WorkbenchOptions& options) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2); // Fails harmlessly if already set.
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    struct ComGuard {
        bool active;
        ~ComGuard() { if (active) CoUninitialize(); }
    } com_guard{SUCCEEDED(com)};
    reclaim_orphaned_preview_folders();
    Workbench workbench(options);
    return workbench.run();
}

} // namespace uzasset

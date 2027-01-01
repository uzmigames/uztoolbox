#include "platform/host.h"
#include "platform/live_texture.h"
#include <windows.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <string>

namespace uz::editor {
namespace {

template <typename T>
void Release(T* thing) {
    if (thing) thing->Release();
}

/// What the person chooses in the dialog of Windows. A thread of its own calls it, because the dialog holds the one that opens it.
std::vector<std::filesystem::path> AskForItems(HWND owner, FILEOPENDIALOGOPTIONS options, const COMDLG_FILTERSPEC* kind) {
    std::vector<std::filesystem::path> chosen;
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return chosen;
    IFileOpenDialog* dialog = nullptr;
    IShellItemArray* items = nullptr;
    DWORD count = 0;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))) && SUCCEEDED(dialog->SetOptions(options | FOS_FORCEFILESYSTEM)) &&
        (!kind || SUCCEEDED(dialog->SetFileTypes(1, kind))) && SUCCEEDED(dialog->Show(owner)) && SUCCEEDED(dialog->GetResults(&items)))
        items->GetCount(&count);
    for (DWORD i = 0; i < count; ++i) {
        IShellItem* item = nullptr;
        wchar_t* name = nullptr;
        if (SUCCEEDED(items->GetItemAt(i, &item)) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &name))) chosen.emplace_back(name);
        CoTaskMemFree(name);
        Release(item);
    }
    Release(items);
    Release(dialog);
    CoUninitialize();
    return chosen;
}

} // namespace

void Host::CallPerson() const {
    if (isHidden || !window || GetForegroundWindow() == window) return;
    FLASHWINFO how{sizeof(how), static_cast<HWND>(window), FLASHW_TRAY | FLASHW_TIMERNOFG, 3, 0};
    FlashWindowEx(&how);
}

void Host::OpenFolder(const std::filesystem::path& folder) const {
    if (!isHidden) ShellExecuteW(static_cast<HWND>(window), L"explore", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void Host::OpenFile(const std::filesystem::path& file) const {
    if (isHidden) return;
    // A program or a script would run. The folder shows it instead.
    std::wstring kind = file.extension().wstring();
    for (wchar_t& letter : kind) letter = static_cast<wchar_t>(towlower(letter));
    for (const wchar_t* runs : {L".exe", L".bat", L".cmd", L".com", L".ps1", L".py", L".pyw", L".vbs", L".js", L".msi", L".lnk", L".reg", L".scr", L".hta", L".wsf"})
        if (kind == runs) return OpenFolder(file.parent_path());
    ShellExecuteW(static_cast<HWND>(window), nullptr, file.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void Host::PickFolder(Later<std::filesystem::path>& result) const {
    result.Start([owner = static_cast<HWND>(window)] {
        const std::vector<std::filesystem::path> chosen = AskForItems(owner, FOS_PICKFOLDERS, nullptr);
        return chosen.empty() ? std::filesystem::path() : chosen.front();
    });
}

void Host::PickFiles(Later<std::vector<std::filesystem::path>>& result, const wchar_t* name, const wchar_t* patterns) const {
    result.Start([owner = static_cast<HWND>(window), name = std::wstring(name), patterns = std::wstring(patterns)] {
        const COMDLG_FILTERSPEC kind{name.c_str(), patterns.c_str()};
        return AskForItems(owner, FOS_ALLOWMULTISELECT | FOS_FILEMUSTEXIST, &kind);
    });
}

bool LiveTexture::Update(const Host& host, const unsigned char* rgba, uint32_t width, uint32_t height) {
    m_view = host.makePicture ? host.makePicture(rgba, width, height) : std::function<ImTextureID()>();
    m_width = width, m_height = height;
    return m_view != nullptr;
}

} // namespace uz::editor

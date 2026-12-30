#include "storage.h"
#include <windows.h>
#include <shlobj.h>
#include "handle.h"

#pragma comment(lib, "shell32.lib")

namespace cadence::win {

std::wstring app_data_dir() {
    PWSTR p = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &p))) dir = p;
    CoTaskMemFree(p);
    dir += L"\\Cadence";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

static std::wstring g_profiles_override;
void set_profiles_path_override(const std::wstring& path) { g_profiles_override = path; }
std::wstring profiles_path() { return g_profiles_override.empty() ? app_data_dir() + L"\\profiles.ini" : g_profiles_override; }

std::optional<std::string> read_text_file(const std::wstring& path) {
    UniqueHandle f(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
    if (!f) return std::nullopt;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(f.get(), &sz) || sz.QuadPart > 64 * 1024 * 1024) return std::nullopt;
    std::string s(static_cast<size_t>(sz.QuadPart), '\0');
    DWORD rd = 0;
    if (!s.empty() && !ReadFile(f.get(), s.data(), static_cast<DWORD>(s.size()), &rd, nullptr)) return std::nullopt;
    s.resize(rd);
    return s;
}

bool write_text_file(const std::wstring& path, const std::string& text) {
    std::wstring tmp = path + L".tmp";
    {
        UniqueHandle f(CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr));
        if (!f) return false;
        DWORD wr = 0;
        if (!WriteFile(f.get(), text.data(), static_cast<DWORD>(text.size()), &wr, nullptr) || wr != text.size()) return false;
        FlushFileBuffers(f.get());
    }
    return MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
}

ProfileSet load_profiles(std::vector<std::string>* errors) {
    auto t = read_text_file(profiles_path());
    return t ? ProfileSet::parse(*t, errors) : ProfileSet{};
}

bool save_profiles(const ProfileSet& set) { return write_text_file(profiles_path(), set.serialize()); }

}  // namespace cadence::win

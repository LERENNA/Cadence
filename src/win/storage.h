// Profile persistence: %APPDATA%\Cadence\profiles.ini (UTF-8). Writes go to a temp file that
// replaces the original, so a crash never leaves a half-written profile file.
#pragma once
#include <optional>
#include <string>
#include "core/profile.h"

namespace cadence::win {

std::wstring app_data_dir();       // created on demand
std::wstring profiles_path();
// Use another profiles file (developer/test instances must not touch the user's profiles).
void set_profiles_path_override(const std::wstring& path);
// unreadable: set when the file exists but cannot be read right now (locked, network folder not there yet). Do not save
// over it then.
ProfileSet load_profiles(std::vector<std::string>* errors = nullptr, bool* unreadable = nullptr);
bool save_profiles(const ProfileSet& set);  // the first save of a run keeps the previous file as .bak
std::optional<std::string> read_text_file(const std::wstring& path, bool* missing = nullptr);
bool write_text_file(const std::wstring& path, const std::string& text);  // atomic replace

}  // namespace cadence::win

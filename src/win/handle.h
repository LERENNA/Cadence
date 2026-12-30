// RAII wrappers for Win32 handles and mapped views.
#pragma once
#include <windows.h>
#include <string>
#include <utility>

namespace cadence::win {

class UniqueHandle {
public:
    UniqueHandle() = default;
    explicit UniqueHandle(HANDLE h) : h_(valid(h) ? h : nullptr) {}
    ~UniqueHandle() { reset(); }
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;
    UniqueHandle(UniqueHandle&& o) noexcept : h_(std::exchange(o.h_, nullptr)) {}
    UniqueHandle& operator=(UniqueHandle&& o) noexcept {
        if (this != &o) { reset(); h_ = std::exchange(o.h_, nullptr); }
        return *this;
    }
    void reset(HANDLE h = nullptr) {
        if (h_) CloseHandle(h_);
        h_ = valid(h) ? h : nullptr;
    }
    HANDLE get() const { return h_; }
    HANDLE release() { return std::exchange(h_, nullptr); }
    explicit operator bool() const { return h_ != nullptr; }

private:
    static bool valid(HANDLE h) { return h && h != INVALID_HANDLE_VALUE; }
    HANDLE h_ = nullptr;
};

class UniqueView {
public:
    UniqueView() = default;
    explicit UniqueView(void* p) : p_(p) {}
    ~UniqueView() { reset(); }
    UniqueView(const UniqueView&) = delete;
    UniqueView& operator=(const UniqueView&) = delete;
    UniqueView(UniqueView&& o) noexcept : p_(std::exchange(o.p_, nullptr)) {}
    UniqueView& operator=(UniqueView&& o) noexcept {
        if (this != &o) { reset(); p_ = std::exchange(o.p_, nullptr); }
        return *this;
    }
    void reset() { if (p_) UnmapViewOfFile(p_); p_ = nullptr; }
    void* get() const { return p_; }

private:
    void* p_ = nullptr;
};

// Formats GetLastError()-style codes.
std::wstring error_text(DWORD code);
std::string to_utf8(const std::wstring& w);
std::wstring to_wide(const std::string& s);
std::wstring file_name_of(const std::wstring& path);
std::wstring dir_of(const std::wstring& path);
std::wstring module_dir();  // folder of the running exe/dll that contains this code

}  // namespace cadence::win

#include "integration/renderdragon/FileRedirect.h"

#include "ll/api/memory/Hook.h"

#include <Windows.h>
#include <deque>

namespace cosmos {
namespace {
std::deque<Redirect> redirects; // Filled before the hooks go in and never changed after.

// The redirect for `path`, or null.
Redirect* match(wchar_t const* path) noexcept {
    if (!path) return nullptr;
    const std::wstring_view name(path);
    for (auto& redirect : redirects) {
        const auto size = redirect.ending.size();
        if (name.size() < size) continue;
        bool same = true;
        for (std::size_t i = size; same && i-- > 0;) {
            const auto c = name[name.size() - size + i];
            same = (c == L'\\' ? L'/' : c) == redirect.ending[i];
        }
        if (same) return &redirect;
    }
    return nullptr;
}

std::atomic<decltype(&CreateFileW)> originalCreateFile{};
std::atomic<decltype(&GetFileAttributesExW)> originalGetAttributes{};

// Another thread can arrive in the instant between the hook going in and its original being known.
template <class F>
F known(std::atomic<F> const& original) noexcept {
    for (;;) {
        if (const auto function = original.load()) return function;
        SwitchToThread();
    }
}

HANDLE WINAPI openFile(LPCWSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES security, DWORD disposition, DWORD flags, HANDLE like) {
    const auto open = known(originalCreateFile);
    if (auto* redirect = match(path); redirect && disposition == OPEN_EXISTING && !(access & (GENERIC_WRITE | GENERIC_ALL | FILE_WRITE_DATA))) {
        const auto handle = open(redirect->target.c_str(), access, share, security, disposition, flags, like);
        if (handle != INVALID_HANDLE_VALUE) {
            // Opening for data, not just to look at the file's size or date.
            if (access & (GENERIC_READ | FILE_READ_DATA)) redirect->served = true;
            return handle;
        }
    }
    return open(path, access, share, security, disposition, flags, like);
}

// Some readers take the size from the path before they open it.
BOOL WINAPI fileAttributes(LPCWSTR path, GET_FILEEX_INFO_LEVELS level, LPVOID out) {
    const auto attributes = known(originalGetAttributes);
    if (const auto* redirect = match(path); redirect && attributes(redirect->target.c_str(), level, out)) return TRUE;
    return attributes(path, level, out);
}

template <class F>
bool hookFunction(HMODULE library, char const* name, F detour, std::atomic<F>& original) {
    static_assert(sizeof(original) == sizeof(void*));
    const auto target = reinterpret_cast<void*>(GetProcAddress(library, name));
    return target && ll::memory::hook(target, reinterpret_cast<void*>(detour), reinterpret_cast<void**>(&original), ll::memory::HookPriority::Normal) == 0;
}
}

Redirect& redirectFile(std::wstring_view ending, std::filesystem::path const& target) {
    auto& redirect = redirects.emplace_back();
    redirect.ending = ending;
    redirect.target = target.wstring();
    return redirect;
}

bool installRedirects() {
    if (redirects.empty()) return true;
    const auto library = GetModuleHandleW(L"kernelbase.dll");
    return library && hookFunction(library, "GetFileAttributesExW", &fileAttributes, originalGetAttributes) &&
           hookFunction(library, "CreateFileW", &openFile, originalCreateFile);
}

std::filesystem::path gameDataFolder() {
    wchar_t exe[32768];
    const auto length = GetModuleFileNameW(nullptr, exe, DWORD(std::size(exe)));
    return std::filesystem::path(std::wstring_view(exe, length)).parent_path() / "data";
}
}

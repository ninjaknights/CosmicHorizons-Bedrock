#pragma once
#include <atomic>
#include <filesystem>
#include <string>
#include <string_view>

namespace cosmos {
// Hands the game a file of ours when it opens one of its own for reading. The game's files are
// never changed. Add every redirect, then call installRedirects once, while the mod loads.
struct Redirect {
    std::wstring ending; // Last part of the game file's path, with forward slashes.
    std::wstring target;
    std::atomic<bool> served{}; // The game has read it.
};
Redirect& redirectFile(std::wstring_view ending, std::filesystem::path const& target);
bool installRedirects(); // False if the game's file functions cannot be reached.

std::filesystem::path gameDataFolder(); // <game>/data.
}

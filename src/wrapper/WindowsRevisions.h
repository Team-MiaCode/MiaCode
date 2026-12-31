#pragma once

#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>

namespace miacode::revisions {

namespace fs = std::filesystem;
using Version = std::array<int, 3>;

inline constexpr auto kIndex = L"app/.miacode-release-files";
inline constexpr auto kVersion = L"app/.miacode-release-version";
inline constexpr auto kManifest = L"manifest.txt";
inline constexpr auto kArchive = L"package.zip";
inline constexpr auto kStaged = L"revision";
inline constexpr std::uint64_t kMaxExtractedBytes = 4ULL * 1024 * 1024 * 1024;

struct Package {
    std::uint64_t bytes = 0;
    std::string sha256;
};

struct Manifest {
    std::string raw;
    std::string version;
    Package full;
    Package patch;
    std::string indexHash;
    std::string base;
};

void require(bool ok, const char* message);
fs::path archivePath(const std::string& name);
Manifest readManifest(const fs::path& path);
bool matchesBase(const fs::path& root, const Manifest& manifest);
void checkTask(const fs::path& task);
void checkPackage(FILE* file, const Package& package);
void verifyTree(const fs::path& directory, const Manifest& manifest, const fs::path& reuseFrom = {});
std::optional<int> launchInstalled(const fs::path& root);
void install(const fs::path& root, const fs::path& task, unsigned long pid);

} // namespace miacode::revisions

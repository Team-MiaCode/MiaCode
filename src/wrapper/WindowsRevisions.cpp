#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#include <shlobj.h>
#include <wincrypt.h>
#include <share.h>

#include "wrapper/WindowsRevisions.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <fstream>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace miacode::revisions {

constexpr std::uint64_t kMaxPackageBytes = 2ULL * 1024 * 1024 * 1024;
constexpr auto kConfirmed = L"manifest.ok";
constexpr auto kTrial = L"manifest.trial";

struct HandleCloser {
    void operator()(HANDLE handle) const { CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, HandleCloser>;
Handle validHandle(HANDLE handle)
{
    return Handle(handle == INVALID_HANDLE_VALUE ? nullptr : handle);
}

void require(bool condition, const char* reason)
{
    if (!condition) {
        throw std::runtime_error(reason);
    }
}

std::wstring quote(const fs::path& path)
{
    // All path arguments name files or non-root directories.
    return L"\"" + path.wstring() + L"\"";
}

DWORD attributes(const fs::path& path)
{
    const DWORD value = GetFileAttributesW(path.c_str());
    if (value == INVALID_FILE_ATTRIBUTES) {
        const DWORD error = GetLastError();
        require(error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND,
                "cannot inspect installation path");
    } else {
        require((value & FILE_ATTRIBUTE_REPARSE_POINT) == 0, "installation contains a reparse point");
    }
    return value;
}

bool pathExists(const fs::path& path)
{
    return attributes(path) != INVALID_FILE_ATTRIBUTES;
}

void checkAncestors(const fs::path& path)
{
    require(path.is_absolute() && path == path.lexically_normal(), "invalid installation path");
    for (auto current = path; !current.empty(); current = current.parent_path()) {
        require(pathExists(current), "installation directory is missing");
        if (current == current.root_path()) {
            break;
        }
    }
}

bool isElevated()
{
    HANDLE token = nullptr;
    require(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token), "cannot inspect updater token");
    const Handle guard(token);
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    require(GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size),
            "cannot inspect updater elevation");
    return elevation.TokenIsElevated != 0;
}

Version readVersion(std::string_view source)
{
    Version result{};
    for (size_t index = 0; index < result.size(); ++index) {
        const size_t delimiter = source.find('.');
        require((index + 1 == result.size()) == (delimiter == source.npos), "invalid release version");
        const auto part = source.substr(0, delimiter);
        require(!part.empty() && (part.size() == 1 || part.front() != '0')
                    && part.find_first_not_of("0123456789") == part.npos, "invalid version component");
        const auto [end, error] = std::from_chars(part.data(), part.data() + part.size(), result[index]);
        require(error == std::errc() && end == part.data() + part.size() && result[index] >= 0,
                "invalid release version");
        if (delimiter != source.npos) {
            source.remove_prefix(delimiter + 1);
        }
    }
    return result;
}

class Sha256
{
public:
    Sha256()
    {
        require(BCryptOpenAlgorithmProvider(&algorithm_, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0,
                "cannot initialize SHA-256");
        if (BCryptCreateHash(algorithm_, &hash_, nullptr, 0, nullptr, 0, 0) != 0) {
            BCryptCloseAlgorithmProvider(algorithm_, 0);
            throw std::runtime_error("cannot create SHA-256 digest");
        }
    }

    ~Sha256()
    {
        BCryptDestroyHash(hash_);
        BCryptCloseAlgorithmProvider(algorithm_, 0);
    }

    void add(const void* data, ULONG size)
    {
        require(BCryptHashData(hash_, static_cast<PUCHAR>(const_cast<void*>(data)), size, 0) == 0, "cannot hash update");
    }

    std::array<unsigned char, 32> finish()
    {
        std::array<unsigned char, 32> digest{};
        require(BCryptFinishHash(hash_, digest.data(), static_cast<ULONG>(digest.size()), 0) == 0,
                "cannot finish update digest");
        return digest;
    }

private:
    BCRYPT_ALG_HANDLE algorithm_ = nullptr;
    BCRYPT_HASH_HANDLE hash_ = nullptr;
};

std::vector<BYTE> decodeBase64(const std::string& value)
{
    DWORD size = 0;
    require(!value.empty() && CryptStringToBinaryA(value.data(), static_cast<DWORD>(value.size()),
                CRYPT_STRING_BASE64 | CRYPT_STRING_STRICT, nullptr, &size, nullptr, nullptr),
            "invalid update signature encoding");
    std::vector<BYTE> bytes(size);
    require(CryptStringToBinaryA(value.data(), static_cast<DWORD>(value.size()),
                CRYPT_STRING_BASE64 | CRYPT_STRING_STRICT, bytes.data(), &size, nullptr, nullptr),
            "invalid update signature encoding");
    return bytes;
}

void verifySignature(std::string payload, const std::string& signatureText)
{
    auto publicKey = decodeBase64(MIACODE_WINDOWS_UPDATE_PUBLIC_KEY);
    auto signature = decodeBase64(signatureText);
    CERT_PUBLIC_KEY_INFO* keyInfo = nullptr;
    DWORD infoBytes = 0;
    require(CryptDecodeObjectEx(X509_ASN_ENCODING, X509_PUBLIC_KEY_INFO, publicKey.data(),
                static_cast<DWORD>(publicKey.size()), CRYPT_DECODE_ALLOC_FLAG, nullptr, &keyInfo, &infoBytes),
            "invalid update public key");
    BCRYPT_KEY_HANDLE key = nullptr;
    const BOOL imported = CryptImportPublicKeyInfoEx2(X509_ASN_ENCODING, keyInfo, 0, nullptr, &key);
    LocalFree(keyInfo);
    require(imported, "cannot import update public key");
    const auto destroyKey = [](void* value) { BCryptDestroyKey(value); };
    const std::unique_ptr<void, decltype(destroyKey)> guard(key, destroyKey);
    Sha256 hash;
    hash.add(payload.data(), static_cast<ULONG>(payload.size()));
    auto digest = hash.finish();
    BCRYPT_PKCS1_PADDING_INFO padding{BCRYPT_SHA256_ALGORITHM};
    require(BCryptVerifySignature(key, &padding, digest.data(), static_cast<ULONG>(digest.size()),
                signature.data(), static_cast<ULONG>(signature.size()), BCRYPT_PAD_PKCS1) == 0,
            "update signature verification failed");
}

bool isManagedDirectory(const fs::path& name)
{
    return name == L"app" || name == L"assets" || name == L"licenses";
}

fs::path archivePath(const std::string& name)
{
    require(!name.empty() && name.find_first_of("\\:\0", 0, 3) == name.npos, "invalid archive path");
    const auto path = fs::u8path(name);
    require(!path.has_root_path() && !path.filename().empty() && path == path.lexically_normal(),
            "invalid archive path");
    for (const auto& part : path) {
        const auto value = part.wstring();
        require(value != L"." && value != L".." && value.back() != L'.' && value.back() != L' '
                    && value.find_first_of(L"<>\"|?*") == value.npos, "invalid archive filename");
        const auto stem = value.substr(0, value.find('.'));
        const bool reserved = CompareStringOrdinal(stem.c_str(), -1, L"CON", -1, TRUE) == CSTR_EQUAL
            || CompareStringOrdinal(stem.c_str(), -1, L"PRN", -1, TRUE) == CSTR_EQUAL
            || CompareStringOrdinal(stem.c_str(), -1, L"AUX", -1, TRUE) == CSTR_EQUAL
            || CompareStringOrdinal(stem.c_str(), -1, L"NUL", -1, TRUE) == CSTR_EQUAL
            || (stem.size() == 4 && (CompareStringOrdinal(stem.c_str(), 3, L"COM", 3, TRUE) == CSTR_EQUAL
                                  || CompareStringOrdinal(stem.c_str(), 3, L"LPT", 3, TRUE) == CSTR_EQUAL));
        require(!reserved, "reserved Windows filename in update");
    }
    const auto root = *path.begin();
    if (path == root) {
        if (root == L"LICENSE" || root == L"THIRD_PARTY_NOTICES.md") {
            return path;
        }
        throw std::runtime_error("unexpected file at package root");
    }
    require(isManagedDirectory(root), "unexpected directory in update package");
    return path;
}

struct CaseInsensitivePath {
    bool operator()(const fs::path& left, const fs::path& right) const
    {
        const auto leftName = left.generic_wstring();
        const auto rightName = right.generic_wstring();
        return CompareStringOrdinal(leftName.c_str(), -1, rightName.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    }
};

using Files = std::set<fs::path, CaseInsensitivePath>;

std::string hexDigest(Sha256& hash)
{
    constexpr char hex[] = "0123456789abcdef";
    std::string digest;
    for (auto byte : hash.finish()) {
        digest += hex[byte >> 4];
        digest += hex[byte & 15];
    }
    return digest;
}

std::string digestOf(std::string_view data)
{
    Sha256 hash;
    hash.add(data.data(), static_cast<ULONG>(data.size()));
    return hexDigest(hash);
}

void checkPackage(FILE* file, const Package& package)
{
    Sha256 hash;
    std::array<unsigned char, 64 * 1024> buffer{};
    std::uint64_t bytes = 0;
    while (const auto count = fread(buffer.data(), 1, buffer.size(), file)) {
        bytes += count;
        require(bytes <= package.bytes, "file exceeds expected size");
        hash.add(buffer.data(), static_cast<ULONG>(count));
    }
    require(!ferror(file) && bytes == package.bytes && hexDigest(hash) == package.sha256
                && _fseeki64(file, 0, SEEK_SET) == 0, "file checksum mismatch");
}

std::string readSmall(const fs::path& path, size_t limit)
{
    require(pathExists(path), "missing release metadata");
    const auto size = fs::file_size(path);
    require(size > 0 && size <= limit, "invalid release metadata size");
    std::ifstream input(path, std::ios::binary);
    std::string result(static_cast<size_t>(size), '\0');
    require(input.read(result.data(), static_cast<std::streamsize>(size))
                && input.peek() == std::char_traits<char>::eof(), "cannot read release metadata");
    return result;
}

bool isDigest(const std::string& text)
{
    return text.size() == 64 && text.find_first_not_of("0123456789abcdef") == text.npos;
}

std::uint64_t readSize(std::string_view bytes)
{
    std::uint64_t result = 0;
    const auto [end, error] = std::from_chars(bytes.data(), bytes.data() + bytes.size(), result);
    require(error == std::errc() && end == bytes.data() + bytes.size(), "invalid update size");
    return result;
}

Package readPackage(const std::string& bytes, const std::string& digest, const std::string& url)
{
    const Package result{readSize(bytes), digest};
    require(result.bytes > 0 && result.bytes <= kMaxPackageBytes && isDigest(digest) && url.starts_with("https://"),
            "invalid package metadata");
    return result;
}

Manifest readManifest(const fs::path& path)
{
    Manifest result;
    result.raw = readSmall(path, 8192);
    std::istringstream stream(result.raw);
    std::array<std::string, 12> fields;
    for (auto& field : fields) {
        require(static_cast<bool>(std::getline(stream, field)), "incomplete manifest");
    }
    require(stream.peek() == std::char_traits<char>::eof() && result.raw.back() == '\n'
                && fields[0] == "MiaCode Windows revision v2", "unsupported manifest format");
    verifySignature(result.raw.substr(0, result.raw.size() - fields.back().size() - 1), fields.back());
#if defined(_M_ARM64) || defined(__aarch64__)
    require(fields[1] == "windows-arm64", "incorrect release architecture");
#elif defined(_M_X64) || defined(__x86_64__)
    require(fields[1] == "windows-x64", "incorrect release architecture");
#else
    throw std::runtime_error("unsupported architecture");
#endif
    result.version = fields[2];
    readVersion(result.version);
    result.full = readPackage(fields[3], fields[4], fields[5]);
    result.indexHash = fields[6];
    require(isDigest(result.indexHash), "invalid release file index hash");
    // Older v2 manifests specify one base version. Only their full ZIP is universal.
    if (fields[7] == "-" && fields[8] != "0") {
        result.fileList = readPackage(fields[8], fields[9], fields[10]);
        require(result.fileList.bytes <= 16 * 1024 * 1024, "file list too large");
    }
    return result;
}

std::string baseVersion(const fs::path& root)
{
    auto text = readSmall(root / kVersion, 48);
    require(text.back() == '\n', "invalid base version");
    text.pop_back();
    readVersion(text);
    return text;
}

void checkTarget(const fs::path& root, const Manifest& manifest)
{
    const auto base = readVersion(baseVersion(root));
    const auto target = readVersion(manifest.version);
    require(target[0] == base[0] && target > base, "release incompatible with this installation");
}

std::vector<UpdateFile> readFileList(const fs::path& task, const Manifest& manifest, std::string& inventory)
{
    const auto raw = readSmall(task / L"files.txt", manifest.fileList.bytes);
    require(raw.size() == manifest.fileList.bytes && digestOf(raw) == manifest.fileList.sha256,
            "untrusted file list");
    std::istringstream lines(raw);
    std::vector<UpdateFile> result;
    Files names{kIndex};
    std::uint64_t remaining = kMaxExtractedBytes;
    inventory.clear();
    for (std::string line; std::getline(lines, line);) {
        std::istringstream row(line);
        std::string packedSize, packedHash, size, hash, name;
        row >> packedSize >> packedHash >> size >> hash;
        require(row.get() == ' ' && row.get() == ' ' && std::getline(row, name)
                    && isDigest(hash) && isDigest(packedHash), "invalid update file record");
        UpdateFile file{archivePath(name), {readSize(size), hash}, {readSize(packedSize), packedHash}};
        require(names.size() < 25000 && names.insert(file.name).second
                    && file.contents.bytes <= remaining && file.archive.bytes > 0
                    && file.archive.bytes <= kMaxPackageBytes, "invalid update file limits or duplicate");
        remaining -= file.contents.bytes;
        inventory += hash + "  " + name + "\n";
        result.push_back(std::move(file));
    }
    require(digestOf(inventory) == manifest.indexHash, "file list and full release disagree");
    return result;
}

bool canReuse(const fs::path& source, const UpdateFile& file)
{
    const auto original = source / file.name;
    try {
        if (!pathExists(original) || fs::file_size(original) != file.contents.bytes) {
            return false;
        }
        checkAncestors(original);
        std::unique_ptr<FILE, decltype(&fclose)> input(_wfsopen(original.c_str(), L"rb", _SH_DENYWR), fclose);
        if (!input) {
            return false;
        }
        checkPackage(input.get(), file.contents);
        return true;
    } catch (const std::exception&) {
        // A missing, locked or modified local file is replaced from the signed release.
        return false;
    }
}

// Check every file again after assembly, including the locally reused files.
void verifyTree(const fs::path& directory, const Manifest& manifest, const fs::path& reuseFrom)
{
    checkAncestors(directory);
    const auto index = readSmall(directory / kIndex, 8 * 1024 * 1024);
    require(digestOf(index) == manifest.indexHash, "untrusted file index");
    Files expected{kIndex};
    std::istringstream lines(index);
    std::uint64_t remaining = kMaxExtractedBytes;
    for (std::string line; std::getline(lines, line);) {
        const auto hash = line.substr(0, 64);
        require(isDigest(hash) && line.substr(64, 2) == "  ", "invalid file index");
        const auto name = archivePath(line.substr(66));
        require(expected.size() < 25000 && expected.insert(name).second, "duplicate file");
        const auto file = directory / name;
        if (!pathExists(file) && !reuseFrom.empty()) {
            const auto original = reuseFrom / name;
            checkAncestors(original);
            require(fs::file_size(original) <= remaining, "oversize base file");
            fs::create_directories(file.parent_path());
            fs::copy_file(original, file);
        }
        const auto size = fs::file_size(file);
        require(size <= remaining, "release exceeds size limit");
        remaining -= size;
        std::unique_ptr<FILE, decltype(&fclose)> input(_wfsopen(file.c_str(), L"rb", _SH_DENYWR), fclose);
        require(input != nullptr, "missing release file");
        checkPackage(input.get(), {size, hash});
    }
    require(expected.contains(L"app/MiaCode.exe") && expected.contains(kVersion)
                && expected.contains(L"app/.miacode-release-key")
                && baseVersion(directory) == manifest.version
                && readSmall(directory / L"app/.miacode-release-key", 8192) == MIACODE_WINDOWS_UPDATE_PUBLIC_KEY,
            "release identity mismatch");
    for (const auto& item : fs::recursive_directory_iterator(directory)) {
        const auto flags = attributes(item.path());
        if ((flags & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            continue;
        }
        const auto name = item.path().lexically_relative(directory);
        require(expected.contains(name) || name == kConfirmed || name == kTrial,
                "unexpected file in cached revision");
    }
}

fs::path stagingRoot()
{
    PWSTR raw = nullptr;
    require(SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &raw)),
            "cannot find local application data");
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> guard(raw, CoTaskMemFree);
    return fs::path(raw) / L"MiaCode" / L"updates" / L"v2";
}

void checkTask(const fs::path& task)
{
    require(!isElevated(), "updates require a non-elevated session");
    checkAncestors(task);
    require(task.filename().wstring().starts_with(L"task-")
                && fs::equivalent(task.parent_path(), stagingRoot()), "invalid update task location");
}

fs::path cachePath(const fs::path& root)
{
    const std::wstring normalized = fs::canonical(root).native();
    std::string identity(reinterpret_cast<const char*>(normalized.data()), normalized.size() * sizeof(wchar_t));
    identity += baseVersion(root);
    identity += MIACODE_WINDOWS_UPDATE_PUBLIC_KEY;
    return stagingRoot() / digestOf(identity).substr(0, 24);
}

struct Revision {
    fs::path directory;
    Version version;
    Manifest manifest;
};

std::vector<Revision> confirmed(const fs::path& root, const fs::path& cache)
{
    std::vector<Revision> entries;
    if (!pathExists(cache)) {
        return entries;
    }
    checkAncestors(cache);
    for (const auto& entry : fs::directory_iterator(cache)) {
        try {
            if (!entry.path().filename().wstring().starts_with(L"rev-")
                || !pathExists(entry.path()) || !pathExists(entry.path() / kConfirmed)) {
                continue;
            }
            auto manifest = readManifest(entry.path() / kConfirmed);
            checkTarget(root, manifest);
            entries.push_back({entry.path(), readVersion(manifest.version), std::move(manifest)});
        } catch (const std::exception&) {
            SetEnvironmentVariableW(L"MIACODE_UPDATE_RECOVERED", L"1");
        }
    }
    std::sort(entries.begin(), entries.end(), [](const Revision& a, const Revision& b) {
        return a.version > b.version;
    });
    return entries;
}

void checkSource(const fs::path& root, const fs::path& source)
{
    checkAncestors(source);
    if (fs::equivalent(source, root)) {
        return;
    }
    for (const auto& entry : confirmed(root, cachePath(root))) {
        if (fs::equivalent(source, entry.directory)) {
            return;
        }
    }
    throw std::runtime_error("source is not a confirmed version of this installation");
}

Handle launch(const fs::path& executable, std::wstring command, bool inherit = false)
{
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    require(CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, inherit,
                           0, nullptr, nullptr, &startup, &process), "failed to start MiaCode");
    CloseHandle(process.hThread);
    return Handle(process.hProcess);
}

void setRevisionEnvironment(const fs::path& root, const fs::path& cache)
{
    // The editor keeps a few portable overrides next to its executable.
    // Seed them once and keep user edits outside the verified program tree.
    const auto state = cache / L"state";
    if (fs::create_directory(state)) {
        for (const auto* name : {L"shortcuts.json", L".miacode_graphics.json"}) {
            const auto source = root / L"app" / name;
            if (pathExists(source)) {
                fs::copy_file(source, state / name);
            }
        }
    }
    checkAncestors(state);
    require(SetEnvironmentVariableW(L"MIACODE_UPDATE_ORIGIN", root.c_str())
                && SetEnvironmentVariableW(L"MIACODE_UPDATE_STATE", state.c_str()),
            "cannot set the update environment");
}

std::optional<int> launchInstalled(const fs::path& root)
{
    try {
        if (!MIACODE_WINDOWS_UPDATE_PUBLIC_KEY[0] || isElevated() || !pathExists(root / kVersion)) {
            return {};
        }
        const auto cache = cachePath(root);
        for (const auto& entry : confirmed(root, cache)) {
            try {
                // Hold the marker open while the program uses this tree.
                const Handle lease = validHandle(CreateFileW((entry.directory / kConfirmed).c_str(),
                    GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
                require(lease != nullptr, "revision is no longer available");
                verifyTree(entry.directory, entry.manifest);
                setRevisionEnvironment(root, cache);
                const auto child = launch(entry.directory / L"app/MiaCode.exe", GetCommandLineW(), true);
                WaitForSingleObject(child.get(), INFINITE);
                DWORD result = 1;
                GetExitCodeProcess(child.get(), &result);
                return static_cast<int>(result);
            } catch (const std::exception& error) {
                OutputDebugStringA(error.what());
                SetEnvironmentVariableW(L"MIACODE_UPDATE_RECOVERED", L"1");
            }
        }
    } catch (const std::exception& error) {
        OutputDebugStringA(error.what());
    }
    SetEnvironmentVariableW(L"MIACODE_UPDATE_ORIGIN", nullptr);
    SetEnvironmentVariableW(L"MIACODE_UPDATE_STATE", nullptr);
    // The portable base always remains available, even offline.
    return {};
}

void pruneHistory(const std::vector<Revision>& history)
{
    // Keep the last working release in addition to the newly confirmed one.
    bool keptPrevious = false;
    for (const auto& entry : history) {
        try {
            verifyTree(entry.directory, entry.manifest);
            if (!keptPrevious) {
                keptPrevious = true;
                continue;
            }
            // A launcher in another session may still be using this revision.
            const auto exe = entry.directory / L"app/MiaCode.exe";
            Handle exclusive = validHandle(CreateFileW(exe.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
            if (exclusive && DeleteFileW((entry.directory / kConfirmed).c_str())) {
                exclusive.reset();
                fs::remove_all(entry.directory);
            }
        } catch (const std::exception& error) {
            OutputDebugStringA(error.what());
        }
    }
}

void tryRevision(const fs::path& root, const fs::path& task)
{
    const auto manifest = readManifest(task / kManifest);
    checkTarget(root, manifest);
    const auto cache = cachePath(root);
    fs::create_directories(cache);
    checkAncestors(cache);
    const Handle lock = validHandle(CreateFileW((cache / L"install.lock").c_str(), GENERIC_WRITE, 0,
        nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    require(lock != nullptr, "another update is in progress");
    const auto history = confirmed(root, cache);
    const auto targetVersion = readVersion(manifest.version);
    for (const auto& previous : history) {
        if (previous.version < targetVersion) {
            break;
        }
        try {
            verifyTree(previous.directory, previous.manifest);
        } catch (const std::exception&) {
            continue;
        }
        throw std::runtime_error("a newer or equal revision is already installed");
    }

    GUID guid{};
    wchar_t token[40]{};
    require(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(guid, token, 40), "cannot allocate revision ID");
    const auto directory = cache / (std::wstring(L"rev-") + std::wstring(token + 1, 13));
    const auto eventName = std::wstring(L"Local\\MiaCodeReady-") + token;
    const Handle ready(CreateEventW(nullptr, TRUE, FALSE, eventName.c_str()));
    require(ready && GetLastError() != ERROR_ALREADY_EXISTS, "cannot create readiness event");

    const auto staged = task / kStaged;
    require(!pathExists(staged / kConfirmed) && !pathExists(staged / kTrial), "unexpected revision marker");
    verifyTree(staged, manifest);
    const auto trial = staged / kTrial;
    std::ofstream descriptor(trial, std::ios::binary);
    descriptor << manifest.raw;
    descriptor.close();
    require(descriptor.good(), "cannot save trial descriptor");
    // Newly extracted executables can be locked briefly by a virus scanner.
    for (int attempt = 0; !MoveFileW(staged.c_str(), directory.c_str()); ++attempt) {
        const DWORD error = GetLastError();
        require(attempt < 20 && (error == ERROR_ACCESS_DENIED || error == ERROR_SHARING_VIOLATION),
                "cannot move the staged release to its version directory");
        Sleep(100);
    }
    setRevisionEnvironment(root, cache);
    SetEnvironmentVariableW(L"MIACODE_UPDATE_RECOVERED", nullptr);
    SetEnvironmentVariableW(L"MIACODE_UPDATE_READY", eventName.c_str());
    SetEnvironmentVariableW(L"MIACODE_UPDATE_VERSION", fs::path(manifest.version).c_str());
    const auto app = directory / L"app/MiaCode.exe";
    const auto process = launch(app, quote(root / L"MiaCode.exe"));
    HANDLE events[] = {process.get(), ready.get()};
    // A hung editor must not hold the installation lock indefinitely.
    // Leave an unresponsive trial unconfirmed and do not kill user work.
    const DWORD result = WaitForMultipleObjects(2, events, FALSE, 120000);
    if (result == WAIT_OBJECT_0) {
        // The process exited before the first rendered frame.
        std::error_code ignored;
        fs::remove_all(directory, ignored);
        throw std::runtime_error("trial release failed to start");
    }
    // Never launch a second editor on top of a running trial.
    if (result == WAIT_OBJECT_0 + 1 && MoveFileExW((directory / kTrial).c_str(),
            (directory / kConfirmed).c_str(), MOVEFILE_WRITE_THROUGH)) {
        pruneHistory(history);
    } else {
        MessageBoxW(nullptr, L"Could not confirm this version. The previous version will be used next time.\n"
                             L"无法确认新版，下次启动将使用上一版本。", L"MiaCode", MB_ICONWARNING);
    }
}

void install(const fs::path& root, const fs::path& task, unsigned long pid)
{
    if (pid != 0) {
        const Handle parent(OpenProcess(SYNCHRONIZE, FALSE, pid));
        if (parent) {
            require(WaitForSingleObject(parent.get(), 120000) == WAIT_OBJECT_0, "MiaCode has not exited");
        }
    }
    try {
        tryRevision(root, task);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Windows update rolled back: %s (Win32 %lu)\n", error.what(), GetLastError());
        OutputDebugStringA(error.what());
        SetEnvironmentVariableW(L"MIACODE_UPDATE_ORIGIN", nullptr);
        SetEnvironmentVariableW(L"MIACODE_UPDATE_STATE", nullptr);
        SetEnvironmentVariableW(L"MIACODE_UPDATE_READY", nullptr);
        SetEnvironmentVariableW(L"MIACODE_UPDATE_VERSION", nullptr);
        SetEnvironmentVariableW(L"MIACODE_UPDATE_RECOVERED", L"1");
        launch(root / L"MiaCode.exe", quote(root / L"MiaCode.exe"));
    }
    DeleteFileW((task / kArchive).c_str());
    DeleteFileW((task / kManifest).c_str());
    RemoveDirectoryW(task.c_str());
}

} // namespace miacode::revisions

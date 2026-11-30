#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <aclapi.h>
#include <bcrypt.h>
#include <sddl.h>
#include <share.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <wincrypt.h>

#include <miniz.h>

#include <array>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace fs = std::filesystem;
constexpr auto kTransaction = L".MiaCode-update";
constexpr auto kInventory = L"app/.miacode-release-files";
constexpr auto kVersion = L"app/.miacode-release-version";
constexpr auto kArchive = L"package.zip";
constexpr auto kManifest = L"manifest.txt";
constexpr int kPermissionDenied = 5;
constexpr int kFailure = 1;
constexpr int kRecoveryRequired = 2;
constexpr std::uint64_t kMaxPackageBytes = 2ULL * 1024 * 1024 * 1024;
constexpr std::uint64_t kMaxExtractedBytes = 4ULL * 1024 * 1024 * 1024;
constexpr auto kProtectedTransaction = L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;GRGX;;;BU)";
// The launcher is installed last so it can detect and recover an interrupted update.
constexpr std::array kComponents{
    L"app", L"assets", L"licenses", L"Start_MiaCode_Debug.bat",
    L"LICENSE", L"THIRD_PARTY_NOTICES.md", L"MiaCode.exe"
};

struct HandleCloser {
    void operator()(HANDLE handle) const { CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, HandleCloser>;
using Version = std::array<int, 3>;
using SecurityDescriptor = std::unique_ptr<void, decltype(&LocalFree)>;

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

fs::path ownExecutable()
{
    std::wstring name(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size()));
    require(length > 0 && length < name.size(), "cannot identify updater executable");
    name.resize(length);
    return fs::path(name);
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

SecurityDescriptor protectedTransactionDescriptor()
{
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    require(ConvertStringSecurityDescriptorToSecurityDescriptorW(
                kProtectedTransaction, SDDL_REVISION_1, &descriptor, nullptr),
            "cannot protect elevated update staging");
    return SecurityDescriptor(descriptor, LocalFree);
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

void checkProtectedTransaction(const fs::path& transaction)
{
    const auto expected = protectedTransactionDescriptor();
    PSID expectedOwner = nullptr;
    PACL expectedAcl = nullptr;
    BOOL defaulted = FALSE;
    BOOL present = FALSE;
    require(GetSecurityDescriptorOwner(expected.get(), &expectedOwner, &defaulted)
                && GetSecurityDescriptorDacl(expected.get(), &present, &expectedAcl, &defaulted),
            "cannot inspect expected update permissions");
    PSID owner = nullptr;
    PACL acl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    const auto status = GetNamedSecurityInfoW(transaction.c_str(), SE_FILE_OBJECT,
        OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner, nullptr, &acl, nullptr, &descriptor);
    const SecurityDescriptor guard(descriptor, LocalFree);
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    require(status == ERROR_SUCCESS && owner && acl && EqualSid(owner, expectedOwner)
                && GetSecurityDescriptorControl(descriptor, &control, &revision) && (control & SE_DACL_PROTECTED)
                && acl->AclSize == expectedAcl->AclSize && std::memcmp(acl, expectedAcl, acl->AclSize) == 0,
            "elevated recovery requires an administrator-owned transaction");
}

Version readVersion(std::string_view source)
{
    Version result{};
    for (size_t index = 0; index < result.size(); ++index) {
        const size_t delimiter = source.find('.');
        require((index + 1 == result.size()) == (delimiter == source.npos), "invalid release version");
        const auto part = source.substr(0, delimiter);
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

    void add(void* data, ULONG size)
    {
        require(BCryptHashData(hash_, static_cast<PUCHAR>(data), size, 0) == 0, "cannot hash update");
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

struct Manifest {
    Version version;
    std::uint64_t bytes = 0;
    std::string sha256;
};

Manifest readManifest(const fs::path& path)
{
    std::ifstream input(path, std::ios::binary);
    std::string raw(8193, '\0');
    input.read(raw.data(), static_cast<std::streamsize>(raw.size()));
    require(input.eof() && input.gcount() < 8193, "invalid update manifest size");
    raw.resize(static_cast<size_t>(input.gcount()));
    std::istringstream lines(raw);
    std::string header, platform, version, bytes, sha256, url, signature;
    require(static_cast<bool>(std::getline(lines, header) && std::getline(lines, platform)
                && std::getline(lines, version) && std::getline(lines, bytes) && std::getline(lines, sha256)
                && std::getline(lines, url) && std::getline(lines, signature))
                && raw.back() == '\n' && lines.peek() == std::char_traits<char>::eof(),
            "invalid update manifest layout");
    require(header == "MiaCode Windows full update v1", "unsupported update manifest");
#if defined(_M_ARM64) || defined(__aarch64__)
    require(platform == "windows-arm64", "update is for a different architecture");
#elif defined(_M_X64) || defined(__x86_64__)
    require(platform == "windows-x64", "update is for a different architecture");
#else
    throw std::runtime_error("unsupported Windows architecture");
#endif
    verifySignature(raw.substr(0, raw.size() - signature.size() - 1), signature);
    Manifest manifest{readVersion(version), 0, sha256};
    const auto [end, error] = std::from_chars(bytes.data(), bytes.data() + bytes.size(), manifest.bytes);
    require(error == std::errc() && end == bytes.data() + bytes.size()
                && manifest.bytes > 0 && manifest.bytes <= kMaxPackageBytes
                && sha256.size() == 64 && sha256.find_first_not_of("0123456789abcdef") == sha256.npos,
            "invalid update contents");
    return manifest;
}

using File = std::unique_ptr<FILE, decltype(&fclose)>;

File verifiedArchive(const fs::path& path, const Manifest& manifest)
{
    // Deny writes and deletion while hashing and reading the same open archive.
    File input(_wfsopen(path.c_str(), L"rb", _SH_DENYWR), fclose);
    require(input != nullptr, "cannot read update archive");
    Sha256 hash;
    std::array<unsigned char, 64 * 1024> buffer{};
    std::uint64_t bytes = 0;
    while (const size_t count = fread(buffer.data(), 1, buffer.size(), input.get())) {
        bytes += count;
        require(bytes <= manifest.bytes, "update archive exceeds signed size");
        hash.add(buffer.data(), static_cast<ULONG>(count));
    }
    require(!ferror(input.get()) && bytes == manifest.bytes, "update archive is incomplete");
    constexpr char hex[] = "0123456789abcdef";
    std::string digest;
    for (const auto byte : hash.finish()) {
        digest += hex[byte >> 4];
        digest += hex[byte & 15];
    }
    require(digest == manifest.sha256 && _fseeki64(input.get(), 0, SEEK_SET) == 0,
            "update archive checksum is invalid");
    return input;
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
        for (const auto* component : kComponents) {
            if (root == component && !isManagedDirectory(root)) {
                return path;
            }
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

size_t writeArchiveEntry(void* opaque, mz_uint64, const void* data, size_t size)
{
    return opaque ? fwrite(data, 1, size, static_cast<FILE*>(opaque)) : size;
}

Files unpack(const fs::path& archive, const Manifest& manifest, const fs::path& destination = {})
{
    const auto input = verifiedArchive(archive, manifest);
    mz_zip_archive zip{};
    require(mz_zip_reader_init_cfile(&zip, input.get(), 0, 0), "cannot open full update ZIP");
    const auto endReader = [](mz_zip_archive* reader) { mz_zip_reader_end(reader); };
    const std::unique_ptr<mz_zip_archive, decltype(endReader)> reader(&zip, endReader);
    const auto count = mz_zip_reader_get_num_files(&zip);
    require(count <= 25000, "update contains too many files");
    std::uint64_t extractedBytes = 0;
    Files files;
    for (mz_uint index = 0; index < count; ++index) {
        mz_zip_archive_file_stat info{};
        require(mz_zip_reader_file_stat(&zip, index, &info) && !info.m_is_directory
                    && (info.m_external_attr & 0xf0000000) != 0xa0000000
                    && info.m_uncomp_size <= kMaxExtractedBytes - extractedBytes,
                "invalid file in update archive");
        extractedBytes += info.m_uncomp_size;
        const auto nameSize = mz_zip_reader_get_filename(&zip, index, nullptr, 0);
        require(nameSize > 1 && nameSize <= 4096, "invalid update filename length");
        std::string name(nameSize, '\0');
        require(mz_zip_reader_get_filename(&zip, index, name.data(), nameSize) == nameSize,
                "could not read update filename");
        name.pop_back();
        const auto relative = archivePath(name);
        require(files.insert(relative).second, "duplicate update filename");
        File output(nullptr, fclose);
        if (!destination.empty()) {
            const auto target = destination / relative;
            fs::create_directories(target.parent_path());
            output.reset(_wfopen(target.c_str(), L"wbx"));
            require(output != nullptr, "cannot create staged update file");
        }
        require(mz_zip_reader_extract_to_callback(&zip, index, writeArchiveEntry, output.get(), 0),
                "cannot extract or verify update file");
        if (output) {
            require(fclose(output.release()) == 0, "cannot flush staged update file");
        }
    }
    require(files.contains(L"MiaCode.exe") && files.contains(L"app/MiaCode.exe")
                && files.contains(kInventory) && files.contains(kVersion),
            "update is missing the MiaCode program or its file list");
    return files;
}

Version installedVersion(const fs::path& root)
{
    require(pathExists(root / L"app") && pathExists(root / kVersion), "installation version is missing");
    std::ifstream input(root / kVersion, std::ios::binary);
    std::string version;
    require(static_cast<bool>(std::getline(input, version)) && version.size() <= 40,
            "cannot read installation version");
    return readVersion(version);
}

void preserveLocalFiles(const fs::path& root, const fs::path& staged, const Files& release)
{
    require(pathExists(root / kInventory), "installation file list is missing");
    std::ifstream inventory(root / kInventory, std::ios::binary);
    require(inventory.is_open(), "cannot read installation file list");
    Files previousRelease;
    for (std::string entry; std::getline(inventory, entry);) {
        previousRelease.insert(archivePath(entry));
    }
    require(inventory.eof() && previousRelease.contains(L"app/MiaCode.exe"),
            "invalid installation file list");
    for (const auto& name : {L"app", L"assets", L"licenses"}) {
        if (!pathExists(root / name)) {
            continue;
        }
        for (const auto& entry : fs::recursive_directory_iterator(root / name)) {
            const auto value = attributes(entry.path());
            const auto relative = entry.path().lexically_relative(root);
            if (value & FILE_ATTRIBUTE_DIRECTORY) {
                if (fs::is_empty(entry.path())) {
                    fs::create_directories(staged / relative);
                }
                continue;
            }
            if (previousRelease.contains(relative)) {
                continue;
            }
            require(!release.contains(relative), "a local file occupies a new release path");
            fs::create_directories((staged / relative).parent_path());
            fs::copy_file(entry.path(), staged / relative);
        }
    }
}

void move(const fs::path& source, const fs::path& target)
{
    require(MoveFileExW(source.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH), "cannot move an update file");
}

void markPending(const fs::path& transaction)
{
    const auto marker = validHandle(CreateFileW((transaction / L"pending").c_str(), GENERIC_WRITE,
        FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr));
    require(marker != nullptr && FlushFileBuffers(marker.get()), "cannot record pending update");
}

void rollback(const fs::path& root, const fs::path& transaction)
{
    const auto staged = transaction / L"staged";
    const auto previous = transaction / L"previous";
    for (auto it = kComponents.rbegin(); it != kComponents.rend(); ++it) {
        const auto source = staged / *it;
        const auto target = root / *it;
        const auto old = previous / *it;
        if (pathExists(old)) {
            if (pathExists(target)) {
                move(target, source);
            }
            move(old, target);
        } else if (!pathExists(source) && pathExists(target)) {
            // A previous pass may already have restored the original. Only
            // remove targets that were absent when the transaction began.
            if (pathExists(transaction / (std::wstring(L"absent-") + *it))) {
                move(target, source);
            }
        }
    }
    require(DeleteFileW((transaction / L"pending").c_str()), "cannot clear recovered update marker");
}

void cleanTransaction(const fs::path& transaction)
{
    // Never descend through reparse points when cleaning a previous version.
    for (const auto& entry : fs::recursive_directory_iterator(transaction)) {
        attributes(entry.path());
    }
    fs::remove_all(transaction);
}

Handle lockTransaction(const fs::path& transaction)
{
    return validHandle(CreateFileW((transaction / L"lock").c_str(), GENERIC_WRITE, 0, nullptr,
        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
}

void waitForInstallationProcesses(const fs::path& root, DWORD origin)
{
    if (origin != 0) {
        const Handle parent(OpenProcess(SYNCHRONIZE, FALSE, origin));
        if (parent) {
            require(WaitForSingleObject(parent.get(), 120000) == WAIT_OBJECT_0, "MiaCode is still closing");
        } else {
            require(GetLastError() == ERROR_INVALID_PARAMETER, "cannot wait for MiaCode");
        }
    }
    const auto snapshot = validHandle(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    require(snapshot != nullptr, "cannot enumerate MiaCode processes");
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    require(Process32FirstW(snapshot.get(), &entry), "cannot read process snapshot");
    const auto launcher = (root / L"MiaCode.exe").make_preferred().wstring();
    const auto application = (root / L"app/MiaCode.exe").make_preferred().wstring();
    do {
        if (_wcsicmp(entry.szExeFile, L"MiaCode.exe") != 0) {
            continue;
        }
        const Handle process(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
            FALSE, entry.th32ProcessID));
        if (!process) {
            continue;
        }
        std::array<wchar_t, 32768> name{};
        DWORD size = static_cast<DWORD>(name.size());
        if (QueryFullProcessImageNameW(process.get(), 0, name.data(), &size)
            && (_wcsicmp(name.data(), launcher.c_str()) == 0
                || _wcsicmp(name.data(), application.c_str()) == 0)) {
            require(WaitForSingleObject(process.get(), 10000) == WAIT_OBJECT_0,
                    "another instance of MiaCode is still running");
        }
    } while (Process32NextW(snapshot.get(), &entry));
}

int apply(const fs::path& root, const fs::path& task)
{
    checkAncestors(root);
    const auto manifest = readManifest(task / kManifest);
    const auto transaction = root / kTransaction;
    const auto descriptor = isElevated() ? protectedTransactionDescriptor() : SecurityDescriptor(nullptr, LocalFree);
    SECURITY_ATTRIBUTES security{sizeof(security), descriptor.get(), FALSE};
    if (!CreateDirectoryW(transaction.c_str(), descriptor ? &security : nullptr)) {
        if (GetLastError() == ERROR_ACCESS_DENIED) {
            return kPermissionDenied;
        }
        throw std::runtime_error("an update is already pending in this directory");
    }
    auto lock = lockTransaction(transaction);
    require(lock != nullptr, "cannot lock installation for update");
    bool pending = false;
    try {
        const auto currentVersion = installedVersion(root);
        require(manifest.version > currentVersion && manifest.version.front() == currentVersion.front(),
                "update version is not newer");
        const auto staged = transaction / L"staged";
        const auto previous = transaction / L"previous";
        fs::create_directory(staged);
        fs::create_directory(previous);
        const auto files = unpack(task / kArchive, manifest, staged);
        require(installedVersion(staged) == manifest.version, "archive and signed versions differ");
        waitForInstallationProcesses(root, 0);
        preserveLocalFiles(root, staged, files);
        for (const auto* component : kComponents) {
            if (!pathExists(root / component)) {
                const auto missing = transaction / (std::wstring(L"absent-") + component);
                require(static_cast<bool>(std::ofstream(missing, std::ios::binary)), "cannot record update target");
            }
        }
        markPending(transaction);
        pending = true;
        waitForInstallationProcesses(root, 0);
        for (const auto* component : kComponents) {
            const auto target = root / component;
            const auto source = staged / component;
            const auto backup = previous / component;
            if (std::wstring_view(component) == L"MiaCode.exe") {
                require(ReplaceFileW(target.c_str(), source.c_str(), backup.c_str(), 0, nullptr, nullptr),
                        "cannot replace MiaCode launcher");
                continue;
            }
            if (pathExists(target)) {
                move(target, backup);
            }
            if (pathExists(source)) {
                move(source, target);
            }
        }
        require(DeleteFileW((transaction / L"pending").c_str()), "cannot commit update");
        pending = false;
    } catch (...) {
        if (pending) {
            try {
                rollback(root, transaction);
            } catch (...) {
                return kRecoveryRequired;
            }
        }
        lock.reset();
        cleanTransaction(transaction);
        throw;
    }
    lock.reset();
    // The installed version is committed even if an external process delays cleanup.
    try {
        cleanTransaction(transaction);
    } catch (...) {
        return 0;
    }
    return 0;
}

int recover(const fs::path& root)
{
    checkAncestors(root);
    const auto transaction = root / kTransaction;
    if (!pathExists(transaction)) {
        return 0;
    }
    if (isElevated()) {
        checkProtectedTransaction(transaction);
    }
    auto lock = lockTransaction(transaction);
    if (!lock) {
        return GetLastError() == ERROR_ACCESS_DENIED ? kPermissionDenied : kRecoveryRequired;
    }
    for (const auto& entry : fs::recursive_directory_iterator(transaction)) {
        attributes(entry.path());
    }
    if (pathExists(transaction / L"pending")) {
        rollback(root, transaction);
    }
    lock.reset();
    cleanTransaction(transaction);
    return 0;
}

int runElevated(const fs::path& program, const std::wstring& arguments)
{
    const auto executable = validHandle(CreateFileW(program.c_str(), GENERIC_READ, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    require(executable && GetFileInformationByHandle(executable.get(), &info)
                && (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0,
            "cannot lock updater executable before elevation");
    SHELLEXECUTEINFOW request{};
    request.cbSize = sizeof(request);
    request.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    request.lpVerb = L"runas";
    request.lpFile = program.c_str();
    request.lpParameters = arguments.c_str();
    request.nShow = SW_HIDE;
    if (!ShellExecuteExW(&request)) {
        return GetLastError() == ERROR_CANCELLED ? ERROR_CANCELLED : kFailure;
    }
    const Handle process(request.hProcess);
    DWORD result = kFailure;
    if (process && WaitForSingleObject(process.get(), INFINITE) == WAIT_OBJECT_0) {
        GetExitCodeProcess(process.get(), &result);
    }
    return static_cast<int>(result);
}

int applyWithElevation(const fs::path& program, const fs::path& task)
{
    // An administrator who supplies credentials may have a different user
    // profile. Give that process a copy outside the original user's temp tree.
    PWSTR dataPath = nullptr;
    require(SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramData, 0, nullptr, &dataPath)),
            "cannot find shared update staging");
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> data(dataPath, CoTaskMemFree);
    const fs::path sharedRoot(data.get());
    checkAncestors(sharedRoot);
    GUID id{};
    std::array<wchar_t, 40> suffix{};
    require(SUCCEEDED(CoCreateGuid(&id))
                && StringFromGUID2(id, suffix.data(), static_cast<int>(suffix.size())) > 0,
            "cannot name shared update staging");
    const auto sharedTask = sharedRoot / (std::wstring(L"MiaCode-update-") + suffix.data());
    require(CreateDirectoryW(sharedTask.c_str(), nullptr), "cannot create shared update staging");
    const auto removeTask = [&sharedTask]() {
        DeleteFileW((sharedTask / kArchive).c_str());
        DeleteFileW((sharedTask / kManifest).c_str());
        RemoveDirectoryW(sharedTask.c_str());
    };
    try {
        for (const auto* name : {kManifest, kArchive}) {
            std::ifstream input(task / name, std::ios::binary);
            std::ofstream output(sharedTask / name, std::ios::binary);
            require(input.is_open() && output.is_open(), "cannot open shared update files");
            output << input.rdbuf();
            output.close();
            require(static_cast<bool>(output) && !input.bad(), "cannot save shared update files");
        }
        const int result = runElevated(program, L"--apply-elevated " + quote(sharedTask));
        removeTask();
        return result;
    } catch (...) {
        removeTask();
        throw;
    }
}

void restart(const fs::path& root)
{
    const auto launcher = root / L"MiaCode.exe";
    std::wstring command = quote(launcher);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION result{};
    require(CreateProcessW(launcher.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr,
                           root.c_str(), &startup, &result), "could not restart MiaCode");
    CloseHandle(result.hThread);
    CloseHandle(result.hProcess);
}

void showFailure(int result)
{
    const wchar_t* message = L"MiaCode could not be updated. The previous version was preserved.\n"
                             L"MiaCode 更新失败，已保留旧版本。";
    if (result == ERROR_CANCELLED) {
        message = L"The update was cancelled. MiaCode will reopen.\n已取消更新，MiaCode 将重新打开。";
    } else if (result == kRecoveryRequired) {
        message = L"The update was interrupted. Reopen MiaCode to recover the previous version.\n"
                  L"更新中断。重新打开 MiaCode 以恢复旧版本。";
    }
    MessageBoxW(nullptr, message, L"MiaCode", MB_OK | MB_ICONWARNING);
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    int count = 0;
    auto** args = CommandLineToArgvW(GetCommandLineW(), &count);
    const std::unique_ptr<void, decltype(&LocalFree)> arguments(args, LocalFree);
    const std::wstring_view mode = args && count > 1 ? args[1] : L"";
    if (mode.empty()) {
        return 0;
    }
    try {
        const auto self = ownExecutable();
        const auto root = self.parent_path();
        if (mode == L"--recover" || mode == L"--recover-elevated") {
            const int result = recover(root);
            if (result == kPermissionDenied && mode == L"--recover") {
                return runElevated(self, L"--recover-elevated");
            }
            return result;
        }
        require(count >= 3, "missing update directory");
        const fs::path task(args[2]);
        if (mode == L"--verify-manifest" && count == 3) {
            readManifest(task / kManifest);
            return 0;
        }
        if (mode == L"--verify-package" && count == 3) {
            unpack(task / kArchive, readManifest(task / kManifest));
            return 0;
        }
        if (mode == L"--apply-elevated" && count == 3) {
            return apply(root, task);
        }
        if (mode == L"--install" && count == 4) {
            // This coordinator stays at the original user's privilege level.
            int result = kFailure;
            try {
                waitForInstallationProcesses(root, std::stoul(args[3]));
                if (pathExists(root / kTransaction)) {
                    const int recovery = recover(root);
                    require(recovery == 0, "the previous update requires recovery");
                }
                result = apply(root, task);
                if (result == kPermissionDenied) {
                    result = applyWithElevation(self, task);
                }
                if (result != 0 && pathExists(root / kTransaction / L"pending")) {
                    result = kRecoveryRequired;
                }
            } catch (const std::exception& error) {
                OutputDebugStringA(error.what());
                result = pathExists(root / kTransaction / L"pending") ? kRecoveryRequired : kFailure;
            }
            // The task folder is private to the client. Delete only our known inputs.
            DeleteFileW((task / kArchive).c_str());
            DeleteFileW((task / kManifest).c_str());
            RemoveDirectoryW(task.c_str());
            if (result != 0) {
                showFailure(result);
            }
            if (result != kRecoveryRequired) {
                restart(root);
            }
            return result;
        }
    } catch (const std::exception& error) {
        OutputDebugStringA(error.what());
        if (mode == L"--install") {
            showFailure(kFailure);
        }
    }
    return kFailure;
}

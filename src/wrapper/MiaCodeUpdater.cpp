#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <share.h>

#include <miniz.h>

#include "wrapper/WindowsRevisions.h"

#include <cstdio>
#include <fstream>
#include <memory>
#include <set>
#include <stdexcept>

namespace {

using namespace miacode::revisions;
using File = std::unique_ptr<FILE, decltype(&fclose)>;

fs::path ownExecutable()
{
    std::wstring name(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size()));
    require(length > 0 && length < name.size(), "cannot identify updater executable");
    name.resize(length);
    return fs::path(name);
}

size_t writeArchiveEntry(void* opaque, mz_uint64, const void* data, size_t size)
{
    return fwrite(data, 1, size, static_cast<FILE*>(opaque));
}

void unpack(const fs::path& archive, const Package& package, const fs::path& destination,
            const UpdateFile* single = nullptr)
{
    File input(_wfsopen(archive.c_str(), L"rb", _SH_DENYWR), fclose);
    require(input != nullptr, "cannot read update archive");
    checkPackage(input.get(), package);
    mz_zip_archive zip{};
    require(mz_zip_reader_init_cfile(&zip, input.get(), 0, 0), "cannot open update ZIP");
    const auto endReader = [](mz_zip_archive* reader) { mz_zip_reader_end(reader); };
    const std::unique_ptr<mz_zip_archive, decltype(endReader)> reader(&zip, endReader);
    const auto count = mz_zip_reader_get_num_files(&zip);
    require(count <= 25000 && (!single || count == 1), "invalid number of files in update");
    std::uint64_t extractedBytes = 0;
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
        require(!single || (name == "payload" && info.m_uncomp_size == single->contents.bytes),
                "invalid compressed file");
        const auto relative = single ? single->name : archivePath(name);
        const auto target = destination / relative;
        fs::create_directories(target.parent_path());
        File output(_wfopen(target.c_str(), L"wbx"), fclose);
        require(output != nullptr, "cannot create staged update file");
        require(mz_zip_reader_extract_to_callback(&zip, index, writeArchiveEntry, output.get(), 0),
                "cannot extract or verify update file");
        require(fclose(output.release()) == 0, "cannot flush staged update file");
    }
}

void planFiles(const fs::path& task, const fs::path& source, const Manifest& manifest)
{
    std::string inventory;
    const auto files = readFileList(task, manifest, inventory);
    std::set<std::string> requested;
    std::ofstream plan(task / L"plan.txt", std::ios::binary);
    std::uint64_t bytes = manifest.fileList.bytes;
    for (const auto& file : files) {
        if (!requested.contains(file.archive.sha256) && !canReuse(source, file)) {
            requested.insert(file.archive.sha256);
            bytes += file.archive.bytes;
            require(bytes < manifest.full.bytes, "full ZIP is smaller than the missing files");
            plan << file.archive.bytes << ' ' << file.archive.sha256 << '\n';
        }
    }
    plan.close();
    require(plan.good(), "cannot write file download plan");
}

void prepare(const fs::path& task, const Manifest& manifest, const fs::path& source = {})
{
    const auto staged = task / kStaged;
    require(fs::create_directory(staged), "cannot create staging directory");
    try {
        if (source.empty()) {
            unpack(task / kArchive, manifest.full, staged);
        } else {
            std::string inventory;
            const auto files = readFileList(task, manifest, inventory);
            fs::create_directory(staged / L"app");
            std::ofstream index(staged / kIndex, std::ios::binary);
            index << inventory;
            index.close();
            require(index.good(), "cannot write release inventory");
            for (const auto& file : files) {
                const auto object = task / (file.archive.sha256 + ".zip");
                if (fs::exists(object)) {
                    unpack(object, file.archive, staged, &file);
                }
            }
        }
        verifyTree(staged, manifest, source);
    } catch (...) {
        std::error_code ignored;
        fs::remove_all(staged, ignored);
        throw;
    }
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    int count = 0;
    auto** args = CommandLineToArgvW(GetCommandLineW(), &count);
    const std::unique_ptr<void, decltype(&LocalFree)> arguments(args, LocalFree);
    try {
        require(args && count >= 3, "missing update arguments");
        const std::wstring_view mode = args[1];
        const auto root = ownExecutable().parent_path();
        fs::path task(args[2]);
        task.make_preferred();
        checkTask(task);
        if (mode == L"--install" && count == 4) {
            install(root, task, std::stoul(args[3]));
            return 0;
        }
        const auto manifest = readManifest(task / kManifest);
        checkTarget(root, manifest);
        if (mode == L"--verify-manifest" && count == 3) {
            return manifest.fileList.bytes ? 11 : 0;
        }
        if ((mode == L"--plan-files" || mode == L"--prepare-files") && count == 4) {
            fs::path source(args[3]);
            source.make_preferred();
            checkSource(root, source);
            if (mode == L"--plan-files") {
                planFiles(task, source, manifest);
            } else {
                prepare(task, manifest, source);
            }
            return 0;
        }
        require(mode == L"--prepare" && count == 3, "unknown mode");
        prepare(task, manifest);
        return 0;
    } catch (const std::exception& error) {
        OutputDebugStringA(error.what());
        return 1;
    }
}

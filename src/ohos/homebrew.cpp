// SPDX-License-Identifier: GPL-3.0-or-later

#include <bit>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <memory>
#include <span>
#include <string_view>
#include <vector>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "common/lz4_compression.h"
#include "common/scope_exit.h"
#include "core/file_sys/program_metadata.h"
#include "core/file_sys/vfs/vfs_vector.h"
#include "core/loader/nso.h"
#include "ohos/homebrew.h"

namespace Eglantine {
namespace {

namespace fs = std::filesystem;
using Bytes = std::span<const u8>;
constexpr u64 Page = 0x1000;
constexpr u64 MaxFile = 64 * 1024 * 1024;
constexpr u64 MaxMemory = 128 * 1024 * 1024;
constexpr u64 MaxMetadata = 64 * 1024;

std::optional<Homebrew> Reject(const char* reason) {
    std::fprintf(stderr, "homebrew: %s\n", reason);
    return std::nullopt;
}

}

int HomebrewInput::OpenDirectory(const fs::path& path) {
    if (!path.is_absolute() || path.native().find('\0') != std::string::npos) {
        return -1;
    }
#ifdef O_PATH
    constexpr int flags = O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
#else
    constexpr int flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
#endif
    int current = open("/", flags);
    for (const auto& part : path.relative_path()) {
        if (current < 0) {
            return -1;
        }
        if (part.empty() || part == ".") {
            continue;
        }
        const int next = part == ".." ? -1 : openat(current, part.c_str(), flags);
        close(current);
        current = next;
    }
    return current;
}

namespace {

using HomebrewInput::OpenDirectory;

bool CheckDirectory(int fd, bool exefs) {
    const int copy = openat(fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (copy < 0) {
        return false;
    }
    auto* directory = fdopendir(copy);
    if (!directory) {
        close(copy);
        return false;
    }
    SCOPE_EXIT { closedir(directory); };
    bool main{};
    bool metadata{};
    errno = 0;
    while (const auto* entry = readdir(directory)) {
        const std::string_view name{entry->d_name};
        if (name == "." || name == "..") {
            continue;
        }
        if (exefs && name == "main") {
            main = true;
        } else if (exefs && name == "main.npdm") {
            metadata = true;
        } else {
            return false;
        }
    }
    return errno == 0 && (!exefs || (main && metadata));
}

bool ReadDescriptor(int fd, u64 maximum, std::vector<u8>& bytes, const struct stat* expected = nullptr) {
    struct stat opened{};
    if (fstat(fd, &opened) != 0 || !S_ISREG(opened.st_mode) || opened.st_nlink != 1 ||
        (expected && (opened.st_dev != expected->st_dev || opened.st_ino != expected->st_ino)) ||
        opened.st_size <= 0 || static_cast<u64>(opened.st_size) > maximum ||
        (fcntl(fd, F_GETFL) & O_ACCMODE) != O_RDONLY) {
        return false;
    }
    bytes.resize(static_cast<size_t>(opened.st_size));
    for (size_t pos = 0; pos < bytes.size();) {
        const auto count = pread(fd, bytes.data() + pos, bytes.size() - pos, static_cast<off_t>(pos));
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            return false;
        }
        pos += static_cast<size_t>(count);
    }
    struct stat info{};
    return fstat(fd, &info) == 0 && info.st_size == opened.st_size &&
           info.st_mtim.tv_sec == opened.st_mtim.tv_sec &&
           info.st_mtim.tv_nsec == opened.st_mtim.tv_nsec;
}

bool ReadFile(int directory, const char* name, u64 maximum, std::vector<u8>& bytes) {
    struct stat info{};
    if (fstatat(directory, name, &info, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISREG(info.st_mode)) {
        return false;
    }
    const int fd = openat(directory, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        return false;
    }
    SCOPE_EXIT { close(fd); };
    return ReadDescriptor(fd, maximum, bytes, &info);
}

bool WriteFile(int directory, const char* name, Bytes bytes) {
    const int fd = openat(directory, name, O_WRONLY | O_CLOEXEC | O_NOFOLLOW | O_CREAT | O_EXCL, 0600);
    if (fd < 0) {
        return false;
    }
    while (!bytes.empty()) {
        const auto count = write(fd, bytes.data(), bytes.size());
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            break;
        }
        bytes = bytes.subspan(static_cast<size_t>(count));
    }
    if (close(fd) != 0 || !bytes.empty()) {
        unlinkat(directory, name, 0);
        return false;
    }
    return true;
}

bool Fits(Bytes data, u64 offset, u64 length) {
    return offset <= data.size() && length <= data.size() - offset;
}

bool Magic(Bytes data, u64 offset, std::string_view value) {
    return Fits(data, offset, value.size()) &&
           std::memcmp(data.data() + offset, value.data(), value.size()) == 0;
}

template <typename T = u32>
T ReadNumber(Bytes data, size_t offset) {
    static_assert(std::endian::native == std::endian::little);
    T value{};
    std::memcpy(&value, data.data() + offset, sizeof(value));
    return value;
}

u64 AlignPage(u64 size) {
    return (size + Page - 1) & ~(Page - 1);
}

bool ValidAssets(Bytes data) {
    if (data.empty()) {
        return true;
    }
    if (data.size() < 0x38 || !Magic(data, 0, "ASET") || ReadNumber(data, 4) != 0) {
        return false;
    }
    u64 end = 0x38;
    for (size_t field : {0x08, 0x18, 0x28}) {
        const auto offset = ReadNumber<u64>(data, field);
        const auto size = ReadNumber<u64>(data, field + 8);
        if (size == 0) {
            continue;
        }
        if (offset < end || !Fits(data, offset, size) || (field == 0x18 && size != 0x4000)) {
            return false;
        }
        end = offset + size;
    }
    return true;
}

bool ValidNro(Bytes data) {
    if (data.size() < 0x80 || !Magic(data, 0x10, "NRO0")) {
        return false;
    }
    const u64 length = ReadNumber(data, 0x18);
    if (length < Page || length % Page || length > data.size() || !ValidAssets(data.subspan(length))) {
        return false;
    }
    const auto image = data.first(length);
    const auto branch = ReadNumber(image, 0);
    const u64 entry = (branch & 0x03FFFFFFU) * 4ULL;
    if ((branch >> 26) != 5 || entry < 0x80 || entry + 4 > ReadNumber(image, 0x24)) {
        return false;
    }
    u64 end{};
    for (size_t field : {0x20, 0x28, 0x30}) {
        const u64 offset = ReadNumber(image, field);
        const u64 size = ReadNumber(image, field + 4);
        if (offset != end || !Fits(image, offset, AlignPage(size))) {
            return false;
        }
        end = offset + AlignPage(size);
    }
    const u64 mod = ReadNumber(image, 4);
    const u64 bss = ReadNumber(image, 0x38);
    if (end != length || length + AlignPage(bss) > MaxMemory || !Fits(image, mod, 0x1C)) {
        return false;
    }
    if (mod == 0) {
        return true;
    }
    if (!Magic(image, mod, "MOD0")) {
        return false;
    }
    const u64 start = ReadNumber(image, mod + 8);
    const u64 finish = ReadNumber(image, mod + 12);
    return finish >= start && length + AlignPage(finish - start) <= MaxMemory;
}

bool ValidNso(Bytes data, u64* total_memory = nullptr) {
    Loader::NSOHeader header{};
    if (data.size() < sizeof(header) || !Magic(data, 0, "NSO0")) {
        return false;
    }
    std::memcpy(&header, data.data(), sizeof(header));
    const u32 allowed_flags = total_memory ? 0x3fU : 0x38U;
    if ((header.flags & ~allowed_flags) != 0 || header.segments[0].location != 0 ||
        header.segments[0].size < 4) {
        return false;
    }
    const auto limit = total_memory ? 2 * MaxMemory : MaxMemory;
    u64 file_end = sizeof(header);
    u64 memory_end{};
    for (size_t i = 0; i < header.segments.size(); ++i) {
        const auto& segment = header.segments[i];
        const u64 offset = segment.offset;
        const u64 location = segment.location;
        const u64 size = segment.size;
        const u64 stored = header.segments_compressed_size[i];
        if (offset < file_end || !Fits(data, offset, stored) || location % Page ||
            location < memory_end || location + AlignPage(size) > limit || size > MaxMemory) {
            return false;
        }
        if (header.flags & (1U << i)) {
            if (!size || !stored || Common::Compression::DecompressDataLZ4(
                                        data.subspan(offset, stored), size).size() != size) {
                return false;
            }
        } else if (stored != size) {
            return false;
        }
        file_end = offset + stored;
        memory_end = location + AlignPage(size);
    }
    memory_end += AlignPage(header.segments[2].bss_size);
    if (memory_end > limit || (total_memory && *total_memory + memory_end > 4 * MaxMemory)) {
        return false;
    }
    if (total_memory) {
        *total_memory += memory_end;
    }
    return true;
}

bool ValidPermissions(Bytes section, size_t body, u64 min_access_size) {
    u64 end = body + 0x40;
    for (size_t field : {0x20, 0x28, 0x30}) {
        const u64 offset = ReadNumber(section, body + field);
        const u64 size = ReadNumber(section, body + field + 4);
        if (field == 0x28 && size == 0) {
            continue;
        }
        if (offset < end || !Fits(section, offset, size) ||
            (field == 0x20 && size < min_access_size) ||
            (field == 0x30 && (size == 0 || size % 4 || size > 0x400))) {
            return false;
        }
        end = offset + size;
    }
    return true;
}

bool Ambiguous(Bytes data) {
    return Magic(data, 0x100, "HEAD") || Magic(data, 0x1100, "HEAD") || Magic(data, 0x1000, "NXAR");
}

}

bool HomebrewInput::ValidNroImage(Bytes image) {
    return image.size() <= MaxFile && !Ambiguous(image) && ValidNro(image) &&
           image.size() == ReadNumber(image, 0x18);
}

bool HomebrewInput::ValidModule(Bytes data, std::uint64_t& total_memory) {
    return data.size() <= MaxMemory && !Ambiguous(data) && ValidNso(data, &total_memory);
}

bool HomebrewInput::ValidMetadata(const std::vector<u8>& data, bool& nx2) {
    const Bytes bytes{data};
    if (bytes.size() < 0x80 || !Magic(bytes, 0, "META")) {
        return false;
    }
    const u64 aci_offset = ReadNumber(bytes, 0x70);
    const u64 aci_size = ReadNumber(bytes, 0x74);
    const u64 acid_offset = ReadNumber(bytes, 0x78);
    const u64 acid_size = ReadNumber(bytes, 0x7C);
    if (aci_offset < 0x80 || aci_size < 0x40 || !Fits(bytes, aci_offset, aci_size) ||
        acid_offset < 0x80 || !Fits(bytes, acid_offset, acid_size) ||
        (aci_offset < acid_offset + acid_size && acid_offset < aci_offset + aci_size)) {
        return false;
    }
    const auto aci = bytes.subspan(aci_offset, aci_size);
    const auto acid = bytes.subspan(acid_offset, acid_size);
    const size_t body = Magic(acid, 0x200, "ACID") ? 0x200 : 0x300;
    if (!Magic(aci, 0, "ACI0") || !Fits(acid, body, 0x40) || !Magic(acid, body, "ACID") ||
        !ValidPermissions(aci, 0, 0x1C) || !ValidPermissions(acid, body, 0x2C)) {
        return false;
    }
    FileSys::ProgramMetadata parsed;
    if (parsed.Load(std::make_shared<FileSys::VectorVfsFile>(data)) != Loader::ResultStatus::Success ||
        !parsed.Is64BitProgram() || parsed.GetPoolPartition() != FileSys::PoolPartition::Application ||
        parsed.GetAddressSpaceType() != FileSys::ProgramAddressSpaceType::Is39Bit ||
        parsed.GetMainThreadPriority() >= 64 || parsed.GetMainThreadCore() >= 4 ||
        parsed.GetMainThreadStackSize() == 0 || parsed.GetMainThreadStackSize() % Page ||
        parsed.GetMainThreadStackSize() > MaxFile || parsed.GetSystemResourceSize() > MaxFile) {
        return false;
    }
    nx2 = parsed.IsSwitch2();
    return true;
}

namespace {

std::optional<Homebrew> Snapshot(const fs::path& work, const std::vector<u8>& program,
                                 const std::vector<u8>& metadata, bool exefs) {
    const int root = OpenDirectory(work);
    if (root < 0) {
        return Reject("cannot open private workspace");
    }
    SCOPE_EXIT { close(root); };
    if (!CheckDirectory(root, false)) {
        return Reject("workspace must be empty");
    }
    bool nx2{};
    if (exefs) {
        if (!HomebrewInput::ValidMetadata(metadata, nx2)) {
            return Reject("invalid or unsupported 64-bit application metadata");
        }
        if (!ValidNso(program)) {
            return Reject("expected an uncompressed NSO0 main up to 64 MiB");
        }
    } else if (!ValidNro(program)) {
        return Reject("invalid or unsupported NRO (64 MiB maximum)");
    }
    if (Ambiguous(program)) {
        return Reject("ambiguous container signature");
    }
    const char* folder = exefs ? "input/exefs" : "input/nro";
    const char* image = exefs ? "input/exefs/main" : "input/nro/program.nro";
    if (mkdirat(root, "input", 0700) != 0) {
        return Reject("cannot create private input directory");
    }
    auto cleanup = SCOPE_GUARD {
        unlinkat(root, folder, AT_REMOVEDIR);
        unlinkat(root, "input", AT_REMOVEDIR);
    };
    if (mkdirat(root, folder, 0700) != 0 || !WriteFile(root, image, program)) {
        return Reject("cannot snapshot program");
    }
    if (exefs && !WriteFile(root, "input/exefs/main.npdm", metadata)) {
        unlinkat(root, image, 0);
        return Reject("cannot snapshot metadata");
    }
    cleanup.Cancel();
    return Homebrew{work / image, nx2};
}

}

std::optional<Homebrew> PrepareHomebrew(const fs::path& work, const fs::path& source, bool exefs) {
    if (!source.is_absolute() || source.native().find('\0') != std::string::npos) {
        return Reject("expected an absolute source path");
    }
    const int input = OpenDirectory(exefs ? source : source.parent_path());
    if (input < 0) {
        return Reject("cannot open source directory without following links");
    }
    SCOPE_EXIT { close(input); };
    std::vector<u8> program;
    std::vector<u8> metadata;
    if (exefs && (!CheckDirectory(input, true) || !ReadFile(input, "main.npdm", MaxMetadata, metadata))) {
        return Reject("ExeFS must contain only main and main.npdm");
    }
    if (!ReadFile(input, exefs ? "main" : source.filename().c_str(), MaxFile, program)) {
        return Reject("cannot snapshot the selected program");
    }
    return Snapshot(work, program, metadata, exefs);
}

std::optional<Homebrew> PrepareHomebrew(const fs::path& work, int program_fd, int metadata_fd) {
    std::vector<u8> program;
    std::vector<u8> metadata;
    if (metadata_fd < -1 || (metadata_fd >= 0 && !ReadDescriptor(metadata_fd, MaxMetadata, metadata)) ||
        !ReadDescriptor(program_fd, MaxFile, program)) {
        return Reject("invalid read-only file selection");
    }
    return Snapshot(work, program, metadata, metadata_fd >= 0);
}

}

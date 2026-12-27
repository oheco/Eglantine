// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>

#include "core/file_sys/nup_container.h"
#include "core/file_sys/program_metadata.h"

namespace Eglantine {

class NupSource final : public FileSys::VfsFile {
public:
    NupSource(int file, size_t length, const std::function<bool()>& stop)
        : fd{file}, size{length}, cancelled{stop} {}

    std::string GetName() const override { return "program.nup"; }
    size_t GetSize() const override { return size; }
    bool IsReadable() const override { return true; }
    bool IsWritable() const override { return false; }
    bool Resize(size_t) override { return false; }
    bool Rename(std::string_view) override { return false; }
    size_t Write(const u8*, size_t, size_t) override { return 0; }
    FileSys::VirtualDir GetContainingDirectory() const override { return {}; }

    size_t Read(u8* data, size_t length, size_t offset) const override {
        if (offset > size || length > size - offset) {
            return 0;
        }
        size_t pos{};
        while (pos < length) {
            if (cancelled && cancelled()) {
                return 0;
            }
            const auto chunk = std::min<size_t>(length - pos, 1024 * 1024);
            const auto count = pread(fd, data + pos, chunk, static_cast<off_t>(offset + pos));
            if (count < 0 && errno == EINTR) {
                continue;
            }
            if (count <= 0) {
                break;
            }
            pos += static_cast<size_t>(count);
        }
        return pos;
    }

private:
    int fd;
    size_t size;
    std::function<bool()> cancelled;
};

struct NupInfo {
    bool nx2;
    std::string title;
    std::vector<u8> icon;
};

inline std::optional<NupInfo> InspectNup(int fd, bool report, const std::function<bool()>& cancelled = {}) {
    struct stat status{};
    if (fstat(fd, &status) || !S_ISREG(status.st_mode) || status.st_size < 128) {
        return std::nullopt;
    }
    const auto file = std::make_shared<NupSource>(fd, static_cast<size_t>(status.st_size), cancelled);
    u64 toc_size{};
    if (!FileSys::NupContainer::IsNupFile(file) ||
        file->ReadObject(&toc_size, 16) != sizeof(toc_size) || toc_size > 128 * 1024 * 1024) {
        return std::nullopt;
    }
    FileSys::NupContainer container{file};
    if (container.GetStatus() != Loader::ResultStatus::Success) {
        return std::nullopt;
    }
    const auto launch = container.FindLaunchProgram();
    const auto base = container.FindBasePackage(launch);
    const auto update = container.FindBestUpdatePackage(launch);
    const auto selected = update && container.GetExeFSDir(*update) ? update : base;
    if (!selected) {
        return std::nullopt;
    }
    const auto exefs = container.GetExeFSDir(*selected);
    if (!exefs) {
        return std::nullopt;
    }
    const auto main = exefs->GetFile("main");
    const auto npdm = exefs->GetFile("main.npdm");
    std::array<char, 4> magic{};
    FileSys::ProgramMetadata metadata;
    if (!main || !npdm || npdm->GetSize() > 0x10000 || main->GetSize() < 0x100 ||
        main->ReadObject(&magic) != magic.size() || std::memcmp(magic.data(), "NSO0", 4) ||
        metadata.Load(npdm) != Loader::ResultStatus::Success || !metadata.Is64BitProgram()) {
        return std::nullopt;
    }
    const auto& original = container.GetPackages()[base.value_or(*selected)];
    const auto& active = container.GetPackages()[*selected];
    if (report) {
        std::printf("nup_toc=PASS packages=%zu files=%zu base=%d update=%d program=%016llX "
                    "nx2=%d revision=%u modules=%zu main_bytes=%zu romfs=%d\n",
                    container.GetPackages().size(), container.GetFileCount(), base.has_value(),
                    update.has_value(), static_cast<unsigned long long>(metadata.GetTitleID()),
                    metadata.IsSwitch2(), active.version, exefs->GetFiles().size(), main->GetSize(),
                    static_cast<bool>(container.GetRomFSDir(*selected)));
        std::fflush(stdout);
    }
    auto icon = original.icon;
    if (icon.empty() && !original.localized_icons.empty()) {
        icon = original.localized_icons.front().second;
    }
    return NupInfo{metadata.IsSwitch2(), original.title_name.empty() ? active.title_name : original.title_name,
                   std::move(icon)};
}

}

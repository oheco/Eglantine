// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include "core/file_sys/program_metadata.h"
#include "core/file_sys/vfs/vfs_vector.h"
#include "ohos/clock_guest.h"

int main() {
    using namespace Eglantine::ClockGuest;
    const auto work = std::filesystem::current_path();
    if (!std::filesystem::is_empty(work) || !Write(work / "main", true)) {
        return 1;
    }
    auto metadata = MakeMetadata();
    metadata.fill(0);
    std::ifstream npdm(work / "main.npdm", std::ios::binary);
    npdm.read(reinterpret_cast<char*>(metadata.data()), metadata.size());
    FileSys::ProgramMetadata parsed;
    if (!npdm || parsed.Load(FileSys::MakeArrayFile(metadata)) != Loader::ResultStatus::Success ||
        !parsed.IsSwitch2() || !parsed.Is64BitProgram() || parsed.GetTitleID() != ProgramId ||
        parsed.GetAddressSpaceType() != FileSys::ProgramAddressSpaceType::Is39Bit ||
        parsed.GetPoolPartition() != FileSys::PoolPartition::Application ||
        parsed.GetMainThreadPriority() != 0x2C || parsed.GetMainThreadCore() != 0 ||
        parsed.GetMainThreadStackSize() != 0x100000 || parsed.GetFilesystemPermissions() != 0 ||
        parsed.GetKernelCapabilities() != FileSys::ProgramMetadata::GetDefault().GetKernelCapabilities()) {
        return 2;
    }
    metadata[0x400] = 0;
    FileSys::ProgramMetadata damaged;
    if (damaged.Load(FileSys::MakeArrayFile(metadata)) != Loader::ResultStatus::ErrorBadACIDHeader) {
        return 3;
    }
    Loader::NSOHeader header{};
    std::ifstream nso(work / "main", std::ios::binary);
    nso.read(reinterpret_cast<char*>(&header), sizeof(header));
    if (!nso || header.magic != Common::MakeMagic('N', 'S', 'O', '0') || header.flags != 0 ||
        header.segments[2].bss_size != 0x4000) {
        return 4;
    }
    for (size_t i = 0; i < header.segments.size(); ++i) {
        const auto& segment = header.segments[i];
        std::array<u32, 0x1000 / sizeof(u32)> page{};
        nso.seekg(segment.offset);
        nso.read(reinterpret_cast<char*>(page.data()), sizeof(page));
        if (!nso || segment.location != i * sizeof(page) || segment.size != sizeof(page) ||
            header.segments_compressed_size[i] != sizeof(page) ||
            std::memcmp(page.data(), ohos_clock_image + i * page.size(), sizeof(page)) != 0) {
            return 5;
        }
    }
    std::puts("clock_metadata=PASS nx2=1 bits=39 segments=3 damaged=REJECTED");
}

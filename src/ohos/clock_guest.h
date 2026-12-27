// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include "common/common_types.h"
#include "common/common_funcs.h"
#include "core/loader/nso.h"

extern "C" const u32 ohos_clock_image[0x3000 / sizeof(u32)];

namespace Eglantine::ClockGuest {

constexpr u64 ProgramId = 0x0400ABCD00010000ULL;

constexpr auto MakeMetadata() {
    std::array<u8, 0x480> bytes{};
    const auto put = [&](size_t offset, u32 value) {
        for (size_t i = 0; i < sizeof(value); ++i) {
            bytes[offset + i] = static_cast<u8>(value >> (8 * i));
        }
    };
    constexpr size_t Aci = 0x80;
    constexpr size_t Acid = 0x100;
    constexpr size_t Body = Acid + 0x300;
    put(0, Common::MakeMagic('M', 'E', 'T', 'A'));
    bytes[0xC] = 7;
    bytes[0xE] = 0x2C;
    put(0x1C, 0x100000);
    put(0x20, Common::MakeMagic('T', 'i', 'c', 'k'));
    put(0x70, Aci);
    put(0x74, Acid - Aci);
    put(0x78, Acid);
    put(0x7C, bytes.size() - Acid);
    put(Aci, Common::MakeMagic('A', 'C', 'I', '0'));
    put(Aci + 0x10, static_cast<u32>(ProgramId));
    put(Aci + 0x14, ProgramId >> 32);
    put(Aci + 0x20, 0x40);
    put(Aci + 0x24, 0x1C);
    put(Aci + 0x30, 0x60);
    put(Aci + 0x34, 4);
    put(Aci + 0x40, 1);
    put(Aci + 0x60, 0x030043F7);
    put(Body, Common::MakeMagic('A', 'C', 'I', 'D'));
    put(Body + 4, bytes.size() - Body);
    put(Body + 0x10, static_cast<u32>(ProgramId));
    put(Body + 0x14, ProgramId >> 32);
    put(Body + 0x18, static_cast<u32>(ProgramId));
    put(Body + 0x1C, ProgramId >> 32);
    put(Body + 0x20, 0x340);
    put(Body + 0x24, 0x2C);
    put(Body + 0x30, 0x370);
    put(Body + 0x34, 4);
    put(Body + 0x40, 1);
    put(Body + 0x70, 0x030043F7);
    return bytes;
}

inline bool Write(const std::filesystem::path& image, bool nx2) {
    std::ofstream file(image, std::ios::binary);
    if (nx2) {
        constexpr auto bytes = MakeMetadata();
        std::ofstream metadata(image.parent_path() / "main.npdm", std::ios::binary);
        metadata.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        metadata.close();
        if (!metadata) {
            return false;
        }
        Loader::NSOHeader header{};
        header.magic = Common::MakeMagic('N', 'S', 'O', '0');
        for (u32 i = 0; i < header.segments.size(); ++i) {
            auto& segment = header.segments[i];
            segment.location = i * 0x1000;
            segment.offset = sizeof(header) + i * 0x1000;
            segment.size = 0x1000;
            header.segments_compressed_size[i] = 0x1000;
        }
        header.segments[2].bss_size = 0x4000;
        file.write(reinterpret_cast<const char*>(&header), sizeof(header));
    }
    file.write(reinterpret_cast<const char*>(ohos_clock_image), sizeof(ohos_clock_image));
    file.close();
    return file.good();
}

}

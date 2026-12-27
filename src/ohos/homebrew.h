// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <vector>

namespace Eglantine {

struct Homebrew {
    std::filesystem::path image;
    bool nx2;
};

std::optional<Homebrew> PrepareHomebrew(const std::filesystem::path& work,
                                         const std::filesystem::path& source, bool exefs);
std::optional<Homebrew> PrepareHomebrew(const std::filesystem::path& work, int program_fd,
                                         int metadata_fd);

namespace HomebrewInput {

int OpenDirectory(const std::filesystem::path& path);
bool ValidNroImage(std::span<const std::uint8_t> image);
bool ValidModule(std::span<const std::uint8_t> data, std::uint64_t& total_memory);
bool ValidMetadata(const std::vector<std::uint8_t>& data, bool& nx2);

}

}

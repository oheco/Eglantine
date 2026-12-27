// SPDX-License-Identifier: GPL-3.0-or-later

#include <filesystem>
#include <catch2/catch_test_macros.hpp>
#include <nx_disk_source.hpp>

TEST_CASE("OHOS reads Switch 2 catalog data from a synthetic NX archive", "[ohos][nx2][nx]") {
    const std::filesystem::path fixtures{EGLANTINE_NX_FIXTURE_DIR};
    const auto sample = fixtures / "lichii_synthetic.nx";
    const auto mapped = nx::DiskSource::open_mapped(sample);
    REQUIRE_FALSE(mapped);
    CHECK(mapped.error.code == nx::ErrorCode::unsupported);
    const auto input = nx::DiskSource::open(sample);
    INFO(input.error.message);
    REQUIRE(input);
    auto opened = nx::Archive::open(**input.value);
    INFO(opened.error.message);
    REQUIRE(opened);
    const auto& archive = *opened.value;
    REQUIRE(archive.applications().size() == 1);
    CHECK(archive.applications().front().id == 0x0100123456780000ULL);
    CHECK(archive.applications().front().platform == 2);
    CHECK(archive.snapshots().size() == 3);
    for (const auto* name : {"damaged_both_slots.nx", "truncated_header_area.nx", "invalid_offsets.nx"}) {
        INFO(name);
        const auto invalid = nx::DiskSource::open(fixtures / name);
        REQUIRE(invalid);
        CHECK_FALSE(nx::Archive::open(**invalid.value));
    }
}

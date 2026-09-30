// SPDX-License-Identifier: MIT
// Copyright (c) 2026 itsloopyo
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace ace_ht::builds {

inline constexpr std::array<const char*, 5> kCameraNames = {
    "CockpitCamera", "DashCamera", "BonnetCamera", "ExternalFixedCamera", "ExternalDampedCamera"
};

struct DiscoveredCamera {
    unsigned slot{};
    unsigned transformOffset{};
    std::array<std::uint32_t, 5> vtables{};
    std::array<std::uint32_t, 5> functions{};
};

bool DiscoverCamera(const std::uint8_t* image, std::size_t size, std::uintptr_t base,
                    DiscoveredCamera& result, std::string& reason);

}

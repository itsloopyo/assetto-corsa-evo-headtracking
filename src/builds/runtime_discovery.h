// SPDX-License-Identifier: MIT
// Copyright (c) 2026 itsloopyo
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// Finds the camera method from the image alone: each named camera class's
// primary vtable by its RTTI name, then the one virtual slot at which every
// class's method copies a 16-float transform into its output at the same
// offset. A patch that moves the slot or the field is followed, and one that
// breaks the shape is refused.
namespace ace_ht::builds {

struct Camera {
    std::string name;
    std::uint32_t vtable = 0;    // RVA of the primary vtable
    std::uint32_t function = 0;  // RVA the slot holds (an incremental-link thunk)
};

struct Found {
    unsigned slot = 0;
    unsigned transformOffset = 0;  // bytes into the method's output
    std::vector<Camera> cameras;   // in the order the classes were named
};

struct Resolution {
    std::optional<Found> found;
    std::string why;  // when nothing was found
};

// `classes` are plain C++ class names ("CockpitCamera"). `base` is the address
// the image is mapped at, which its absolute pointers are relative to.
Resolution Resolve(const std::uint8_t* image, std::size_t size, std::uintptr_t base,
                   const std::vector<std::string>& classes);

}  // namespace ace_ht::builds

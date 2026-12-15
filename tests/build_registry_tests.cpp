// SPDX-License-Identifier: MIT
// Copyright (c) 2026 itsloopyo

// A module discovery cannot read, or that is not the game, leaves the mod
// dormant rather than faulting.

#include "builds/build_registry.h"

#include <windows.h>

#include <cstring>

#include "test_support.h"

using ace_ht::builds::ProfileSelection;
using ace_ht::builds::SelectProfile;

int main() {
    const std::vector<std::string> cameras = {"CockpitCamera"};
    auto* const self = reinterpret_cast<std::uint8_t*>(GetModuleHandleW(nullptr));
    ace_test::Check(SelectProfile(self, cameras) == ProfileSelection::NoMatch, "a module without the cameras is refused");

    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(self);
    const SIZE_T size = reinterpret_cast<const IMAGE_NT_HEADERS64*>(self + dos->e_lfanew)->OptionalHeader.SizeOfImage;
    auto* const copy = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!ace_test::Check(copy != nullptr, "copy of the module allocated")) return 1;
    std::memcpy(copy, self, size);
    for (const DWORD protection : {static_cast<DWORD>(PAGE_NOACCESS), static_cast<DWORD>(PAGE_READWRITE | PAGE_GUARD)}) {
        DWORD old = 0;
        // Every page after the headers, so discovery could not avoid them.
        ace_test::Check(VirtualProtect(copy + 0x1000, size - 0x1000, protection, &old) != 0, "pages made unreadable");
        ace_test::Check(SelectProfile(copy, cameras) == ProfileSelection::NoMatch, "an unreadable module is refused");
    }
    return ace_test::g_failures ? 1 : 0;
}

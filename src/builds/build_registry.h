#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "builds/build_profile.h"
#include "builds/runtime_discovery.h"

namespace ace_ht::builds {

extern const BuildProfile kSteamProfile_20260907;
extern const BuildProfile kSteamProfile_20260827;
extern const BuildProfile kSteamProfile_20260825;
extern const BuildProfile kSteamProfile_20260722;

extern const BuildProfile* const kKnownProfiles[];
extern const std::size_t kKnownProfileCount;

enum class ProfileSelection {
    Matched,
    NoMatch,
};

// Finds `cameraClasses` in the running EXE. Must complete before any camera
// slot is patched.
ProfileSelection SelectProfile(void* moduleBase, const std::vector<std::string>& cameraClasses);

// Valid only after SelectProfile() returned Matched.
const BuildProfile& ActiveProfile();
const Found& ActiveCamera();

}  // namespace ace_ht::builds

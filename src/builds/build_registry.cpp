#include "builds/build_registry.h"

#include "logging.h"
#include <windows.h>
#include <vector>


using cameraunlock::memory::PeFingerprint;

namespace ace_ht::builds {

const BuildProfile* const kKnownProfiles[] = {
    &kSteamProfile_20260907,
    &kSteamProfile_20260827,
    &kSteamProfile_20260825,
    &kSteamProfile_20260722,
};
const std::size_t kKnownProfileCount = sizeof(kKnownProfiles) / sizeof(kKnownProfiles[0]);

static BuildProfile g_active{};
static DiscoveredCamera g_camera{};

const BuildProfile& ActiveProfile() { return g_active; }

const DiscoveredCamera& ActiveCamera() { return g_camera; }

ProfileSelection SelectProfile(void* moduleBase) {
    PeFingerprint running{};
    if (!cameraunlock::memory::ReadPeFingerprint(moduleBase, running)) {
        Log::Line("[build] could not read PE headers of the running module; staying dormant");
        return ProfileSelection::NoMatch;
    }

    Log::Line("[build] running EXE fingerprint: TimeDateStamp=0x%08X SizeOfImage=0x%08X CheckSum=0x%08X",
              running.TimeDateStamp, running.SizeOfImage, running.CheckSum);

    const BuildProfile* known = nullptr;
    for (std::size_t i = 0; i < kKnownProfileCount; ++i) {
        if (running.Matches(kKnownProfiles[i]->Fingerprint)) known = kKnownProfiles[i];
    }
    Log::Line("[build] %s; validating camera interface from executable", known ? known->Name : "unlisted build");
    std::vector<std::uint8_t> image(running.SizeOfImage);
    SIZE_T copied = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), moduleBase, image.data(), image.size(), &copied) || copied != image.size()) {
        Log::Line("[build] executable snapshot failed: Win32 error %lu", GetLastError());
        return ProfileSelection::NoMatch;
    }
    std::string reason;
    DiscoveredCamera found{};
    if (!DiscoverCamera(image.data(), image.size(), reinterpret_cast<std::uintptr_t>(moduleBase), found, reason)) {
        Log::Line("[build] discovery rejected: %s; no camera hooks installed", reason.c_str());
        return ProfileSelection::NoMatch;
    }
    if (known && (known->Offsets.camera_compute_slot != static_cast<int>(found.slot) ||
                  known->Offsets.camera_out_transform != found.transformOffset ||
                  known->Offsets.camera_out_transform_floats != 16)) {
        Log::Line("[build] discovery disagrees with the independently measured profile %s; staying dormant", known->Name);
        return ProfileSelection::NoMatch;
    }
    g_camera = found;
    g_active = {"runtime-discovered", running, {static_cast<int>(found.slot), found.transformOffset, 16}};
    Log::Line("[build] runtime-discovered: slot=%u transform=+0x%X bytes=64; all five camera classes agree",
              found.slot, found.transformOffset);
    return ProfileSelection::Matched;
}

}  // namespace ace_ht::builds

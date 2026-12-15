#include "builds/build_registry.h"

#include "logging.h"

#include <windows.h>

#include <chrono>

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
static Found g_camera{};

const BuildProfile& ActiveProfile() { return g_active; }

const Found& ActiveCamera() { return g_camera; }

// Discovery reads the module in place, where a page that cannot be read would
// fault and take the game down with it.
static bool ImageIsReadable(const void* moduleBase, std::size_t size) {
    constexpr DWORD kReadable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                                PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    const auto* at = static_cast<const std::uint8_t*>(moduleBase);
    const auto* const end = at + size;
    while (at < end) {
        MEMORY_BASIC_INFORMATION region{};
        if (VirtualQuery(at, &region, sizeof(region)) == 0) {
            Log::Line("[build] VirtualQuery failed at RVA 0x%zX: Win32 error %lu",
                      static_cast<std::size_t>(at - static_cast<const std::uint8_t*>(moduleBase)), GetLastError());
            return false;
        }
        if (region.State != MEM_COMMIT || (region.Protect & PAGE_GUARD) || !(region.Protect & kReadable)) {
            Log::Line("[build] executable is not readable at RVA 0x%zX (state 0x%lX, protection 0x%lX)",
                      static_cast<std::size_t>(at - static_cast<const std::uint8_t*>(moduleBase)),
                      region.State, region.Protect);
            return false;
        }
        at = static_cast<const std::uint8_t*>(region.BaseAddress) + region.RegionSize;
    }
    return true;
}

ProfileSelection SelectProfile(void* moduleBase, const std::vector<std::string>& cameraClasses) {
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
    if (!ImageIsReadable(moduleBase, running.SizeOfImage)) return ProfileSelection::NoMatch;
    const auto started = std::chrono::steady_clock::now();
    const Resolution resolution = Resolve(static_cast<const std::uint8_t*>(moduleBase), running.SizeOfImage,
                                          reinterpret_cast<std::uintptr_t>(moduleBase), cameraClasses);
    const long long elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started).count();
    if (!resolution.found) {
        Log::Line("[build] discovery rejected after %lld ms: %s; no camera hooks installed",
                  elapsedMs, resolution.why.c_str());
        return ProfileSelection::NoMatch;
    }
    const Found& found = *resolution.found;
    if (known && (known->Offsets.camera_compute_slot != static_cast<int>(found.slot) ||
                  known->Offsets.camera_out_transform != found.transformOffset ||
                  known->Offsets.camera_out_transform_floats != 16)) {
        Log::Line("[build] discovery disagrees with the independently measured profile %s; staying dormant", known->Name);
        return ProfileSelection::NoMatch;
    }
    g_camera = found;
    g_active = {"runtime-discovered", running, {static_cast<int>(found.slot), found.transformOffset, 16}};
    Log::Line("[build] runtime-discovered: slot=%u transform=+0x%X bytes=64; all %zu camera classes agree (%lld ms)",
              found.slot, found.transformOffset, found.cameras.size(), elapsedMs);
    return ProfileSelection::Matched;
}

}  // namespace ace_ht::builds

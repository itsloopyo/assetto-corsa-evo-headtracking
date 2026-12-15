#include "camera_hook.h"

#include <windows.h>

#include <cstdint>

#include "builds/build_registry.h"
#include "camera_transform.h"
#include "headtracking_mod.h"
#include "logging.h"

#include <stdexcept>

namespace ace_ht {

// void slot(Camera* this, float blend /*xmm1*/, void* out /*r8*/,
//           const void* base /*r9*/)
using ComputeFn = void(__fastcall*)(void*, float, void*, const void*);

// Read once at install time rather than per frame: the active profile cannot
// change while the hook is installed, and this sits on the render path.
static unsigned g_transformByteOffset = 0;

static void ApplyToOutput(void* out) {
    float* transform = reinterpret_cast<float*>(
        reinterpret_cast<std::uint8_t*>(out) + g_transformByteOffset);
    OnCameraTransformComputed(transform);
}

// One detour instantiation per hooked class, each holding its own original.
// A single shared detour would have to map `this`'s vtable back to the right
// original on every call, which puts a lookup - and an unreachable "not found"
// branch - in a per-frame path. This has neither.
template <int Slot>
struct CameraDetour {
    static ComputeFn original;
    static void __fastcall Thunk(void* self, float blend, void* out, const void* base) {
        original(self, blend, out, base);
        ApplyToOutput(out);
    }
};
template <int Slot> ComputeFn CameraDetour<Slot>::original = nullptr;

struct CameraClass {
    const char* name;
    void* detour;
    ComputeFn* original;
};

// The concrete driving views the engine derives from DrivableCamera. All five
// share the interface; the abstract base itself is skipped (its compute slot
// is _purecall).
//
// ExternalDampedCamera is the chase cam. It is easy to miss when enumerating
// the family by vtable shape: unlike its siblings it also overrides slots 4
// and 5, so a sweep keyed on the shared vtable tail skips it. Slot 2 is the
// same compute method and writes the same matrix to the same output offset.
static const CameraClass kCameraClasses[] = {
    { "CockpitCamera",        &CameraDetour<0>::Thunk, &CameraDetour<0>::original },
    { "DashCamera",           &CameraDetour<1>::Thunk, &CameraDetour<1>::original },
    { "BonnetCamera",         &CameraDetour<2>::Thunk, &CameraDetour<2>::original },
    { "ExternalFixedCamera",  &CameraDetour<3>::Thunk, &CameraDetour<3>::original },
    { "ExternalDampedCamera", &CameraDetour<4>::Thunk, &CameraDetour<4>::original },
};
static constexpr int kCameraClassCount =
    static_cast<int>(sizeof(kCameraClasses) / sizeof(kCameraClasses[0]));

// Vtables live in a read-only section, so the write goes through unprotect /
// write / reprotect. Returns false if the page could not be made writable, in
// which case nothing was written.
static bool WriteSlot(void** slot, void* value, const char* className) {
    DWORD oldProtect = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProtect)) {
        Log::Line("[camera] %s: VirtualProtect failed (%lu)", className, GetLastError());
        return false;
    }
    *slot = value;
    VirtualProtect(slot, sizeof(void*), oldProtect, &oldProtect);
    return true;
}

std::vector<std::string> CameraClassNames() {
    std::vector<std::string> names;
    for (const CameraClass& camera : kCameraClasses) names.push_back(camera.name);
    return names;
}

bool InstallCameraHook() {
    const builds::BuildProfile& profile = builds::ActiveProfile();
    if (profile.Offsets.camera_out_transform_floats != kCameraTransformFloats) {
        Log::Line("[camera] profile %s declares a %u-float camera transform, but this mod "
                  "composes a 4x4 (%u floats). Not patching.",
                  profile.Name, profile.Offsets.camera_out_transform_floats,
                  kCameraTransformFloats);
        return false;
    }
    g_transformByteOffset = profile.Offsets.camera_out_transform;

    const builds::Found& found = builds::ActiveCamera();
    auto* module = reinterpret_cast<std::uint8_t*>(GetModuleHandleW(nullptr));
    for (int i = 0; i < kCameraClassCount; ++i) {
        auto** slot = reinterpret_cast<void**>(module + found.cameras[i].vtable) + found.slot;
        if (*slot != module + found.cameras[i].function) {
            Log::Line("[camera] %s changed after discovery; no slots patched", kCameraClasses[i].name);
            return false;
        }
        *kCameraClasses[i].original = reinterpret_cast<ComputeFn>(*slot);
    }
    for (int i = 0; i < kCameraClassCount; ++i) {
        auto** slot = reinterpret_cast<void**>(module + found.cameras[i].vtable) + found.slot;
        if (!WriteSlot(slot, kCameraClasses[i].detour, kCameraClasses[i].name)) {
            for (int j = 0; j < i; ++j) {
                auto** previous = reinterpret_cast<void**>(module + found.cameras[j].vtable) + found.slot;
                if (!WriteSlot(previous, reinterpret_cast<void*>(*kCameraClasses[j].original), kCameraClasses[j].name))
                    throw std::runtime_error("camera vtable rollback failed");
            }
            return false;
        }
        Log::Line("[camera] %s: vtable RVA 0x%X slot %u patched (original RVA 0x%X)",
                  kCameraClasses[i].name, found.cameras[i].vtable, found.slot, found.cameras[i].function);
    }
    Log::Line("[camera] %d of %d camera vtables patched", kCameraClassCount, kCameraClassCount);
    return true;
}

}  // namespace ace_ht

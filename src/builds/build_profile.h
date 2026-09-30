#pragma once

#include <cstdint>

#include "cameraunlock/memory/pe_fingerprint.h"

namespace ace_ht::builds {

// Historical measurements also cross-check discovery on recognised builds.
struct OffsetTable {
    // Vtable slot on the DrivableCamera interface that computes the camera for
    // the frame. Signature (x64 MSVC thiscall):
    //   void slot(Camera* this, float blend /*xmm1*/, void* out /*r8*/,
    //             const float base[16] /*r9*/)
    int camera_compute_slot;

    // Byte offset into `out` where the computed camera transform is written.
    unsigned int camera_out_transform;

    // Number of floats the transform occupies at that offset.
    unsigned int camera_out_transform_floats;
};

struct BuildProfile {
    const char* Name;
    cameraunlock::memory::PeFingerprint Fingerprint;
    OffsetTable Offsets;
};

}  // namespace ace_ht::builds

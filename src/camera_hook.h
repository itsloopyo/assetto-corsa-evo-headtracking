#pragma once

#include <string>
#include <vector>

namespace ace_ht {

// The driving camera classes, in the order InstallCameraHook expects
// discovery to have found them.
std::vector<std::string> CameraClassNames();

// Patches the compute slot discovery found on each camera class. Returns false
// with nothing patched when a slot changed since or could not be written. The patches stay for the life
// of the process: the module is pinned (dllmain.cpp).
bool InstallCameraHook();

}  // namespace ace_ht

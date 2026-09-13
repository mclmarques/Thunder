#pragma once
#include "thunder/op_types.hpp"

namespace thunder {

// Defined in src/op_registry_core.cpp. Requires linking against
// generated/core_generated.cpp (and therefore real OpenCV) — op_types.hpp
// itself stays OpenCV-free, this is the seam where that stops being true.
OperationRegistry buildCoreOperationRegistry();

}  // namespace thunder

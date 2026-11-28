#pragma once
#include "backend.h"

namespace media {
// The implementation owns one /new portable MPC-HC process. The controller must
// forward WM_COPYDATA to Backend::copyData and call poll on its UI timer.
std::unique_ptr<Backend> makeMpc(const std::filesystem::path& runtime,
                                 const std::filesystem::path& config);
}

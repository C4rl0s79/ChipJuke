// Cel 13: format::parseLibvgmExtra (S98/DRO/GYM) + VgmDecoder + chipstate::buildPattern.
#include <cstdlib>

#include "fuzz_targets.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (!vgmplay::fuzz::runLibvgmExtra({data, size})) std::abort();
    return 0;
}

// Cel 12: format::parseModuleHeader + MptDecoder + chipstate::buildModulePattern.
#include <cstdlib>

#include "fuzz_targets.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (!vgmplay::fuzz::runModule({data, size})) std::abort();
    return 0;
}

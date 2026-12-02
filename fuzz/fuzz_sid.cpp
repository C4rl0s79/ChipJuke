// Cel 14: format::parseSidHeader (PSID/RSID) + SidDecoder + chipstate::buildSidPattern.
#include <cstdlib>

#include "fuzz_targets.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (!vgmplay::fuzz::runSid({data, size})) std::abort();
    return 0;
}

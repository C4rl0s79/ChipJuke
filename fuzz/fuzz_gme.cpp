// Cel libFuzzer: pre-walidacja kontenerow GME + krotki render przez GmeDecoder.
#include <cstdint>
#include <cstdlib>

#include "fuzz_targets.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (!vgmplay::fuzz::runGme({data, size})) std::abort();
    return 0;
}

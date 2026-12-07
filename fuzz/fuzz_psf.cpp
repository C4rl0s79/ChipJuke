// Cel fuzzingu: kontener PlayStation 1 PSF (parsePsfContainer + PsfDecoder + buildPsfPattern).
#include <cstddef>
#include <cstdint>
#include <cstdlib>

#include "fuzz_targets.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (!vgmplay::fuzz::runPsf({data, size})) std::abort();
    return 0;
}

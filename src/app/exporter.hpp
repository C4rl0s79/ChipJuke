// Eksporter offline utworow do WAV (16-bit stereo PCM) oraz Standard MIDI File (SMF Type 1).
// Watek: dowolny watek roboczy (IoWorker / testy), nigdy watek UI.
#pragma once

#include "vgmplay/chipstate.hpp"
#include "vgmplay/core.hpp"
#include "vgmplay/decoder.hpp"
#include "vgmplay/loader.hpp"
#include "vgmplay/settings.hpp"

#include <cstdint>
#include <filesystem>

namespace vgmplay::app {

enum class ExportFormat : std::uint8_t { Wav = 0, Midi = 1 };

struct WavExportOptions {
    std::uint32_t sampleRate = 44100;
    std::uint32_t loopCount = 2;
    std::uint32_t fadeMs = 1000;
    std::uint16_t subtrack = 0;
    std::vector<CoreChoice> cores;
    std::vector<std::filesystem::path> romDirs;
};

struct MidiExportStats {
    std::size_t exportedTracks = 0;
    std::size_t skippedChannels = 0;
};

// Renderuje zaladowany utwor do pliku WAV (16-bit stereo PCM) z filtrem DC blocker (~10 Hz).
[[nodiscard]] Result<void> exportTrackToWav(const loader::LoadedTrack& track,
                                            const std::filesystem::path& outPath,
                                            const WavExportOptions& opts,
                                            const CancelToken* cancel = nullptr);

// Eksportuje nuty ze struktury chipstate::Pattern utworu do pliku Standard MIDI (SMF Type 1).
// Pomija kanaly bez dekodera lub bez zadnej nuty MIDI; zwraca liczbe zapisanych sciezek i pominietych kanalow.
[[nodiscard]] Result<MidiExportStats> exportTrackToMidi(const loader::LoadedTrack& track,
                                                        std::uint16_t subtrack,
                                                        const std::filesystem::path& outPath,
                                                        const CancelToken* cancel = nullptr);

} // namespace vgmplay::app

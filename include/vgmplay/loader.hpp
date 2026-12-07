// vgmplay - kontrakt: loader.hpp
// Zaladowanie i pelna walidacja pliku VGM/VGZ do niemutowalnego LoadedTrack.
//
// WATEK: funkcje sa BLOKUJACE (I/O + dekompresja + pre-skan). Wolno je wolac WYLACZNIE z
// watku workera (nigdy z UI ani z watku silnika/audio). Sa bezpieczne wielowatkowo
// (brak stanu globalnego); wiele workerow naraz jest dozwolone.
//
// Bezpieczenstwo plikow: otwarcie jako zwykly plik (nie katalog/urzadzenie), rozmiar
// sprawdzany na otwartym uchwycie (bez TOCTOU) przed alokacja, czytanie z limitem
// Limits::maxInputBytes, brak podazania za URL; bledy I/O -> Error, nie wyjatki.
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "vgmplay/core.hpp"
#include "vgmplay/format.hpp"

namespace vgmplay::loader {

// Niemutowalny wynik ladowania. Tworzony przez loader, potem wspoldzielony przez
// std::shared_ptr<const LoadedTrack> (UI, playlista, silnik). Nigdy nie zmieniany po utworzeniu;
// wolno czytac z dowolnego watku bez synchronizacji.
struct LoadedTrack {
    // Surowe (rozpakowane) bajty + kParserPadding zer na koncu. Rozmiar kontenera =
    // header.fileSize + format::kParserPadding. Wlasciciel: shared_ptr; dekoder kopiuje
    // dane do emulatora, wiec nie musi trzymac wskaznika po open().
    std::shared_ptr<const ByteBuffer> bytes;
    format::TrackFormat formatKind = format::TrackFormat::Vgm;
    std::uint16_t subtrack = 0;        // wybrana podsciezka (0-based; dla VGM/SPC zawsze 0)
    std::uint16_t subtrackCount = 1;   // liczba podsciezek w pliku (>= 1)
    format::HeaderInfo header;
    format::Gd3Tag gd3;
    format::StreamReport stream;       // PRAWDZIWA dlugosc w tickach (stream.totalSamples)
    std::optional<format::GmeHeaderInfo> gme; // metadane kontenera i podsciezek dla formatow GME
    std::filesystem::path path;        // sciezka zrodlowa (pusta dla ladowania z pamieci)
    bool wasGzip = false;
    std::vector<Warning> warnings;     // zsumowane: header + stream + gd3 + loader

    [[nodiscard]] bool isVgm() const noexcept { return formatKind == format::TrackFormat::Vgm; }
    [[nodiscard]] bool isLibvgm() const noexcept { return format::isLibvgmFormat(formatKind); }
    [[nodiscard]] bool isGme() const noexcept { return format::isGmeFormat(formatKind); }
    [[nodiscard]] bool isModule() const noexcept { return format::isModuleFormat(formatKind); }
    [[nodiscard]] bool isSid() const noexcept { return format::isSidFormat(formatKind); }
    [[nodiscard]] bool isPsf() const noexcept { return format::isPsfFormat(formatKind); }

    // Widok surowych bajtow BEZ paddingu (header.fileSize).
    [[nodiscard]] std::span<const std::uint8_t> raw() const noexcept
    {
        if (!bytes) return {};
        return std::span<const std::uint8_t>(bytes->data(),
                                              static_cast<std::size_t>(header.fileSize));
    }
};

// Specjalna wartosc `subtrack` oznaczajaca domyslna podsciezke z naglowka kontenera GME
// (np. `first_track - 1` w NSF/GBS, `first_track` w HES/AY, `DEFSONG` w SAP; dla VGM/SPC = 0).
inline constexpr std::uint16_t kDefaultSubtrack = 0xFFFFu;

// Wczytuje plik, rozpakowuje gzip, waliduje (VGM albo kontener GME) i dopelnia bufor.
// Kolejnosc kontroli i kody bledow: ADR 0002 pkt 8. Niekrytyczny blad GD3 = ostrzezenie.
// `subtrack` wybiera 0-based podsciezke w plikach wielosciezkowych GME (lub kDefaultSubtrack; dla VGM musi wynosic 0 lub kDefaultSubtrack).
// cancel sprawdzany miedzy etapami (Cancelled).
[[nodiscard]] Result<LoadedTrack> loadTrackFromFile(const std::filesystem::path& path,
                                                    const format::Limits& limits = {},
                                                    const CancelToken& cancel = {},
                                                    std::uint16_t subtrack = 0);

// To samo z bufora w pamieci (testy, przyszle archiwa ZIP); path tylko informacyjnie.
[[nodiscard]] Result<LoadedTrack> loadTrackFromMemory(std::span<const std::uint8_t> input,
                                                      const std::filesystem::path& path = {},
                                                      const format::Limits& limits = {},
                                                      const CancelToken& cancel = {},
                                                      std::uint16_t subtrack = 0);

} // namespace vgmplay::loader

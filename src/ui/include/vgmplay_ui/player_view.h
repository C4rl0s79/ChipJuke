// Kontrolowany most miedzy UI a logika: ekrany czytaja PlayerView (kopia stanu przygotowana
// przez AppController raz na klatke) i wywoluja PlayerActions (zamiary uzytkownika).
// Ekrany nigdy nie widza Engine, AudioOut ani watkow; cala logika jest po stronie src/app.
#pragma once

#include "vgmplay/chipstate.hpp"
#include "vgmplay/core.hpp"
#include "vgmplay/decoder.hpp"
#include "vgmplay/engine.hpp"
#include "vgmplay/loader.hpp"
#include "vgmplay/playlist.hpp"
#include "vgmplay/settings.hpp"
#include "vgmplay_ui/track_meta.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace vgmplay::ui {

class ScopeBuffer;
class ChannelScopeBuffer;
class ChannelMix;

struct AudioDiag {
    std::string device;
    std::string backend;
    std::uint32_t sampleRate = 0;
    double bufferMs = 0.0;
    std::int64_t queuedFrames = 0;   // klatki w PcmRing
    std::uint32_t underruns = 0;     // z PcmRing (callbacki bez danych przy Playing)
};

// Komunikat dla uzytkownika (import M3U, skan, uszkodzone pliki). `details` otwiera okno raportu;
// needsAck: okno wymaga potwierdzenia (np. uszkodzony playlists.json - dopiero po nim zapis jest odblokowany).
struct Notice {
    std::string text;
    std::vector<std::string> details;
    bool error = false;
    bool needsAck = false;
    std::uint64_t serial = 0;
};

struct ScanStatus {
    bool active = false;
    std::uint64_t files = 0, dirs = 0;
};

struct ZipStatus {
    bool extracting = false;
    std::string archiveName;            // nazwa pliku .zip (UTF-8)
    bool readyToInstall = false;        // czeka na decyzje uzytkownika (Zainstaluj / Anuluj)
    std::size_t musicFiles = 0;
    std::filesystem::path targetDir;    // docelowy katalog w bibliotece
    std::uint64_t serial = 0;           // rosnie przy kazdym gotowym archiwum
    std::uint64_t installedSerial = 0;  // rosnie po udanej instalacji (odswiezenie panelu folderow)
    std::filesystem::path installedDir;
};

// Urzadzenie odtwarzania (E3): id jak audio_out::DeviceEntry::id.
struct AudioDeviceItem {
    std::string id;
    std::string name;
    bool isDefault = false;
};

enum class PlaybackSource : std::uint8_t { Playlist = 0, FolderView = 1 };

struct FolderTrackRef {
    std::filesystem::path path;
    std::uint16_t subtrack = 0;
    bool explicitSubtrack = false;   // true: konkretna podsciezka pliku wielosciezkowego (NSF/MO3/SID...)
};

struct PlayerView {
    engine::TransportSnapshot transport;
    std::uint32_t sampleRate = 48000;   // czestotliwosc silnika (klatki -> sekundy)
    float volume = 1.0f;                // 0..1, ostatnio ustawiona

    bool loading = false;               // plik jest wczytywany (worker) lub przekazany silnikowi
    std::string loadingName;            // nazwa pliku UTF-8

    std::shared_ptr<const loader::LoadedTrack> track; // pusty = nic nie zaladowano
    std::shared_ptr<const TrackInfo> info;            // uklad kanalow (po zdarzeniu TrackLoaded)

    std::optional<Error> error;         // ostatni blad ladowania/odtwarzania
    std::string errorFile;              // nazwa pliku, ktorego dotyczy blad (UTF-8)
    std::string audioError;             // problem z urzadzeniem audio (puste = brak)

    AudioDiag audio;
    const ScopeBuffer* scope = nullptr;
    const ChannelScopeBuffer* channelScopes = nullptr;  // strumienie kanalow (po SetChannelScopes)
    const ChannelMix* mix = nullptr;                    // MUTE/SOLO kanalow biezacego utworu

    // Wzorzec (E1.5): liczony w tle po zaladowaniu i po zmianie rowTicks. Pusty wskaznik = brak
    // (budowany, blad, nic nie zaladowano) - odtwarzanie nie zalezy od wzorca. Wzorzec dotyczy
    // zawsze biezacego utworu; jego rowTicks moze byc przez chwile inny niz patternRowTicks
    // (przeliczanie w tle) - mapowanie pozycji uzywa pattern->rowTicks.
    std::shared_ptr<const chipstate::Pattern> pattern;
    bool patternBuilding = false;
    bool patternHasEffects = false;                     // czy rysowac kolumne efektow
    std::uint32_t patternRowTicks = 2205;                // zadana dlugosc wiersza (ticki VGM, 44100 Hz)

    // Playlisty i ustawienia (E2): wskazniki do danych kontrolera, wazne tylko na watku UI i tylko
    // do odczytu; zmiany wylacznie przez PlayerActions.
    const playlist::PlaylistModel* playlists = nullptr;
    const TrackMetaStore* meta = nullptr;
    const settings::Settings* settings = nullptr;
    playlist::RepeatMode repeat = playlist::RepeatMode::Off;
    bool playlistsLoading = false;       // playlists.json jeszcze sie wczytuje (worker)
    ScanStatus scan;
    ZipStatus zip;
    std::string appUpdateStatus;
    bool appUpdateBusy = false;
    bool allowNetworkPaths = false;      // sciezki UNC: EFEKTYWNIE (ustawienie || --allow-network-paths)
    bool networkForcedByFlag = false;    // [E3] --allow-network-paths wlaczone z wiersza polecen
    std::vector<AudioDeviceItem> audioDevices;   // [E3] lista z ostatniego refreshAudioDevices()
    bool audioDevicesLoaded = false;
    bool audioNoOutput = false;          // [E3-sec] zadne urzadzenie nie dziala (cisza); app ponawia otwarcie
    bool audioFellBackToDefault = false; // [E3] zadanego urzadzenia nie znaleziono -> otwarto domyslne
    std::optional<Notice> notice;
    PlaybackSource playbackSource = PlaybackSource::Playlist;
    std::filesystem::path folderViewTrackPath;
    std::uint16_t folderViewSubtrack = 0;

    // Okladka / tlo gry (PNG z katalogu biezacego utworu), zarzadzane przez backend DX11 w main.cpp.
    std::uintptr_t coverTexture = 0;
    int coverWidth = 0;
    int coverHeight = 0;

    [[nodiscard]] bool hasTrack() const { return track && info; }
};

class PlayerActions {
public:
    virtual ~PlayerActions() = default;

    virtual void requestOpenFile() = 0;       // okno wyboru pliku
    virtual void togglePlay() = 0;
    virtual void play() = 0;
    virtual void pause() = 0;
    virtual void stop() = 0;
    virtual void seekToFrame(std::uint64_t frame) = 0;
    virtual void seekBySeconds(double seconds) = 0;
    virtual void setVolume(float linear) = 0;
    virtual void dismissError() = 0;

    // Widok kanalow (E1.5). Indeks = kanal globalny (ChannelLayout::channels); poza zakresem i w czasie
    // ladowania utworu: ignorowane. Stan MUTE/SOLO jest w PlayerView::mix.
    virtual void toggleChannelMute(int channel) = 0;
    virtual void toggleChannelSolo(int channel) = 0;
    virtual void muteAllChannels() = 0;
    virtual void unmuteAllChannels() = 0;
    virtual void clearSolo() = 0;
    // UI deklaruje, czy widok kanalow (oscyloskopy/VU) jest widoczny; kontroler wysyla komende do
    // silnika tylko przy zmianie.
    virtual void setChannelScopesVisible(bool visible) = 0;
    // Dlugosc wiersza wzorca w tickach VGM (44100 Hz); kontroler przelicza wzorzec w tle.
    virtual void setPatternRowTicks(std::uint32_t ticks) = 0;

    // --- Playlisty i ustawienia (E2). Domyslnie puste, by stare atrapy w testach sie kompilowaly. ---
    // Indeksy dotycza aktywnej playlisty.
    virtual void playEntry(std::size_t) {}
    virtual void playNext() {}                       // reczne "nastepny" (Off/All; One traktowane jak Off)
    virtual void playPrevious() {}                   // w pierwszych ~3 s poprzedni, pozniej poczatek utworu
    virtual void removeEntry(std::size_t) {}
    virtual void moveEntry(std::size_t /*from*/, std::size_t /*to*/) {}   // to = indeks docelowy
    virtual void shufflePlaylist() {}
    virtual void setRepeat(playlist::RepeatMode) {}
    virtual void selectPlaylist(std::size_t) {}
    virtual void createPlaylist(const std::string&) {}
    virtual void renamePlaylist(std::size_t, const std::string&) {}
    virtual void deletePlaylist(std::size_t) {}
    virtual void clearPlaylist() {}
    virtual void requestAddFolder() {}
    virtual void requestSelectFoldersRoot() {}
    virtual void setFoldersRoot(const std::filesystem::path&) {}
    virtual void requestImportM3u() {}
    virtual void requestExportM3u() {}
    virtual void cancelScan() {}
    virtual void applySettings(const settings::Settings&) {}
    virtual void downloadEntry(std::size_t) {}       // "pobierz mimo to": wpis w chmurze (czyta plik)
    virtual void dismissNotice() {}                  // takze potwierdzenie (needsAck)
    virtual void refreshAudioDevices() {}            // [E3] odswieza PlayerView::audioDevices (blokuje do ~100 ms)

    // [E4] Wybory z wbudowanej przegladarki plikow (pad). Sciezki sa dopiero WYBRANE przez uzytkownika; kontroler
    // sam waliduje je jak te z okna systemowego (rozszerzenia, UNC, skan folderu w tle).
    virtual void addPaths(std::vector<std::filesystem::path>) {}     // pliki i foldery -> aktywna playlista
    virtual void playFolderTrack(const std::vector<FolderTrackRef>& /*folderTracks*/, std::size_t /*index*/) {}
    virtual void addSingleTrackToPlaylist(const std::filesystem::path& /*path*/, std::uint16_t /*subtrack*/, bool /*explicitSubtrack*/) {}
    virtual void addTrackAsNewPlaylist(const std::filesystem::path& /*path*/, std::uint16_t /*subtrack*/, bool /*explicitSubtrack*/) {}
    virtual void requestExportTrackWav(const std::filesystem::path& /*path*/, std::uint16_t /*subtrack*/, bool /*explicitSubtrack*/) {}
    virtual void requestExportTrackMidi(const std::filesystem::path& /*path*/, std::uint16_t /*subtrack*/, bool /*explicitSubtrack*/) {}
    virtual void requestExportFolderWav(const std::filesystem::path& /*folder*/) {}
    virtual void requestExportFolderMidi(const std::filesystem::path& /*folder*/) {}
    virtual void requestMetaForPaths(std::vector<std::filesystem::path>) {}
    virtual void addFolderAsNewPlaylist(const std::filesystem::path&) {}
    virtual void loadFolderToActivePlaylist(const std::filesystem::path&) {}   // laduje folder wg ustawienia (zastap aktywna / osobne playlisty)
    virtual void loadM3uToPlaylist(const std::filesystem::path&) {}            // .m3u/.m3u8 -> osobna playlista o nazwie pliku
    virtual void loadFileToPlaylist(const std::filesystem::path&) {}           // .mo3 -> osobna playlista o nazwie pliku
    virtual void importM3uFile(const std::filesystem::path&) {}      // import M3U do aktywnej playlisty
    virtual void exportM3uFile(const std::filesystem::path&) {}      // zapis aktywnej playlisty (plik nie istnieje)
    virtual void inspectZipArchive(const std::filesystem::path&) {}  // rozpakowuje .zip w tle i pyta o instalacje
    virtual void confirmZipInstall() {}
    virtual void cancelZipInstall() {}
    virtual void requestAppUpdate() {}
};

} // namespace vgmplay::ui

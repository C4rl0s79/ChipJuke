// vgmplay - kontrakt: settings.hpp
// Ustawienia aplikacji (JSON), lokalizacja pliku (tryb przenosny) i zapis atomowy.
//
// WATEK: Settings to zwykla struktura (kopiuj do/od watkow wlasnorecznie). Funkcje plikowe sa
// BLOKUJACE - wolac z workera, nie z petli UI. toJson/fromJson sa czyste.
//
// Tryb przenosny: ustawienia leza OBOK .exe (settings.json), gdy ten katalog jest zapisywalny
// (proba utworzenia i usuniecia pliku tymczasowego); w przeciwnym razie %APPDATA%\vgmplay.
// STALA DECYZJA (nie ustawienie): pad nie steruje aplikacja, gdy okno nie ma fokusu
// (input::kGamepadWorksInBackground == false).
//
// Wartosci domyslne oznaczone [robocze] to propozycje do zmiany bez zmiany kontraktu.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "vgmplay/chips.hpp"
#include "vgmplay/core.hpp"
#include "vgmplay/format.hpp"   // Gd3Language
#include "vgmplay/i18n.hpp"     // Language
#include "vgmplay/input.hpp"    // Binding

namespace vgmplay::settings {

inline constexpr std::uint32_t kSettingsSchemaVersion = 1;

enum class Theme : std::uint8_t { Dark = 0, Light = 1 };
enum class ScopeMode : std::uint8_t { Master = 0, PerDevice = 1, PerChannel = 2 };  // pierwsze wydanie: tylko Master
enum class TrackerView : std::uint8_t { Notes = 0, Scopes = 1 };
// [dodatek E3] Wysokosc paska oscyloskopow kanalow (F4 / pad Select). JSON: "small"|"large"|"hidden".
enum class ScopeBar : std::uint8_t { Small = 0, Large = 1, Hidden = 2 };
// [dodatek E3] Tryb powtarzania playlisty; wartosci jak playlist::RepeatMode (Off=0, One=1, All=2).
// JSON: "off"|"one"|"all".
enum class Repeat : std::uint8_t { Off = 0, One = 1, All = 2 };
// Uklad glownego okna: Classic (domyslny: Playlista+Info po lewej), Compact (Playlista w gornej belce,
// wzorzec na cala szerokosc z 2-rzedowymi oscyloskopami par kanalow, Info obok dolnego oscyloskopu)
// lub PianoRoll (poziome tory nut z kolorowymi kartami kanalow i dolnym teczowym EQ LED).
// JSON: "classic"|"compact"|"pianoroll".
enum class UiLayout : std::uint8_t { Classic = 0, Compact = 1, PianoRoll = 2 };
// Tryb dolnego panelu master (oscyloskop / VU / widmo / analiza sygnalu / teczowy EQ LED).
// JSON: "oscilloscope"|"vu"|"spectrum"|"signal"|"rainbow_eq".
enum class MasterScopeView : std::uint8_t { Oscilloscope = 0, VuMeter = 1, Spectrum = 2, SignalAnalyzer = 3, RainbowEq = 4 };

struct AudioSettings {
    // Identyfikator urzadzenia (audio_out::DeviceEntry::id, UTF-8); pusty = domyslne systemowe.
    // [E3] Brak urzadzenia o tym id przy starcie -> domyslne + komunikat (ustawienie zostaje).
    std::string device;
    std::uint32_t bufferMs = 50;        // [robocze]
    std::uint32_t sampleRate = 48000;   // 0 = czestotliwosc urzadzenia
};

struct PlaybackSettings {
    std::uint32_t loopCount = 2;        // 0 = bez konca
    std::uint32_t fadeMs = 1000;
    float volume = 0.8f;                // liniowo 0..1 [robocze]
    // Decyzja uzytkownika 2026-11-23: utwory bez petli koncza sie bez wyciszania (Stop).
    NonLoopEnd nonLoopEnd = NonLoopEnd::Stop;
    std::vector<CoreChoice> cores;      // wybor rdzeni; brak = domyslne
    Repeat repeat = Repeat::Off;        // [dodatek E3] zapamietany tryb powtarzania (F6)
    LpfMode lpfMode = LpfMode::Off;     // wyjsciowy filtr dolnoprzepustowy: Off / Lo / High
    bool hpfFilter = false;             // wyjsciowy filtr gornoprzepustowy ~90 Hz (On / Off)
};

struct UiSettings {
    i18n::Language language = i18n::Language::Pl;        // [robocze: pozniej wg jezyka systemu]
    format::Gd3Language gd3Language = format::Gd3Language::En;
    Theme theme = Theme::Dark;
    float fontScale = 1.0f;             // 0.5 .. 3.0
    ScopeMode scopeMode = ScopeMode::Master;
    TrackerView trackerView = TrackerView::Notes;
    // Dlugosc wiersza wzorca w tickach VGM (44100 Hz); 2205 = 1/20 s (decyzja uzytkownika 2026-11-24).
    // Zakres po walidacji: 64 .. 44100.  [dodatek E2]
    std::uint32_t rowTicks = 2205;
    ScopeBar scopeBar = ScopeBar::Small;   // [dodatek E3]
    // [dodatek E3] pasek podpowiedzi przyciskow pada. [E4] Domyslnie WYLACZONY (decyzja uzytkownika po tescie E3):
    // pasek jest widoczny wylacznie przy wlaczonym ustawieniu (takze przy uzyciu pada).
    bool showButtonHints = false;
    UiLayout layout = UiLayout::Classic;
    MasterScopeView masterScopeView = MasterScopeView::Oscilloscope;
    // Osobna skala czcionki dla kazdego panelu (poziomo/desktop): 0.0 = Auto (1.0 w Classic, 0.67 w Compact), lub 0.50 .. 2.00.
    float fontScaleTransport = 0.0f;
    float fontScalePlaylist = 0.0f;
    float fontScaleTracker = 0.0f;
    float fontScaleInfo = 0.0f;
    // Osobna skala czcionki dla trybu portretowego (pionowego, H > W).
    float fontScaleTransportPortrait = 0.0f;
    float fontScalePlaylistPortrait = 0.0f;
    float fontScaleTrackerPortrait = 0.0f;
    float fontScaleInfoPortrait = 0.0f;
};

// Zachowanie przy kliknieciu folderu / grupy utworow (.m3u/.m3u8/.mo3) w panelu folderow.
enum class FolderClickMode : std::uint8_t { ReplaceActive = 0, SeparatePlaylists = 1 };

// [dodatek E3] Biblioteka / dostep do plikow.
struct LibrarySettings {
    // Zapamietana zgoda na sciezki UNC (serwer/udzial) w playlistach, M3U i sesji.
    // Efektywna wartosc = to || flaga --allow-network-paths (liczy aplikacja).
    // [E3-sec] fromJson NIE uzywa tej flagi z tego samego pliku do odblokowania session.trackPath:
    // UNC w trackPath honorowane tylko gdy parametr fromJson/loadSettings `allowNetworkPaths` == true
    // (flaga --allow-network-paths lub efektywna wartosc przekazana przez aplikacje).
    // URL i przestrzen urzadzen zawsze odrzucane.
    bool allowNetworkPaths = false;

    // [dodatek E4] Ostatnio uzywane foldery wbudowanej przegladarki plikow (UTF-8), najnowszy pierwszy,
    // maks. kMaxRecentFolders. Przegladarka startuje w pierwszym z nich i pokazuje je na gorze listy dyskow.
    // fromJson odrzuca wpisy niebezpieczne (URL, przestrzen urzadzen, UNC bez zgody - jak session.trackPath).
    static constexpr std::size_t kMaxRecentFolders = 8;
    std::vector<std::string> recentFolders;
    // Zapamietany katalog bazowy panelu folderow w panelu Playlisty (UTF-8; pusty = dyski / ostatnie).
    std::string quickFoldersRoot;
    FolderClickMode folderClickMode = FolderClickMode::ReplaceActive;
};

struct InputSettings {
    std::vector<input::Binding> bindings;   // pusty = domyslne wiazania aplikacji
    std::uint32_t repeatDelayMs = 400;      // [robocze]
    std::uint32_t repeatRateMs = 60;        // [robocze]
};

// Stan sesji do wznowienia przy starcie. [dodatek E2]
// Aktywna playlista i kursor zapisuje plik playlist (PlaylistModel::activeIndex + Playlist::cursor);
// tutaj tylko pozycja w utworze. trackPath sluzy weryfikacji: UI przywraca positionMs tylko wtedy,
// gdy sciezka biezacego wpisu kursora == trackPath (inaczej pozycja = 0).
struct SessionSettings {
    std::string trackPath;              // UTF-8, '/' jako separator; pusty = brak
    std::uint64_t positionMs = 0;
    std::uint16_t trackSubtrack = 0;    // 0-based indeks podsciezki dla formatow wielosciezkowych GME
};

struct Settings {
    std::uint32_t schemaVersion = kSettingsSchemaVersion;
    AudioSettings audio;
    PlaybackSettings playback;
    UiSettings ui;
    InputSettings input;
    SessionSettings session;            // [dodatek E2]
    LibrarySettings library;            // [dodatek E3]
};

// Zwraca ustawienia zwalidowane (clamp zakresow: fontScale, volume, bufferMs, repeat*).
// Nieznane pola ignoruje; brakujace = domyslne. schemaVersion > znany -> UnsupportedSchema;
// starszy -> migracja w gore. Zla skladnia -> ParseError.
// `warnings` (opcjonalne, dodatek E2): przyciete zakresy, pola o zlym typie, pominiete wiazania.
// `allowNetworkPaths` [dodatek E2-sec]: false (domyslnie) = session.trackPath w formie UNC jest
// odrzucane z Warning; URL i przestrzen urzadzen odrzucane zawsze. Parser ma limity: plik <= 4 MiB,
// zagniezdzenie JSON <= 8, <= 50000 wartosci (LimitExceeded).
[[nodiscard]] Result<Settings> fromJson(std::string_view json, std::vector<Warning>* warnings = nullptr,
                                        bool allowNetworkPaths = false);
[[nodiscard]] std::string toJson(const Settings& settings);   // UTF-8, deterministyczne

struct SettingsLocation {
    std::filesystem::path file;         // pelna sciezka settings.json
    bool portable = false;              // true = obok .exe
};
// exeDir: katalog pliku wykonywalnego. appDataDir: %APPDATA% (wstrzykiwane dla testow).
// appDataDir zaczynajacy sie od dwoch separatorow (UNC, \?\) jest ignorowany [E2-sec]: wynik jak dla pustego
// (settings.json obok exe, portable=false).
// [E5] Zmiana nazwy produktu na ChipJuke: katalog w %APPDATA% to "ChipJuke". Jesli go nie ma, a istnieje
// dawny "%APPDATA%\vgmplay" (prawdziwy katalog, nie dowiazanie), przenosi go pod nowa nazwe (rename).
// Zwraca true, gdy przeniesiono. Wolac (watek startowy) TYLKO wtedy, gdy ustawienia faktycznie pojda do %APPDATA%, czyli
// resolveSettingsLocation zwrocilo portable=false i plik pod appDataDir (main.cpp); w trybie przenosnym lub z --settings-dir
// nie wolac. Migracja nie zalezy od kolejnosci wzgledem resolveSettingsLocation (ta tylko liczy sciezke).
bool migrateLegacyAppDataDir(const std::filesystem::path& appDataDir);
[[nodiscard]] SettingsLocation resolveSettingsLocation(const std::filesystem::path& exeDir,
                                                       const std::filesystem::path& appDataDir);
[[nodiscard]] bool isDirectoryWritable(const std::filesystem::path& dir);

// Brak pliku -> domyslne ustawienia (NIE blad). Uszkodzony plik -> Error (wywolujacy
// zachowuje kopie .bad i uzywa domyslnych). Zapis atomowy: temp + rename, tworzy katalogi.
// Przy uszkodzonym pliku loadSettings sam zachowuje kopie `<plik>.bad` (oryginal zostaje).
[[nodiscard]] Result<Settings> loadSettings(const std::filesystem::path& file,
                                            std::vector<Warning>* warnings = nullptr,
                                            bool allowNetworkPaths = false);
[[nodiscard]] Result<void> saveSettings(const std::filesystem::path& file, const Settings& settings);

} // namespace vgmplay::settings

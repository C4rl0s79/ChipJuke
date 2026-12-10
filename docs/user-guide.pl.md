# ChipJuke — instrukcja użytkownika (PL)

> ChipJuke to niezależny projekt. Emulację układów zapewnia biblioteka libvgm (Valley Bell), wbudowana statycznie
> w `ChipJuke.exe`. Wcześniejsza robocza nazwa to *vgmplay*: ustawienia z `%APPDATA%\vgmplay` są przy pierwszym
> uruchomieniu przenoszone do `%APPDATA%\ChipJuke`.

ChipJuke to odtwarzacz muzyki chiptune (VGM / VGZ, S98, DRO, GYM, Commodore 64 SID, PlayStation 1 PSF / MINIPSF, moduły trackerowe MOD / XM / S3M / IT
oraz NSF, NSFE, SPC, GBS, HES, AY, KSS, SAP) w stylu trackera dla Windows. Wersja 1.3.0.
Licencja: GPL-2.0-only. Angielski opis projektu: [README.md](../README.md).

## Wymagania

- Windows 10 22H2 lub nowszy, 64-bitowy.
- Karta graficzna ze sterownikiem Direct3D 11 oraz urządzenie wyjściowe audio.
- Nic nie trzeba instalować: jeden plik `ChipJuke.exe`, bez dodatkowych DLL i bez pakietu Visual C++ Redistributable.

## Instalacja (wersja przenośna)

1. Pobierz `ChipJuke-<wersja>-win64.zip`.
2. Opcjonalnie sprawdź sumę: `Get-FileHash ChipJuke-<wersja>-win64.zip -Algorithm SHA256` (PowerShell) — wynik musi
   być taki jak w `SHA256SUMS.txt`.
3. Rozpakuj ZIP w dowolnym miejscu (np. `D:\Narzedzia\ChipJuke`) i uruchom `ChipJuke.exe`.

Nie ma instalatora. Odinstalowanie to usunięcie folderu (oraz `%APPDATA%\ChipJuke`, jeśli powstał).
W folderze `samples\` są krótkie, syntetyczne pliki testowe z generatora projektu (to nie są rippy z gier).

## Uruchamianie

```
ChipJuke.exe [opcje] [plik.vgm|plik.sid|plik.xm|...|folder ...]
```

- bez argumentów: wraca ostatnia sesja (playlisty, utwór, pozycja) — w pauzie;
- plik: zostaje dodany do aktywnej playlisty i od razu gra;
- folder: wszystkie pliki z folderu są dodawane (skan w tle);
- pliki i foldery można też przeciągnąć na okno albo dodać przez Ctrl+O / Ctrl+Shift+O.

| Opcja | Znaczenie |
|---|---|
| `--pl` | start z interfejsem po polsku (F2 przełącza PL/EN w trakcie) |
| `--settings-dir=<katalog>` | własny katalog ustawień, playlist i pamięci metadanych |
| `--allow-network-paths` | dopuszcza ścieżki sieciowe `\\serwer\...` w playlistach (domyślnie odrzucane) |
| `--no-autoplay` | po załadowaniu nie startuje odtwarzania |
| `--null-audio` | bez dźwięku (testy / CI) |
| `--diag` | start z nakładką diagnostyczną (jak F12) |
| `--row-ticks=N` | długość wiersza wzorca w tickach 44100 Hz (735 = 1/60 s) |
| `--scopes-large` / `--scopes-hidden` | startowa wysokość paska oscyloskopów |

Opcje `--fake-channel-scopes` i `--fake-pattern` służą tylko do diagnostyki.

## Gdzie zapisywane są ustawienia

Pliki `settings.json`, `playlists.json` i `library-cache.json` leżą **obok `ChipJuke.exe`**, jeśli ten folder
jest zapisywalny (tryb przenośny; nie trzeba żadnego pliku-znacznika). W przeciwnym razie (np. rozpakowanie do
`C:\Program Files`) trafiają do `%APPDATA%\ChipJuke`. Flaga `--settings-dir=<katalog>` ma pierwszeństwo.
Uszkodzony plik ustawień jest zachowywany jako kopia `.bad`, a program startuje z ustawieniami domyślnymi.

## Okno programu

Cztery panele: **Transport** (przyciski, pozycja, głośność; w układzie Kompaktowym dodatkowo wektoroskop, mini-widmo i szybkie przyciski `LPF`/`F10`/pętla), **Wzorzec** (oscyloskopy kanałów, VU i siatka nut),
**Playlista i Katalog** (rozdzielona przeglądarka folderów z natychmiastowym odsłuchem utworów katalogu oraz właściwa playlista z prawym kliknięciem „Dodaj do playlisty” i filtrem `Ctrl+F`) oraz **Info** (GD3 i dane pliku). Dolny panel analizatora master pozwala przełączać tryb: **Oscyloskop**, **VU**, **Widmo** i **Sygnał**. Między panelami przełączasz Tab / Shift+Tab (pad: RB / LB). W `F10` możesz wybrać układ **Klasyczny** lub **Kompaktowy** oraz osobną skalę czcionki dla każdego panelu.

Wzorzec pokazuje prawdziwe nuty, instrumenty i głośności odczytane z rejestrów układów dźwiękowych. Nuty są
dekodowane dla: SN76489, YM2612 (+DAC), YM2151, YM2203, YM2608 (OPNA), YM2610/B (OPNB), YM2413 / VRC7, YM3812/YM3526, Y8950, YMF262, AY8910, Game Boy DMG, HuC6280 (PC Engine), Atari POKEY, Konami SCC (K051649), NES APU/FDS/VRC6/N163/5B/MMC5, SNES S-DSP (SPC),
OKIM6295, OKIM6258, C140, K054539, K053260, SegaPCM, QSound, GA20. Dla układów PCM nuta jest względna (ta sama próbka
i tempo = ta sama nuta). Pozostałe układy mają kolumnę „...” z podpisem n/a, a dźwięk gra normalnie.

OPL4 (YMF278B, Moonsound) potrzebuje ROM-u próbek Yamahy `yrw801.rom` dla wbudowanych instrumentów. Program go nie
zawiera — połóż własną kopię obok `ChipJuke.exe` albo obok utworu. Bez niego panel Info pokazuje ostrzeżenie, a
instrumenty z ROM-u są ciche.

## Obsługiwane formaty

| Format | Rozszerzenia | Uwagi |
|---|---|---|
| VGM / VGZ | `.vgm`, `.vgz`, `.vgm.gz` | libvgm, wszystkie układy z listy wyżej |
| S98 | `.s98` | PC-98 i inne japońskie komputery (FM / PSG); libvgm |
| DRO | `.dro` | zapis DOSBox dla AdLib / Sound Blaster (OPL2 / dual OPL2 / OPL3); libvgm |
| GYM / GYMX | `.gym` | Sega Mega Drive (YM2612 + SN76489), także spakowany GYMX; libvgm |
| SID | `.sid`, `.psid`, `.rsid` | Commodore 64, PSID / RSID v1–v4, do 3 układów SID; libsidplayfp |
| PSF (PlayStation 1) | `.psf`, `.minipsf` (+ `.psflib`) | Sony PlayStation 1 (MIPS R3000A + 24-głosowy Sony SPU); libupse |
| Moduły trackerowe | `.mod`, `.xm`, `.s3m`, `.it`, `.mptm`, `.med`, `.mo3`, `.669`, `.okt`, `.umx` i ok. 30 innych | libopenmpt |
| Game Music Emu | `.nsf`, `.nsfe`, `.spc`, `.gbs`, `.hes`, `.ay`, `.kss`, `.sap` | libgme |

Pliki VGM, S98, DRO, GYM, SID, PSF, formaty Game Music Emu oraz MOD / XM / S3M / IT / MPTM można też otworzyć spakowane
gzipem (np. `.sid.gz`, `.psf.gz`, `.xm.gz`, `.s98.gz`). Okno Ctrl+O ma osobne
filtry dla VGM / S98 / DRO / GYM, SID, PlayStation PSF, Game Music Emu i modułów trackerowych.

**S98, DRO, GYM.** Grają przez te same rdzenie co VGM, więc Wzorzec pokazuje nuty układów FM, OPL i PSG, a wyciszanie
kanałów działa tak samo. Pliki nie mają podutworów. Przed odtworzeniem program sprawdza plik (nagłówek, tablicę układów,
długość danych, rozmiar po rozpakowaniu GYMX) i odrzuca uszkodzone zamiast przekazywać je do emulatora.

**SID (Commodore 64).** Każdy układ SID ma 4 kanały: *Voice 1*, *Voice 2*, *Voice 3* i *Digi* (próbki odtwarzane przez
rejestr głośności). Utwory z 2 lub 3 układami (2SID / 3SID) mają po 4 kanały na układ. Wzorzec pokazuje nuty i kształt fali.
Wyciszenie kanału słychać z opóźnieniem ok. 4 ms. Plik SID nie zawiera długości utworu, więc każdy podutwór gra
2 min 30 s. Pliki z wieloma podutworami rozwijają się na playliście w osobne pozycje (`plik.sid#N`). Nieobsługiwane:
utwory RSID wymagające BASIC-a C64 oraz PSID w formacie Compute! MUS. Tytuły z pliku są konwertowane z Windows-1252.

**Moduły trackerowe.** Wzorzec pokazuje prawdziwy pattern modułu: nuty, instrumenty, głośność, efekty i `===`.
Każdy kanał modułu można wyciszyć lub wybrać solo; moduły z więcej niż 32 kanałami są dzielone na grupy po 32.
Długość i pętla (skok `Bxx` lub pozycja restartu) są odczytywane z modułu. Moduły z kilkoma podutworami rozwijają się
na playliście jak NSF. Formaty Amigi (MOD) grają z emulacją filtra Amigi.

**PSF (PlayStation 1).** Obsługuje samodzielne pliki `.psf` oraz pary `.minipsf` + `.psflib` (tagi `_lib` oraz `_lib2`..`_lib9`,
szukane wyłącznie w tym samym katalogu co `.minipsf`, z blokadą ścieżek wychodzących poza katalog i dowiązań symbolicznych).
Wzorzec pokazuje nuty, instrumenty (adresy próbek ADPCM) i głośność wszystkich 24 głosów Sony SPU, a każdy z 24 głosów
można indywidualnie wyciszyć lub wybrać solo. Metadane (`title`, `artist`, `game`, `year`, `length`, `fade`, `volume`,
`_refresh`) są odczytywane z sekcji `[TAG]`. Obsługiwany jest wyłącznie PlayStation 1 PSF (`PSF\x01`); PSF2 (`0x02`) nie jest obsługiwany.

## Sterowanie — klawiatura

Wszystkie przypisania można zmienić w Ustawieniach (F10 → Przypisania...).

| Klawisz | Działanie |
|---|---|
| Spacja | play / pauza |
| Esc | stop (albo zamknięcie komunikatu / cofnięcie) |
| P / N | poprzedni / następny utwór |
| Tab / Shift+Tab | następny / poprzedni panel |
| Lewo / Prawo (Transport) | przewijanie ±5 s |
| Góra / Dół (Transport) | głośność |
| + / − | krótszy / dłuższy wiersz wzorca (1/120 … 1/10 s) |
| Lewo / Prawo (Wzorzec) | wybór kanału |
| M lub Enter, S | wyciszenie / solo wybranego kanału |
| 1…9, 0 oraz Shift+1…0 | wyciszenie / solo kanałów 1…10 |
| U / C / R | włącz wszystkie / wyczyść solo / reset obu |
| Góra / Dół, Enter, Delete (Playlista) | wybór, odtwarzanie, usunięcie wpisu (Ctrl+Góra/Dół przenosi) |
| Lewo / Prawo (Playlista) | inna playlista |
| Ctrl+O / Ctrl+Shift+O | dodaj pliki / dodaj folder |
| Ctrl+F | filtruj utwory w katalogu i aktywnej playliście (`Esc` czyści) |
| Ctrl+I / Ctrl+E | import / eksport M3U |
| F2 | język interfejsu PL/EN |
| F3 | pola GD3 angielskie / japońskie |
| F4 | pasek oscyloskopów: mały / duży / ukryty |
| F6 / F7 | powtarzanie Off/All/One / losowanie |
| F8 / F9 / Shift+Delete | nowa / zmień nazwę / usuń playlistę |
| F10 | Ustawienia |
| F12 | diagnostyka (FPS, WASAPI, bufor, underruny) |

Mysz: klik w pasek pozycji przewija, suwak ustawia głośność, kółko przewija panele, dwuklik w playliście odtwarza
wpis, prawy klik otwiera menu wpisu, przeciągnięcie plików lub folderów na okno dodaje je do playlisty.

## Sterowanie — pad

Układ Xbox (SDL mapuje inne pady na te same pozycje). Pad działa tylko, gdy okno ma fokus. Cały program da się
obsłużyć padem; wyraźna ramka pokazuje fokus, a pasek podpowiedzi na dole (wyłączany w Ustawieniach) — przyciski.

| Pad | Działanie |
|---|---|
| D-pad / lewy drążek | nawigacja (z autopowtarzaniem) |
| A / B | potwierdź / wstecz (B zawsze cofa) |
| X | solo (Wzorzec) / usuń wpis (Playlista, z potwierdzeniem) |
| Y | menu wpisu / ustawienia |
| Start | play / pauza |
| LB / RB | poprzedni / następny panel |
| LT / RT albo L3 / R3 | poprzedni / następny utwór |
| prawy drążek góra/dół | strona w górę / w dół |
| Select | wysokość paska oscyloskopów |

Pozycje otwierające okna systemowe (dodawanie plików lub folderu, import/eksport M3U) wymagają klawiatury lub myszy.

## Ustawienia (F10)

Podzielone na zakładki (**Wszystkie**, **Audio**, **Wygląd**, **Biblioteka**, przełączane kliknięciem lub `LB`/`RB`): pętle, wyciszenie na końcu, zachowanie utworów bez pętli, głośność, **rdzeń YM2151** (`MAME` / `Nuked OPM`), **ciepły filtr analogowy (`LPF`)**, język interfejsu, język GD3, długość wiersza wzorca, **układ okna** (Klasyczny / Kompaktowy), skala czcionek paneli, **folder główny biblioteki** (wybierany oknem wyboru folderu lub przeglądarką pada), **urządzenie audio** (Lewo/Prawo wybiera, A odświeża listę; gdy urządzenia brak — używane jest domyślne z komunikatem i automatycznym ponawianiem), **ścieżki sieciowe** (włączenie z potwierdzeniem), podpowiedzi przycisków oraz **Przypisania...**. Ustawienia zapamiętują się między uruchomieniami.

## Ścieżki sieciowe

Domyślnie ścieżki sieciowe (`\\serwer\udział\...`) są wyłączone (opcja `--allow-network-paths` albo przełącznik
w Ustawieniach). Dostęp do serwera może wysłać do niego dane logowania Windows, dlatego program nie łączy się z siecią
bez zgody. Dotyczy to też wbudowanej przeglądarki plików:

- **dyski zmapowane na udział sieciowy** (`net use Z: \\serwer\udział`) są na liście dysków wyszarzone z podpisem
  „sieciowy - włącz ścieżki sieciowe w Ustawieniach” i nie da się do nich wejść (ani przez „ostatnie foldery”);
- **dowiązania symboliczne i junctions**, których cel to ścieżka sieciowa, są pokazane jako zablokowane; program nie
  otwiera ich celu (nie podąża za dowiązaniem) i nie wchodzi do takiego folderu. Wejście w dowiązanie rozwiązuje cel
  bez kontaktu z siecią; dowiązanie do pliku w sieci jest pomijane na liście;
- zmiana ustawienia działa od następnego otwarcia folderu, bez restartu.

Ograniczenie: zapisane ścieżki (playlisty, sesja) są sprawdzane tekstowo, więc litera dysku zmapowana na sieć albo
utworzona przez `subst` jest dla nich zwykłą ścieżką lokalną. Pliki podane z takiej litery (wiersz poleceń, przeciągnięcie
na okno) zostaną otwarte; blokada obejmuje przeglądarkę plików. Aby całkiem wyłączyć sieć, nie mapuj udziałów
na litery dysków używane z programem.

## Znane ograniczenia

- Układy bez dekodera nut pokazują kolumnę n/a (dźwięk nie jest dotknięty).
- „Brak nut” przy grającym kanale to zwykle wybrzmiewanie po zwolnieniu klawisza (długi release instrumentu) —
  wzorzec tego nie pokazuje.
- Przełączania urządzenia WASAPI i podłączania pada w trakcie pracy nie testowano automatycznie na prawdziwym
  sprzęcie.
- W wąskim oknie fokus pada może stanąć na ukrytym przycisku paska wzorca.
- Otwieraj wyłącznie zaufane pliki VGM/VGZ. Parser jest utwardzony i fuzzowany.
- Część rdzeni libvgm ma niejasną licencję upstream (zob. `licenses\libvgm-audit.md`).

## Licencje i kod źródłowy

ChipJuke jest na licencji GPL-2.0-only (plik `LICENSE`). Składniki zewnętrzne: `THIRD_PARTY_NOTICES.md` i folder
`licenses\`. Kod źródłowy odpowiadający tej binarce: plik `SOURCE.txt` (adres repozytorium i commit).

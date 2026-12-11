// vgmplay - kontrakt: zip_extract.hpp
// Bezpieczne rozpakowywanie archiwow .zip (Store / Deflate przez zlib) do katalogu roboczego
// oraz instalacja do katalogu kolekcji. Wywolywane w watku roboczym (nie blokuje UI).
#pragma once

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <string>

namespace vgmplay::loader {

struct ZipExtractResult {
    bool ok = false;
    bool cancelled = false;
    std::string error;
    std::filesystem::path stagingDir;
    std::size_t musicFiles = 0;
    std::size_t totalFiles = 0;
};

// Zwraca true dla plikow z rozszerzeniem .zip (bez wzgledu na wielkosc liter).
bool isZipExtension(const std::filesystem::path& path);

// Tworzy bezpieczna nazwe podkatalogu kolekcji na podstawie nazwy pliku .zip (bez rozszerzenia).
std::string sanitizeArchiveFolderName(const std::filesystem::path& zipPath);

// Rozpakowuje plik .zip do stagingDir, liczy pliki muzyczne (format::isSupportedExtension)
// i splaszcza pojedynczy katalog glowny archiwum. W razie bledu lub braku muzyki sprzata stagingDir.
ZipExtractResult extractZipToStaging(const std::filesystem::path& zipPath,
                                     const std::filesystem::path& stagingDir,
                                     const std::atomic<bool>* cancel = nullptr);

// Przenosi rozpakowany katalog ze stagingDir do targetDir (z fallbackiem na copy+remove miedzy dyskami).
bool installStagedZip(const std::filesystem::path& stagingDir,
                      const std::filesystem::path& targetDir,
                      std::string& error);

// Usuwa katalog tymczasowy (bez rzucania wyjatkow).
void cleanupStagingDir(const std::filesystem::path& stagingDir) noexcept;

} // namespace vgmplay::loader

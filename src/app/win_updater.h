#pragma once

#include <string>

namespace vgmplay::app {

// Sprawdza najnowsze wydanie na GitHub Releases (win64.zip), pobiera i uruchamia
// skrypt podmieniajacy ChipJuke.exe po zamknieciu aplikacji (zachowuje ustawienia).
void startWindowsUpdateCheck();
[[nodiscard]] bool isWindowsUpdateBusy();
[[nodiscard]] std::string windowsUpdateStatus();
[[nodiscard]] bool windowsUpdateWantsQuit();

} // namespace vgmplay::app

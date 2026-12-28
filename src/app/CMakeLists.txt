# Modul: app - AppController (biblioteka, linkowana tez przez testy) + plik wykonywalny vgmplay.
# Dopisuj zrodla i zaleznosci tylko w tym pliku.
add_library(vgmplay_app STATIC
    app_controller.cpp
    app_playlists.cpp
    exporter.cpp
    io_worker.cpp
    win_updater.cpp
)
add_library(vgmplay::app ALIAS vgmplay_app)
target_include_directories(vgmplay_app PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# fs_util.hpp (zapis bez nadpisywania, UTF-8) to wewnetrzny naglowek modulu settings.
target_include_directories(vgmplay_app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../settings)
target_link_libraries(vgmplay_app PUBLIC
    vgmplay::options
    vgmplay::ui
    vgmplay::loader
    vgmplay::chipstate
    vgmplay::engine
    vgmplay::playlist
    vgmplay::library
    vgmplay::settings
    vgmplay::audio_out)
if(WIN32)
    target_link_libraries(vgmplay_app PRIVATE winhttp)
endif()

if(ANDROID)
    # SDL3 SDLActivity laduje biblioteke natywna o nazwie "main" (libmain.so).
    add_library(main SHARED
        main_android.cpp
    )
    target_include_directories(main PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(main PRIVATE
        vgmplay::app
        imgui::imgui
        SDL3::SDL3
        GLESv3 EGL android log aaudio OpenSLES)
else()
    add_executable(vgmplay
        main.cpp
        file_dialog.cpp
        app.rc
    )
    target_include_directories(vgmplay PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    # Nazwa produktu: ChipJuke (cel CMake i przestrzen nazw w kodzie pozostaja "vgmplay").
    set_target_properties(vgmplay PROPERTIES OUTPUT_NAME "ChipJuke")
    target_link_libraries(vgmplay PRIVATE
        vgmplay::app
        imgui::imgui
        SDL3::SDL3
        d3d11 dxgi d3dcompiler shell32 ole32 windowscodecs)
    set_property(SOURCE app.rc APPEND PROPERTY OBJECT_DEPENDS
        "${CMAKE_SOURCE_DIR}/assets/fonts/BIZUDGothic-Regular.ttf"
        "${CMAKE_CURRENT_SOURCE_DIR}/chipjuke.ico")

    if(MSVC)
        # Release: podsystem WINDOWS (bez konsoli); Debug: CONSOLE (logi na stderr).
        # Wlasne main() zamiast WinMain => jawny punkt wejscia.
        target_link_options(vgmplay PRIVATE
            "$<IF:$<CONFIG:Debug>,/SUBSYSTEM:CONSOLE,/SUBSYSTEM:WINDOWS>"
            /ENTRY:mainCRTStartup)
    endif()

    install(TARGETS vgmplay RUNTIME DESTINATION .)
    install(FILES "${CMAKE_SOURCE_DIR}/assets/fonts/OFL.txt"
            DESTINATION licenses RENAME BIZUDGothic-OFL.txt)
endif()

# Modul: chipstate (wzorzec w stylu trackera z zapisow rejestrow; bez libvgm).
# Dopisuj zrodla i zaleznosci tylko w tym pliku.
add_library(vgmplay_chipstate STATIC
    chip_layout.cpp
    dec_fm.cpp
    dec_nes.cpp
    dec_oki.cpp
    dec_opl.cpp
    dec_pcm.cpp
    dec_psg.cpp
    gme_pattern.cpp
    mpt_pattern.cpp
    pattern.cpp
    psf_pattern.cpp
    sid_pattern.cpp
)
add_library(vgmplay::chipstate ALIAS vgmplay_chipstate)
target_include_directories(vgmplay_chipstate PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
# Tabela dlugosci komend (src/format/cmdtable.hpp) - wspolna z pre-skanem; tylko naglowek, prywatnie.
target_include_directories(vgmplay_chipstate PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../format)
target_link_libraries(vgmplay_chipstate PUBLIC vgmplay::options vgmplay::format)
target_link_libraries(vgmplay_chipstate PRIVATE gme::gme libopenmpt::libopenmpt sidplayfp_static upse_static)
target_compile_definitions(vgmplay_chipstate PRIVATE BLARGG_LITTLE_ENDIAN=1)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    # libgme jest budowane z -fno-rtti; StepBuffer dziedziczy z Multi_Buffer.
    set_source_files_properties(gme_pattern.cpp PROPERTIES COMPILE_OPTIONS "-fno-rtti")
endif()

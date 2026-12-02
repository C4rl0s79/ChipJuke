# Statyczne cele CMake dla submodulow external/libresidfp (GPL-2.0+) i external/libsidplayfp (GPL-2.0+).
# Nie modyfikujemy zadnego pliku w katalogach external/; naglowki konfiguracyjne (config.h, sidversion.h,
# siddefs-fp.h) generujemy do katalogu builda, a prekompilowane sterowniki 6502 (.bin z oficjalnej paczki
# wydania v3.1.2) udostepniamy z cmake/libsidplayfp/.

if(NOT EXISTS "${CMAKE_SOURCE_DIR}/external/libresidfp/src/SID.cpp")
    message(FATAL_ERROR
        "Brak external/libresidfp. Uruchom: git submodule update --init --recursive")
endif()
if(NOT EXISTS "${CMAKE_SOURCE_DIR}/external/libsidplayfp/src/player.cpp")
    message(FATAL_ERROR
        "Brak external/libsidplayfp. Uruchom: git submodule update --init --recursive")
endif()

set(_residfp_src_dir "${CMAKE_SOURCE_DIR}/external/libresidfp/src")
set(_sidplay_src_dir "${CMAKE_SOURCE_DIR}/external/libsidplayfp/src")
set(_residfp_gen_dir "${CMAKE_BINARY_DIR}/generated/residfp_inc")
set(_sidplay_gen_dir "${CMAKE_BINARY_DIR}/generated/sidplayfp_inc")

# --- Konfiguracja libresidfp (v1.3.0) ---
set(RESIDFP_BRANCH_HINTS 0)
set(HAVE_BUILTIN_EXPECT 0)
set(PACKAGE_VERSION "1.3.0")
set(RESIDFP_INLINING 1)
set(RESIDFP_INLINE "inline")
set(LIB_MAJOR 1)
set(LIB_MINOR 3)
set(LIB_LEVEL 0)
configure_file("${_residfp_src_dir}/siddefs-fp.h.in" "${_residfp_gen_dir}/siddefs-fp.h" @ONLY)
configure_file("${_residfp_src_dir}/residfp/sidversion.h.in" "${_residfp_gen_dir}/residfp/sidversion.h" @ONLY)

file(WRITE "${_residfp_gen_dir}/priv/config.h" [=[
#pragma once
#define PACKAGE "libresidfp"
#define PACKAGE_NAME "libresidfp"
#define PACKAGE_VERSION "1.3.0"
#define VERSION "1.3.0"
#define HAVE_CXX11 1
#define HAVE_CXX14 1
#define HAVE_CXX17 1
#define HAVE_CXX20 1
]=])

add_library(residfp_static STATIC
    "${_residfp_src_dir}/Dac.cpp"
    "${_residfp_src_dir}/EnvelopeGenerator.cpp"
    "${_residfp_src_dir}/ExternalFilter.cpp"
    "${_residfp_src_dir}/Filter.cpp"
    "${_residfp_src_dir}/Filter6581.cpp"
    "${_residfp_src_dir}/Filter8580.cpp"
    "${_residfp_src_dir}/FilterModelConfig.cpp"
    "${_residfp_src_dir}/FilterModelConfig6581.cpp"
    "${_residfp_src_dir}/FilterModelConfig8580.cpp"
    "${_residfp_src_dir}/Integrator6581.cpp"
    "${_residfp_src_dir}/Integrator8580.cpp"
    "${_residfp_src_dir}/OpAmp.cpp"
    "${_residfp_src_dir}/SID.cpp"
    "${_residfp_src_dir}/Spline.cpp"
    "${_residfp_src_dir}/State.cpp"
    "${_residfp_src_dir}/WaveformCalculator.cpp"
    "${_residfp_src_dir}/WaveformGenerator.cpp"
    "${_residfp_src_dir}/resample/SincResampler.cpp"
    "${_residfp_src_dir}/version.cc"
    "${_residfp_src_dir}/residfp/residfp.cpp"
)
target_include_directories(residfp_static
    SYSTEM PUBLIC
        "${_residfp_gen_dir}"
        "${_residfp_src_dir}"
    PRIVATE
        "${_residfp_gen_dir}/priv"
)
target_compile_features(residfp_static PRIVATE cxx_std_20)
target_compile_definitions(residfp_static PRIVATE HAVE_CONFIG_H=1 WIN32_LEAN_AND_MEAN NOMINMAX _USE_MATH_DEFINES)
if(MSVC)
    target_compile_options(residfp_static PRIVATE /W0 /utf-8 /EHsc /Zc:__cplusplus)
endif()

# --- Konfiguracja libsidplayfp (v3.1.2) ---
set(LIB_MAJOR 3)
set(LIB_MINOR 1)
set(LIB_LEVEL 2)
set(HAVE_BUILTIN_EXPECT 0)
configure_file("${_sidplay_src_dir}/sidplayfp/sidversion.h.in" "${_sidplay_gen_dir}/sidplayfp/sidversion.h" @ONLY)
configure_file("${_sidplay_src_dir}/builders/sidlite-builder/sidlite/sl_defs.h.in" "${_sidplay_gen_dir}/priv/sl_defs.h" @ONLY)

file(WRITE "${_sidplay_gen_dir}/priv/config.h" [=[
#pragma once
#define PACKAGE "libsidplayfp"
#define PACKAGE_NAME "libsidplayfp"
#define PACKAGE_TARNAME "libsidplayfp"
#define PACKAGE_STRING "libsidplayfp 3.1.2"
#define PACKAGE_VERSION "3.1.2"
#define PACKAGE_BUGREPORT ""
#define PACKAGE_URL "https://github.com/libsidplayfp/libsidplayfp/"
#define VERSION "3.1.2"
#define HAVE_CXX11 1
#define HAVE_CXX14 1
#define HAVE_CXX17 1
#define HAVE_CXX20 1
#define HAVE_RESIDFP 1
#define HAVE_STDINT_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_INT8_T 1
#define HAVE_INT16_T 1
#define HAVE_INT32_T 1
#define HAVE_UINT8_T 1
#define HAVE_UINT16_T 1
#define HAVE_UINT32_T 1
#define SIZEOF_SHORT 2
#define SIZEOF_INT 4
]=])

# Publiczne sciezki naglowkow builderow jak po `make install`: <sidplayfp/builders/residfp.h> i <sidplayfp/builders/sidlite.h>.
file(WRITE "${_sidplay_gen_dir}/sidplayfp/builders/residfp.h"
    "#pragma once\n#include \"builders/residfp-builder/residfp.h\"\n")
file(WRITE "${_sidplay_gen_dir}/sidplayfp/builders/sidlite.h"
    "#pragma once\n#include \"builders/sidlite-builder/sidlite.h\"\n")

add_library(sidplayfp_static STATIC
    "${_sidplay_src_dir}/EventScheduler.cpp"
    "${_sidplay_src_dir}/player.cpp"
    "${_sidplay_src_dir}/psiddrv.cpp"
    "${_sidplay_src_dir}/reloc65.cpp"
    "${_sidplay_src_dir}/simpleMixer.cpp"
    "${_sidplay_src_dir}/sidemu.cpp"
    "${_sidplay_src_dir}/c64/c64.cpp"
    "${_sidplay_src_dir}/c64/mmu.cpp"
    "${_sidplay_src_dir}/c64/VIC_II/mos656x.cpp"
    "${_sidplay_src_dir}/c64/CPU/mos6510.cpp"
    "${_sidplay_src_dir}/c64/CPU/mos6510debug.cpp"
    "${_sidplay_src_dir}/c64/CIA/interrupt.cpp"
    "${_sidplay_src_dir}/c64/CIA/mos652x.cpp"
    "${_sidplay_src_dir}/c64/CIA/SerialPort.cpp"
    "${_sidplay_src_dir}/c64/CIA/timer.cpp"
    "${_sidplay_src_dir}/c64/CIA/tod.cpp"
    "${_sidplay_src_dir}/sidplayfp/sidplayfp.cpp"
    "${_sidplay_src_dir}/sidplayfp/sidbuilder.cpp"
    "${_sidplay_src_dir}/sidplayfp/SidConfig.cpp"
    "${_sidplay_src_dir}/sidplayfp/SidInfo.cpp"
    "${_sidplay_src_dir}/sidplayfp/SidTune.cpp"
    "${_sidplay_src_dir}/sidplayfp/SidTuneInfo.cpp"
    "${_sidplay_src_dir}/sidtune/MUS.cpp"
    "${_sidplay_src_dir}/sidtune/p00.cpp"
    "${_sidplay_src_dir}/sidtune/prg.cpp"
    "${_sidplay_src_dir}/sidtune/PSID.cpp"
    "${_sidplay_src_dir}/sidtune/SidTuneBase.cpp"
    "${_sidplay_src_dir}/sidtune/SidTuneTools.cpp"
    "${_sidplay_src_dir}/utils/iniParser.cpp"
    "${_sidplay_src_dir}/utils/SidDatabase.cpp"
    "${_sidplay_src_dir}/builders/residfp-builder/residfp-builder.cpp"
    "${_sidplay_src_dir}/builders/residfp-builder/residfp-emu.cpp"
    "${_sidplay_src_dir}/builders/sidlite-builder/sidlite-builder.cpp"
    "${_sidplay_src_dir}/builders/sidlite-builder/sidlite-emu.cpp"
    "${_sidplay_src_dir}/builders/sidlite-builder/sidlite/ADSR.cpp"
    "${_sidplay_src_dir}/builders/sidlite-builder/sidlite/Filter.cpp"
    "${_sidplay_src_dir}/builders/sidlite-builder/sidlite/SID.cpp"
    "${_sidplay_src_dir}/builders/sidlite-builder/sidlite/WavGen.cpp"
)
target_include_directories(sidplayfp_static
    SYSTEM PUBLIC
        "${_sidplay_gen_dir}"
        "${_sidplay_src_dir}"
    PRIVATE
        "${_sidplay_gen_dir}/priv"
        "${CMAKE_SOURCE_DIR}/cmake/libsidplayfp"
        "${_sidplay_src_dir}/sidtune"
        "${_sidplay_src_dir}/builders/residfp-builder"
        "${_sidplay_src_dir}/builders/sidlite-builder"
        "${_sidplay_src_dir}/builders/sidlite-builder/sidlite"
)
target_link_libraries(sidplayfp_static PUBLIC residfp_static)
target_compile_features(sidplayfp_static PRIVATE cxx_std_20)
target_compile_definitions(sidplayfp_static PRIVATE HAVE_CONFIG_H=1 WIN32_LEAN_AND_MEAN NOMINMAX _USE_MATH_DEFINES)
if(MSVC)
    target_compile_options(sidplayfp_static PRIVATE /W0 /utf-8 /EHsc /Zc:__cplusplus)
endif()

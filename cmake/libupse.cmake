# Statyczny cel CMake dla submodulu external/libupse (commit 0cc4884, GPL-2.0).
# Kompilujemy WYLACZNIE rdzen emulacji PlayStation 1 (MIPS R3000A + HLE BIOS + DMA +
# liczniki + 24-glosowy P.E.Op.S. SPU). Celowo pomijamy wlasny parser xSF/PSF z libupse
# (upse_container_xsf.c, upse_loader*.c, upse_module.c, upse_filesystem.c, upse_eventloop.c) —
# walidacje kontenera xSF, dekompresje zlib z limitami i bezpieczne ladowanie _lib/_lib2..9
# wykonuje nasz kod C++20 w vgmplay::format i vgmplay::loader.

if(NOT EXISTS "${CMAKE_SOURCE_DIR}/external/libupse/upse_r3000_abstract.c")
    message(FATAL_ERROR
        "Brak external/libupse. Uruchom: git submodule update --init --recursive")
endif()

set(_upse_src_dir "${CMAKE_SOURCE_DIR}/external/libupse")

add_library(upse_static STATIC
    "${_upse_src_dir}/upse_bios_manager.c"
    "${_upse_src_dir}/upse_ps1_bios_base.c"
    "${_upse_src_dir}/upse_ps1_counters.c"
    "${_upse_src_dir}/upse_ps1_dma_manager.c"
    "${_upse_src_dir}/upse_ps1_executive.c"
    "${_upse_src_dir}/upse_ps1_gpu.c"
    "${_upse_src_dir}/upse_ps1_hal.c"
    "${_upse_src_dir}/upse_ps1_memory_manager.c"
    "${_upse_src_dir}/upse_ps1_spu_adsr_filter.c"
    "${_upse_src_dir}/upse_ps1_spu_base.c"
    "${_upse_src_dir}/upse_ps1_spu_dma_handler.c"
    "${_upse_src_dir}/upse_ps1_spu_lowpass_filter.c"
    "${_upse_src_dir}/upse_ps1_spu_nyquist_filter.c"
    "${_upse_src_dir}/upse_ps1_spu_register_io.c"
    "${_upse_src_dir}/upse_ps1_spu_reverb.c"
    "${_upse_src_dir}/upse_ps2_iop_base.c"
    "${_upse_src_dir}/upse_r3000_abstract.c"
    "${_upse_src_dir}/upse_r3000_bytecode_evaluator.c"
    "${_upse_src_dir}/upse_string.c"
    "${_upse_src_dir}/upse_util.c"
)

target_include_directories(upse_static
    SYSTEM PUBLIC
        "${_upse_src_dir}"
)

if(WIN32)
    target_compile_definitions(upse_static
        PUBLIC
            WIN32_MSC
        PRIVATE
            WIN32
            WIN32_LEAN_AND_MEAN
            _CRT_SECURE_NO_WARNINGS
    )
endif()

target_link_libraries(upse_static
    PUBLIC
        ZLIB::ZLIB
)

if(MSVC)
    target_compile_options(upse_static PRIVATE /W0 /utf-8)
endif()

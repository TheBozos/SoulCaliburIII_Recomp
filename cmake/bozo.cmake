# SC3 on BozoEngine:
#
#   cmake -S . -B build/bozo -G Ninja -DSC3_ELF=<SLUS_212.16, SCES_533.12 or SCKA_200.59> [-DSC3_ISO=<the disc image>]
#         [-DBOZO_ENGINE_DIR=<BozoEngine>] [-DSC3_SYMBOL_MAP=<sc3_symbols.txt>] [-DSC3_WINDOW=OFF] [-DSC3_REGION=NTSC|PAL|KOR|AE]
#
# Targets:
# - sc3-irx-check: SC3's sound modules started natively with no game (SC3_NATIVE_SOUND, cmake/sc3_audio.cmake).
# - sc3: the game in a window, in real time (BozoEngine's bozo_app: SDL3, OpenGL 3.3; SC3_WINDOW, on by default).
# - sc3-headless: the game on BozoEngine's free host with no window (every library native, BozoEngine's own timing).
# - sc3-check: BozoEngine's call-log checker (bozo-run) with SC3's overrides running natively:
#   sc3-check <log.clg> --pinned --ref <run.ref> ...
# - sc3_recompile: the generated code alone.
#
# Cross build for Windows from Linux: cmake/mingw-cross.cmake (the command is at its top), scripts/build_win_ffmpeg.sh.
#
# The generated code: bozo-recomp with the externals bozo-externals writes from the ELF (the names BozoEngine answers),
# recomp/sc3_stubs.txt, SC3's override list (scripts/sc3_overrides_list.py, from bozo/port/*.cpp) and the symbol map
# SC3_SYMBOL_MAP (default recomp/sc3_symbols.txt, once BOZO_ENGINE_DIR's engine reads symbol maps).
#
# SC3_REGION, from SC3_ELF's SHA-1 by default: NTSC (SLUS_212.16), PAL (SCES_533.12), KOR (SCKA_200.59) or AE (the
# Arcade Edition fan mod v1.20, a SLUS_212.16 of its own). The port names the game's addresses
# (bozo/port/sc3_addresses.txt, one column a disc; sc3_region.h); a PAL or KOR build takes recomp/pal/'s or recomp/kor/'s
# inputs, an AE build the USA disc's (its code sits where the USA disc's does) with its own save state tag and memory
# card folder.

set(BOZO_ENGINE_DIR "" CACHE PATH "BozoEngine's source tree (default: the release cmake/bozo_engine.json pins, in BozoEngine/)")
if(NOT BOZO_ENGINE_DIR OR BOZO_ENGINE_DIR STREQUAL "${CMAKE_SOURCE_DIR}/BozoEngine")
    include("${CMAKE_CURRENT_LIST_DIR}/bozo_engine_fetch.cmake")
    set(BOZO_ENGINE_DIR "${bozo_engine_tree}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/bozo_engine.json")
endif()
set(SC3_ELF "" CACHE FILEPATH "SC3's executable (SLUS_212.16, SCES_533.12 or SCKA_200.59), from the disc")
foreach(boot SLUS_212.16 SCES_533.12 SCKA_200.59)
    if(NOT SC3_ELF AND EXISTS "${CMAKE_SOURCE_DIR}/game/${boot}")
        set(SC3_ELF "${CMAKE_SOURCE_DIR}/game/${boot}" CACHE FILEPATH "SC3's executable (SLUS_212.16, SCES_533.12 or SCKA_200.59), from the disc" FORCE)
    endif()
endforeach()
set(SC3_REGION "" CACHE STRING "The release SC3_ELF is: NTSC, PAL, KOR, AE or RAE (empty: from its SHA-1)")
set(SC3_ISO "" CACHE FILEPATH "SC3's disc image, the default of the programs' --iso")
set(SC3_SYMBOL_MAP "" CACHE FILEPATH "Names of the stripped ELF's library functions (name 0xADDR lines), given to bozo-externals and bozo-recomp --symbols and to the free host")
set(SC3_EXTERNALS "" CACHE FILEPATH "An externals list to generate with instead of bozo-externals' (bozo-calllog-tool externals: a pinned check needs the reference's stubs)")
set(SC3_ENTRIES "${CMAKE_SOURCE_DIR}/recomp/sc3_entries.txt" CACHE FILEPATH "Explicit entry points for bozo-recomp --entries")
set(SC3_GEN_FILES 32 CACHE STRING "How many .cpp files the generated code is split into")
set(SC3_GEN_OPT "-O1" CACHE STRING "Optimisation of the generated code")
option(SC3_WINDOW "Build sc3, the game in a window (BozoEngine's bozo_app: SDL3, OpenGL 3.3)" ON)
if(NOT BOZO_ENGINE_DIR OR NOT EXISTS "${BOZO_ENGINE_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "SC3: no BozoEngine at ${BOZO_ENGINE_DIR}")
endif()
if(NOT SC3_ELF OR NOT EXISTS "${SC3_ELF}")
    message(FATAL_ERROR "SC3: set SC3_ELF to the game's executable (SLUS_212.16, SCES_533.12 or SCKA_200.59)")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${SC3_ELF}")
file(SHA1 "${SC3_ELF}" sc3_elf_sha1)
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/sc3_elf.sha1" CONTENT "${sc3_elf_sha1}\n")
set(sc3_elf_stamp "${CMAKE_BINARY_DIR}/sc3_elf.sha1")
set(sc3_region "${SC3_REGION}")
set(sc3_header_release)
if(NOT sc3_region)
    if(sc3_elf_sha1 STREQUAL "8c79c1db3395e72ada118860433de6638ccf9401")
        set(sc3_region PAL)
    elseif(sc3_elf_sha1 STREQUAL "b9f3958b154d468105d3351e62057634645cec2a")
        set(sc3_region KOR)
    elseif(sc3_elf_sha1 STREQUAL "0c7e6998157f697f47a5d239869f21d80ee01663")
        set(sc3_region AE)
    elseif(sc3_elf_sha1 STREQUAL "7a28609667a1b027cc5fb65416d3da12bde9fe4a" OR sc3_elf_sha1 STREQUAL "c3d6302bc2b6a4ebc641a03c02e51bfee9f5d29d")
        set(sc3_region RAE)
    elseif(sc3_elf_sha1 STREQUAL "599c029b6951abb32f8e80396cd9a046c4e94613")
        set(sc3_region RAE03)
    else()
        set(sc3_region NTSC)
    endif()
endif()
if(sc3_region STREQUAL "PAL")
    set(sc3_recomp_dir "${CMAKE_SOURCE_DIR}/recomp/pal")
    set(sc3_title "Soulcalibur III (Europe, Australia)")
    set(sc3_boot SCES_533.12)
    set(sc3_column pal)
elseif(sc3_region STREQUAL "KOR")
    set(sc3_recomp_dir "${CMAKE_SOURCE_DIR}/recomp/kor")
    set(sc3_title "Soulcalibur III (Korea)")
    set(sc3_boot SCKA_200.59)
    set(sc3_column kor)
elseif(sc3_region STREQUAL "RAE" OR sc3_region STREQUAL "RAE03")
    # Resurrected Arcade Edition v0.2 (PAL): the European disc's layout, its own saves. v0.3a (RAE03) the same, with the
    # mod's code at 0x654000 besides (a segment of its own: scripts/sc3_rae_code.py makes it code) and the PAL patches
    # less the PAL50 / PAL60 dialog's: the mod rewrote that dialog's start, the words those lines expect are gone.
    set(sc3_recomp_dir "${CMAKE_SOURCE_DIR}/recomp/pal")
    if(sc3_region STREQUAL "RAE03")
        set(sc3_dropped_patches 0x203b78 0x2042bc 0x2042d0)
    endif()
    set(sc3_title "Soulcalibur III: Resurrected Arcade Edition")
    set(sc3_boot SCES_533.12)
    set(sc3_column pal)
    set(sc3_header_release --serial SCES-53312-RAE --card-folder resurrected-arcade-edition)
    # R-AE's own fixes, over the PAL ones: recomp/rae/sc3_patches.txt (appended to PAL's) and SC3_RAE in the port's code.
    set(sc3_extra_patches "${CMAKE_SOURCE_DIR}/recomp/rae/sc3_patches.txt")
    set(sc3_port_defines SC3_RAE=1)
    # The mod's routine past .text (0x467290-0x46730C, over .vutext's first words): code for the recompiler
    # (scripts/sc3_rae_code.py).
    set(sc3_rae_code_end 0x467310)
    # Where the mod's routines in .rodata (made as overrides: bozo/port/sc3_rae.cpp) go back to.
    set(sc3_rae_entries "${CMAKE_SOURCE_DIR}/recomp/rae/sc3_entries.txt")
    set(sc3_overrides_args --literals)
elseif(sc3_region STREQUAL "AE")
    set(sc3_recomp_dir "${CMAKE_SOURCE_DIR}/recomp")
    set(sc3_title "Soulcalibur III: Arcade Edition")
    set(sc3_boot SLUS_212.16)
    set(sc3_column ntsc)
    set(sc3_header_release --serial SLUS-21216-AE --card-folder arcade-edition)
elseif(sc3_region STREQUAL "NTSC")
    set(sc3_recomp_dir "${CMAKE_SOURCE_DIR}/recomp")
    set(sc3_title "Soulcalibur III (USA)")
    set(sc3_boot SLUS_212.16)
    set(sc3_column ntsc)
else()
    message(FATAL_ERROR "SC3: SC3_REGION is NTSC, PAL, KOR, AE, RAE or RAE03, not ${sc3_region}")
endif()
message(STATUS "SC3: ${sc3_title}, ${sc3_boot}")
if(SC3_SYMBOL_MAP STREQUAL "${CMAKE_SOURCE_DIR}/recomp/sc3_symbols.txt" OR SC3_SYMBOL_MAP STREQUAL "${CMAKE_SOURCE_DIR}/recomp/pal/sc3_symbols.txt"
   OR SC3_SYMBOL_MAP STREQUAL "${CMAKE_SOURCE_DIR}/recomp/kor/sc3_symbols.txt")
    set(SC3_SYMBOL_MAP "" CACHE FILEPATH "" FORCE)
endif()
if(NOT SC3_SYMBOL_MAP)
    file(STRINGS "${BOZO_ENGINE_DIR}/tools/externals/main.cpp" engine_reads_symbol_maps REGEX "\"--symbols\"")
    if(engine_reads_symbol_maps)
        set(SC3_SYMBOL_MAP "${sc3_recomp_dir}/sc3_symbols.txt" CACHE FILEPATH "Names of the stripped ELF's library functions (name 0xADDR lines), given to bozo-externals and bozo-recomp --symbols and to the free host" FORCE)
    endif()
endif()
if(SC3_SYMBOL_MAP AND NOT EXISTS "${SC3_SYMBOL_MAP}")
    message(FATAL_ERROR "SC3: SC3_SYMBOL_MAP ${SC3_SYMBOL_MAP} does not exist")
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

set(SC3_HOST_TOOLS "" CACHE PATH "A cross build: the folder with bozo-externals and bozo-recomp built for this machine")
if(CMAKE_CROSSCOMPILING)
    if(NOT SC3_HOST_TOOLS)
        message(FATAL_ERROR "SC3: a cross build needs SC3_HOST_TOOLS (bozo-externals and bozo-recomp built for this machine)")
    endif()
    set(sc3_externals_tool "${SC3_HOST_TOOLS}/bozo-externals")
    set(sc3_recomp_tool "${SC3_HOST_TOOLS}/bozo-recomp")
else()
    set(sc3_externals_tool bozo-externals)
    set(sc3_recomp_tool bozo-recomp)
endif()

set(BOZO_TMB_ELF "" CACHE FILEPATH "" FORCE)
set(BOZO_APP ${SC3_WINDOW} CACHE BOOL "" FORCE)
add_subdirectory("${BOZO_ENGINE_DIR}" bozo)

find_package(Python3 REQUIRED COMPONENTS Interpreter)

# The ELF the recompiler and the externals writer read: the disc's, or for R-AE a copy whose .text takes in the mod's
# code past it (the same loaded bytes; the game runs the disc's ELF).
set(sc3_code_elf "${SC3_ELF}")
if(sc3_rae_code_end)
    set(sc3_code_elf "${CMAKE_BINARY_DIR}/sc3_rae_code/${sc3_boot}")
    add_custom_command(
        OUTPUT ${sc3_code_elf}
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/sc3_rae_code"
        COMMAND Python3::Interpreter -I "${CMAKE_SOURCE_DIR}/scripts/sc3_rae_code.py" ${SC3_ELF} ${sc3_code_elf} ${sc3_rae_code_end}
        DEPENDS "${CMAKE_SOURCE_DIR}/scripts/sc3_rae_code.py" ${SC3_ELF}
        COMMENT "R-AE's code past .text")
endif()

set(gen_dir "${CMAKE_BINARY_DIR}/sc3_gen")
set(region_dir "${CMAKE_BINARY_DIR}/sc3_region")
set(overrides_list "${gen_dir}/sc3_overrides.txt")
set(externals "${gen_dir}/sc3_externals.txt")
set(port_dir "${CMAKE_SOURCE_DIR}/bozo/port")
file(GLOB SC3_PORT_SOURCES CONFIGURE_DEPENDS "${port_dir}/*.cpp")

add_custom_command(
    OUTPUT ${overrides_list}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${gen_dir}
    COMMAND Python3::Interpreter "${CMAKE_SOURCE_DIR}/scripts/sc3_overrides_list.py" "${port_dir}" ${overrides_list} --column ${sc3_column} ${sc3_overrides_args}
    DEPENDS "${CMAKE_SOURCE_DIR}/scripts/sc3_overrides_list.py" "${CMAKE_SOURCE_DIR}/scripts/sc3_region_map.py" ${SC3_PORT_SOURCES} "${port_dir}/sc3_addresses.txt"
    COMMENT "Listing SC3's overrides")
set(sc3_header_symbols)
if(SC3_SYMBOL_MAP)
    set(sc3_header_symbols --symbols "${SC3_SYMBOL_MAP}")
endif()
file(GLOB_RECURSE sc3_named_sources CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/bozo/*.cpp" "${CMAKE_SOURCE_DIR}/bozo/*.h")
add_custom_command(
    OUTPUT ${region_dir}/sc3_region.h
    COMMAND ${CMAKE_COMMAND} -E make_directory ${region_dir}
    COMMAND Python3::Interpreter "${CMAKE_SOURCE_DIR}/scripts/sc3_region_map.py" header ${region_dir}/sc3_region.h
            --title "${sc3_title}" --elf ${sc3_boot} --table "${port_dir}/sc3_addresses.txt" --column ${sc3_column}
            ${sc3_header_release} ${sc3_header_symbols} --sources "${CMAKE_SOURCE_DIR}/bozo"
    DEPENDS "${CMAKE_SOURCE_DIR}/scripts/sc3_region_map.py" ${sc3_named_sources} "${port_dir}/sc3_addresses.txt" ${SC3_SYMBOL_MAP}
    COMMENT "SC3's addresses in ${sc3_boot}"
    VERBATIM)
add_custom_target(sc3_region DEPENDS ${region_dir}/sc3_region.h)
set(externals_args --overrides ${overrides_list} --stubs "${CMAKE_SOURCE_DIR}/recomp/sc3_stubs.txt")
set(externals_depends ${overrides_list} "${CMAKE_SOURCE_DIR}/recomp/sc3_stubs.txt" ${sc3_elf_stamp})
if(SC3_SYMBOL_MAP)
    list(APPEND externals_args --symbols "${SC3_SYMBOL_MAP}")
    list(APPEND externals_depends "${SC3_SYMBOL_MAP}")
endif()
if(SC3_EXTERNALS)
    set(externals "${SC3_EXTERNALS}")
else()
    add_custom_command(
        OUTPUT ${externals}
        COMMAND ${sc3_externals_tool} ${sc3_code_elf} ${externals}.base ${externals_args}
        COMMAND Python3::Interpreter "${CMAKE_SOURCE_DIR}/scripts/sc3_externals_all_transfers.py" ${externals}.base ${externals}
        DEPENDS ${sc3_externals_tool} ${externals_depends} ${sc3_code_elf} "${CMAKE_SOURCE_DIR}/scripts/sc3_externals_all_transfers.py"
        COMMENT "Writing the externals list")
endif()

set(gen_files ${gen_dir}/sc3_functions.h ${gen_dir}/sc3_table.cpp)
math(EXPR last "${SC3_GEN_FILES} - 1")
foreach(i RANGE ${last})
    string(LENGTH "${i}" len)
    if(len EQUAL 1)
        set(n "00${i}")
    elseif(len EQUAL 2)
        set(n "0${i}")
    else()
        set(n "${i}")
    endif()
    list(APPEND gen_files ${gen_dir}/sc3_${n}.cpp)
endforeach()
set(sc3_patches "${sc3_recomp_dir}/sc3_patches.txt")
if(sc3_extra_patches)
    # The release's patches after its disc's, less the disc's it drops: one file for bozo-recomp, written again when either
    # changes.
    file(READ "${sc3_patches}" sc3_patches_base)
    foreach(address IN LISTS sc3_dropped_patches)
        string(REGEX REPLACE "\n${address} [^\n]*" "" sc3_patches_base "${sc3_patches_base}")
    endforeach()
    file(READ "${sc3_extra_patches}" sc3_patches_extra)
    set(sc3_patches_all "${CMAKE_BINARY_DIR}/sc3_patches_${sc3_region}.txt")
    file(CONFIGURE OUTPUT "${sc3_patches_all}" CONTENT "${sc3_patches_base}\n${sc3_patches_extra}" @ONLY)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${sc3_patches}" "${sc3_extra_patches}")
    set(sc3_patches "${sc3_patches_all}")
endif()
set(recomp_args --prefix sc3 --files ${SC3_GEN_FILES} --no-comments --externals ${externals} --patches ${sc3_patches})
set(recomp_depends ${sc3_recomp_tool} ${externals} ${sc3_code_elf} ${sc3_elf_stamp} ${sc3_patches})
if(SC3_SYMBOL_MAP)
    list(APPEND recomp_args --symbols "${SC3_SYMBOL_MAP}")
    list(APPEND recomp_depends "${SC3_SYMBOL_MAP}")
endif()
set(sc3_entries "${SC3_ENTRIES}")
if(sc3_rae_entries AND SC3_ENTRIES STREQUAL "${CMAKE_SOURCE_DIR}/recomp/sc3_entries.txt")
    set(sc3_entries "${sc3_rae_entries}") # the default file has no entries (comments only)
endif()
if(sc3_entries)
    list(APPEND recomp_args --entries "${sc3_entries}")
    list(APPEND recomp_depends "${sc3_entries}")
endif()
add_custom_command(
    OUTPUT ${gen_files}
    COMMAND ${sc3_recomp_tool} ${sc3_code_elf} ${gen_dir} ${recomp_args}
    DEPENDS ${recomp_depends}
    COMMENT "Recompiling SC3")
add_custom_target(sc3_recompile DEPENDS ${gen_files})
add_library(sc3_generated OBJECT ${gen_files})
target_link_libraries(sc3_generated PUBLIC bozo_runtime_headers)
target_include_directories(sc3_generated PUBLIC ${gen_dir})
target_compile_options(sc3_generated PRIVATE ${SC3_GEN_OPT} -w)

# An object library: BOZO_PORT's registration must be linked whatever references it.
add_library(sc3_port OBJECT ${SC3_PORT_SOURCES} ${region_dir}/sc3_region.h)
target_include_directories(sc3_port PUBLIC "${port_dir}" ${gen_dir} ${region_dir})
target_link_libraries(sc3_port PUBLIC bozo_port bozo_render bozo_libs bozo_runtime_core)
add_dependencies(sc3_port sc3_generated sc3_region)
if(sc3_port_defines)
    target_compile_definitions(sc3_port PUBLIC ${sc3_port_defines})
endif()
if(BOZO_FFMPEG_ROOT)
    foreach(lib avformat swresample swscale)
        find_library(SC3_${lib} ${lib} PATHS ${BOZO_FFMPEG_ROOT}/lib NO_DEFAULT_PATH)
    endforeach()
    if(SC3_avformat AND SC3_swresample AND SC3_swscale)
        target_include_directories(sc3_port PRIVATE ${BOZO_FFMPEG_ROOT}/include)
        target_link_libraries(sc3_port PUBLIC ${SC3_avformat} ${BOZO_AVCODEC} ${SC3_swresample} ${SC3_swscale} ${BOZO_AVUTIL})
        target_compile_definitions(sc3_port PRIVATE SC3_HAVE_FFMPEG)
    endif()
else()
    find_package(PkgConfig QUIET)
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(SC3_FFMPEG IMPORTED_TARGET libavformat libavcodec libswresample libswscale libavutil)
        if(SC3_FFMPEG_FOUND)
            target_link_libraries(sc3_port PUBLIC PkgConfig::SC3_FFMPEG)
            target_compile_definitions(sc3_port PRIVATE SC3_HAVE_FFMPEG)
        endif()
    endif()
endif()
target_compile_options(sc3_port PRIVATE -Wall -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable)

set(sc3_main_defines BOZO_RUN_DEFAULT_ELF="${SC3_ELF}" SC3_DEFAULT_ISO="${SC3_ISO}" SC3_DEFAULT_SYMBOL_MAP="${SC3_SYMBOL_MAP}")

if(WIN32)
    enable_language(RC)
    set_source_files_properties("${CMAKE_SOURCE_DIR}/bozo/app/utf8.rc" PROPERTIES
        OBJECT_DEPENDS "${CMAKE_SOURCE_DIR}/bozo/app/sc3.manifest;${CMAKE_SOURCE_DIR}/bozo/app/sc3.ico")
endif()
function(sc3_static_link target)
    if(MINGW)
        target_link_options(${target} PRIVATE -static -Wl,--stack,268435456)
    endif()
    if(WIN32)
        target_sources(${target} PRIVATE "${CMAKE_SOURCE_DIR}/bozo/app/utf8.rc")
    endif()
endfunction()

add_executable(sc3-headless bozo/sc3_headless.cpp ${region_dir}/sc3_region.h)
target_link_libraries(sc3-headless PRIVATE sc3_port sc3_generated bozo_host)
target_compile_definitions(sc3-headless PRIVATE ${sc3_main_defines})
sc3_static_link(sc3-headless)

# bozo-run's library names the generated tables tmb_*: they are SC3's here.
if(TARGET bozo_run)
    add_executable(sc3-check bozo/sc3_check.cpp ${region_dir}/sc3_region.h)
    target_link_libraries(sc3-check PRIVATE sc3_port sc3_generated bozo_run)
    target_compile_definitions(sc3-check PRIVATE ${sc3_main_defines})
    foreach(table function_table function_count resume_table resume_count external_table external_count)
        target_link_options(sc3-check PRIVATE "LINKER:--defsym=tmb_${table}=sc3_${table}")
    endforeach()
    sc3_static_link(sc3-check)
endif()

if(SC3_WINDOW)
    add_executable(sc3 bozo/sc3_window.cpp bozo/sc3_settings.cpp bozo/sc3_cheats_tab.cpp ${region_dir}/sc3_region.h)
    target_link_libraries(sc3 PRIVATE sc3_port sc3_generated bozo_host bozo_app)
    target_compile_definitions(sc3 PRIVATE ${sc3_main_defines})
    sc3_static_link(sc3)
    if(WIN32)
        option(SC3_GUI_SUBSYSTEM "sc3.exe without a console window (a player's build)" OFF)
        if(SC3_GUI_SUBSYSTEM)
            set_target_properties(sc3 PROPERTIES WIN32_EXECUTABLE ON)
        endif()
    endif()
endif()

# The packs: from the disc's files, into packs/ beside the programs, where they look for them. Not part of the default build.
set(SC3_DISC_DIR "" CACHE PATH "The disc's files for sc3_packs (default: SC3_ELF's folder)")
if(NOT SC3_DISC_DIR)
    get_filename_component(SC3_DISC_DIR "${SC3_ELF}" DIRECTORY)
endif()
set(pack_dir "${CMAKE_BINARY_DIR}/packs")
file(SHA1 "${SC3_ELF}" sc3_pack_elf_sha1)
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/sc3_disc.txt" CONTENT "${sc3_boot} ${sc3_pack_elf_sha1} ${SC3_DISC_DIR}\n")
set(sc3_pack_disc "${CMAKE_BINARY_DIR}/sc3_disc.txt")
set(pack_env ${CMAKE_COMMAND} -E env "BOZO_ENGINE_TOOLS=${BOZO_ENGINE_DIR}/tools")
add_custom_command(
    OUTPUT ${pack_dir}/sc3_textures.pack ${pack_dir}/sc3_textures.keys
    COMMAND ${CMAKE_COMMAND} -E make_directory ${pack_dir}
    COMMAND ${pack_env} ${Python3_EXECUTABLE} -I "${CMAKE_SOURCE_DIR}/scripts/sc3_texture_pack.py" "${SC3_DISC_DIR}" ${pack_dir}/sc3_textures.pack
    DEPENDS "${CMAKE_SOURCE_DIR}/scripts/sc3_texture_pack.py" "${CMAKE_SOURCE_DIR}/scripts/sc3_texture_extra.txt" ${sc3_pack_disc}
    COMMENT "Building the texture pack from the disc")
add_custom_command(
    OUTPUT ${pack_dir}/sc3_meshes.pack
    COMMAND ${CMAKE_COMMAND} -E make_directory ${pack_dir}
    COMMAND ${pack_env} ${Python3_EXECUTABLE} -I "${CMAKE_SOURCE_DIR}/scripts/sc3_mesh_pack.py" "${SC3_DISC_DIR}" ${pack_dir}/sc3_meshes.pack
    DEPENDS "${CMAKE_SOURCE_DIR}/scripts/sc3_mesh_pack.py" ${sc3_pack_disc}
    COMMENT "Building the mesh pack from the disc")
add_custom_command(
    OUTPUT ${pack_dir}/sc3_2d.pack
    COMMAND ${CMAKE_COMMAND} -E make_directory ${pack_dir}
    COMMAND ${pack_env} ${Python3_EXECUTABLE} -I "${CMAKE_SOURCE_DIR}/scripts/sc3_2d_pack.py" "${SC3_DISC_DIR}" ${pack_dir}/sc3_2d.pack --boot ${sc3_boot}
    DEPENDS "${CMAKE_SOURCE_DIR}/scripts/sc3_2d_pack.py" "${CMAKE_SOURCE_DIR}/scripts/sc3_texture_pack.py" "${CMAKE_SOURCE_DIR}/scripts/sc3_mesh_pack.py"
            "${CMAKE_SOURCE_DIR}/scripts/sc3_region_map.py" "${CMAKE_SOURCE_DIR}/bozo/port/sc3_addresses.txt" ${sc3_pack_disc}
    COMMENT "Building the 2D pack from the disc")
add_custom_target(sc3_packs DEPENDS ${pack_dir}/sc3_textures.pack ${pack_dir}/sc3_meshes.pack ${pack_dir}/sc3_2d.pack)

include("${CMAKE_SOURCE_DIR}/cmake/sc3_audio.cmake")

# ── OpenKingdoms executable ────────────────────────────────────────────────────────

# Build stamp. A saved game records the build that wrote it. That is
# never a reason to refuse a load, it is what turns a bug report into a
# bisect. Taken at configure time, so a tree that has not reconfigured
# since the last commit carries the earlier one.
find_package(Git QUIET)
set(TAK_GIT_DESCRIBE "unknown")
if(GIT_FOUND AND EXISTS "${CMAKE_SOURCE_DIR}/.git")
    execute_process(
        COMMAND ${GIT_EXECUTABLE} describe --always --dirty
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        OUTPUT_VARIABLE TAK_GIT_OUT
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    if(TAK_GIT_OUT)
        set(TAK_GIT_DESCRIBE "${TAK_GIT_OUT}")
    endif()
endif()
configure_file(
    "${CMAKE_SOURCE_DIR}/cmake/tak_build_stamp.h.in"
    "${CMAKE_BINARY_DIR}/generated/tak_build_stamp.h"
    @ONLY)
include_directories("${CMAKE_BINARY_DIR}/generated")
message(STATUS "Engine build stamp: ${PROJECT_VERSION}+${TAK_GIT_DESCRIBE}")

set(TAK_CORE_SOURCES
    core/memory.c
    core/io.c
    core/sha256.c
    core/savefile.c
    core/debug.c
    core/crash.c
    core/settings.c
    core/trig.c
    core/paths.c
    core/util.c
    core/game_loop.c
    core/battle_config.c
    core/rules.c
    core/dataset.c
    core/parser/tdf_parser.c
    sound/sound.c
    sound/music.c
    sound/soundclass.c
    sound/game_sound.c
    sound/fallen_cue.c
    sound/ambient.c
)

set(TAK_HPI_SOURCES
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/hpi/hpi_write.c
)

# The view seam and the 3D view: the battle screen draws through one
# active view, so every binary that compiles ui/ingame.c needs these.
set(TAK_VIEW_SOURCES
    ui/view_classic.c
    render/fog_mist.c
    ui/order_overlay.c
    render/camera3d.c
    render/gl3d.c
    render/model_store.c
    render/model_gltf.c
    render/gltf.c
    render/png_decode.c
    render/view3d.c
)

set(TAK_RENDER_SOURCES
    render/palette.c
    render/pal_lookup.c
    render/gaf.c
    render/blit.c
    render/bink_player.c
    sound/clip_audio.c
    render/font.c
    render/cursor.c
    render/ui.c
    render/main_menu.c
    render/terrain.c
    render/tak_gpu.c
    render/jpg_decode.c
    render/minimap.c
    render/units.c
    render/view_shake.c
    render/obj3d.c
    render/tex_atlas.c
    render/debug_panel.c
    render/cob.c
    render/cob_vm.c
    ${TAK_VIEW_SOURCES}
)

set(TAK_GAME_SOURCES
    game/ai.c
    game/game_speed.c
    game/sim_hash.c
    game/ai_influence.c
    game/ai_htn.c
    game/ai_squad.c
    game/ai_facts.c
    game/ai_goap.c
    game/ai_tasknet.c
    game/ai_plan.c
    game/map_fingerprint.c
    game/map_share.c
    game/shipped_maps.c
    game/maps.c
    game/tnt.c
    game/world.c
    game/savegame.c
    game/savelist.c
    game/sim_rand.c
    game/battle_record.c
    game/economy.c
    game/moveinfo.c
    game/pathing.c
    game/occupancy.c
    game/shot_path.c
    game/fog.c
    game/features.c
    game/mission.c
    game/mission_script.c
    game/map_scenario.c
    game/sides.c
)

set(TAK_UI_SOURCES
    ui/select_game.c
    ui/gui_loader.c
    ui/gui_render.c
    ui/simple_screen.c
    ui/battle_setup.c
    ui/map_browser.c
    ui/options.c
    ui/keybinds_screen.c
    ui/rules_dialog.c
    ui/keybinds_view.c
    ui/loading.c
    ui/credits.c
    ui/story.c
    ui/multiplayer.c
    ui/map_transfer.c
    ui/select_game.c
    ui/translate.c
    ui/ingame.c
    ui/click_map.c
    ui/hud_layout.c
    ui/hud_info.c
    ui/ingame_debug_keys.c
    ui/ingame_keys.c
    ui/keybinds.c
    ui/keybinds_store.c
    ui/capture.c
    ui/save_browser.c
    ui/build_line.c
    ui/message_box.c
    ui/briefing.c
    ui/game_info.c
    ui/ingame_menu.c ui/perf_probe.c
    ui/chat.c
    ui/console_cmd.c
    ui/end_screen.c
    ui/camera.c
    ui/hud.c
    ui/hud_cursor.c
    ui/hud_text.c
    ui/replay_session.c
    ui/web_stats.c
)

set(TAK_NET_SOURCES
    net/commands.c
    net/replay.c
    net/protocol.c
    net/command_exec.c
    net/command_queue.c
    net/command_emit.c
    net/match.c
    net/client.c
    net/ws.c
    net/ws_conn.c
    # Both halves of the link are compiled everywhere and one of them
    # is empty, so the game calls one API and never finds out which
    # target it is on. The native half needs the socket wrapper, the
    # browser half needs nothing but the page.
    net/link_native.c
    net/link_web.c
    net/net_socket.c
    ui/net_session.c
    net/player_id.c
    game/data_fingerprint.c
    core/modset.c
    # The mod registry: its file, installs, and the lobby's fetch.
    core/mod_registry.c
    core/mod_install.c
    net/http_get.c
    ui/mod_fetch.c
)

# miniz: vendored zlib-compatible library (single .c/.h in third_party/)
set(TAK_THIRD_PARTY_SOURCES
    ${CMAKE_SOURCE_DIR}/third_party/miniz.c
)

set(TAK_PLATFORM_SOURCES
    platform/sdl2_platform.c
)

# The main executable. SDL2main provides the WinMain->main bridge on Windows,
# so we use a standard main() entry point for cross-platform compatibility.
# Every executable below (game, tests, tools) uses libm; miniaudio needs
# dl + pthread. Directory-wide so no target can miss it.
if(UNIX AND NOT EMSCRIPTEN)
    find_package(Threads REQUIRED)
    link_libraries(m ${CMAKE_DL_LIBS} Threads::Threads)
endif()

add_executable(tak-re
    main.c
    ${TAK_CORE_SOURCES}
    ${TAK_HPI_SOURCES}
    ${TAK_GAME_SOURCES}
    ${TAK_NET_SOURCES}
    ${TAK_RENDER_SOURCES}
    ${TAK_UI_SOURCES}
    ${TAK_PLATFORM_SOURCES}
    ${TAK_THIRD_PARTY_SOURCES}
)

target_include_directories(tak-re PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)

# ── SDL2 + FFmpeg + system libraries ────────────────────────────────────────
find_package(PkgConfig QUIET)
find_path(AVCODEC_INCLUDE_DIR libavcodec/avcodec.h)
# vcpkg searches its debug tree first under a multi-config generator, so
# a Release build linked the debug FFmpeg. Take each tree for its own
# configurations when both are there.
foreach(_ff avcodec avformat avutil swscale swresample)
    string(TOUPPER ${_ff} _ff_var)
    if(DEFINED VCPKG_INSTALLED_DIR AND DEFINED VCPKG_TARGET_TRIPLET)
        set(_ff_tree "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}")
        find_library(${_ff_var}_LIBRARY_RELEASE ${_ff}
                     PATHS "${_ff_tree}/lib" NO_DEFAULT_PATH)
        find_library(${_ff_var}_LIBRARY_DEBUG ${_ff}
                     PATHS "${_ff_tree}/debug/lib" NO_DEFAULT_PATH)
    endif()
    if(${_ff_var}_LIBRARY_RELEASE AND ${_ff_var}_LIBRARY_DEBUG)
        set(${_ff_var}_LIBRARY optimized ${${_ff_var}_LIBRARY_RELEASE}
                               debug ${${_ff_var}_LIBRARY_DEBUG})
    else()
        find_library(${_ff_var}_LIBRARY ${_ff})
    endif()
endforeach()

target_link_libraries(tak-re PRIVATE
    SDL2::SDL2
    SDL2::SDL2main
)

if(AVCODEC_LIBRARY AND AVFORMAT_LIBRARY AND SWSCALE_LIBRARY)
    # A static archive is scanned once, so a library has to come before
    # the one it needs. avformat uses avcodec, and both use avutil.
    set(TAK_FFMPEG_LIBS ${AVFORMAT_LIBRARY} ${AVCODEC_LIBRARY} ${SWSCALE_LIBRARY})
    if(SWRESAMPLE_LIBRARY)
        list(APPEND TAK_FFMPEG_LIBS ${SWRESAMPLE_LIBRARY})
    endif()
    list(APPEND TAK_FFMPEG_LIBS ${AVUTIL_LIBRARY})
    # The directory wide link_libraries(m ...) above lands before these
    # archives on the command line, and a static archive only takes what
    # has already been asked for, so libm has to be named again after
    # them. A flag rather than a target, so CMake keeps both copies.
    if(NOT WIN32 AND NOT EMSCRIPTEN)
        list(APPEND TAK_FFMPEG_LIBS "-lm" "-lpthread")
    endif()

    target_include_directories(tak-re PRIVATE ${AVCODEC_INCLUDE_DIR})
    target_link_libraries(tak-re PRIVATE ${TAK_FFMPEG_LIBS})
    # Directory-wide: every target compiling bink_player.c (game +
    # UI test binaries) gets the real FFmpeg implementation.
    add_compile_definitions(TAK_HAVE_FFMPEG=1)
    message(STATUS "FFmpeg found -- Bink video playback enabled")
else()
    message(WARNING "FFmpeg not found -- Bink video playback disabled, using static sprites")
endif()

if(WIN32)
    target_link_libraries(tak-re PRIVATE
        user32          # Window management, messages, cursors
        gdi32           # GDI drawing, device contexts
        winmm           # Multimedia timers (timeGetTime, etc.)
        ws2_32          # Winsock 2 (networking: replaces original wsock32)
        advapi32        # Registry access (original stores config in HKCU\Software\Cavedog Entertainment\Kingdoms)
    )
endif()

# ── Compile definitions ─────────────────────────────────────────────────────
if(EMSCRIPTEN)
    # Browser build reads assets from the preloaded MEMFS tree. The
    # extracted data dir is bundled at link time; the (empty) game dir
    # exists only so VFS_Init's directory scan succeeds with zero HPIs.
    target_compile_definitions(tak-re PRIVATE
        TAK_DATA_DIR="/data/extracted"
        TAK_GAME_DIR="/game"
        $<$<CONFIG:Debug>:TAK_DEBUG=1>
    )
    # Bundle ONLY the original .hpi archives (289 MB): the loose
    # extracted tree (356 MB) is redundant with them and Emscripten's
    # file packager keeps the whole preloaded package buffer resident
    # in the tab for the session, so every bundled megabyte is a
    # megabyte of browser memory. All asset enumeration goes through
    # VFS_ListFiles, which reads HPI contents directly. Staged into the
    # build dir first: the GOG install path contains spaces, which
    # --preload-file's src@dst syntax cannot escape.
    # Data bundling is a DEV convenience only: it packs the player's own
    # archives into the page. Off automatically when no game dir is set
    # (CI, and any public build): the engine then boots data-less and
    # expects the bring-your-own-data browser flow.
    file(GLOB TAK_HPI_FILES "${TAK_GAME_DIR}/*.hpi")
    if(TAK_HPI_FILES AND EXISTS "${TAK_DATA_DIR}")
        option(TAK_WASM_BUNDLE_DATA "Bundle local game data into the web build (dev only)" ON)
    else()
        option(TAK_WASM_BUNDLE_DATA "Bundle local game data into the web build (dev only)" OFF)
    endif()
    if(TAK_WASM_BUNDLE_DATA)
        if(NOT TAK_HPI_FILES)
            message(FATAL_ERROR "WASM: TAK_WASM_BUNDLE_DATA=ON but no .hpi archives at '${TAK_GAME_DIR}'")
        endif()
        set(TAK_WASM_HPI_DIR "${CMAKE_BINARY_DIR}/wasm-game")
        file(COPY ${TAK_HPI_FILES} DESTINATION "${TAK_WASM_HPI_DIR}")
        file(GLOB TAK_MUSIC_FILES "${TAK_GAME_DIR}/Music/*.wav")
        if(TAK_MUSIC_FILES)
            file(COPY ${TAK_MUSIC_FILES} DESTINATION "${TAK_WASM_HPI_DIR}/Music")
        else()
            message(WARNING "WASM: no Music/*.wav found: browser music disabled")
        endif()
        # Loose tree still bundled: battle_setup's map list and the
        # features registry read it directly (TODO: route through
        # VFS_ListFiles like canbuild, then drop this 356 MB from the
        # bundle).
        # Tell the shell page the data is already there so it skips the
        # file picker.
        file(WRITE "${CMAKE_BINARY_DIR}/wasm_bundled.js"
             "Module['bundledData'] = true;\n")
        target_link_options(tak-re PRIVATE
            "SHELL:--preload-file ${TAK_WASM_HPI_DIR}@/game"
            "SHELL:--preload-file ${TAK_DATA_DIR}@/data/extracted"
            "SHELL:--pre-js ${CMAKE_BINARY_DIR}/wasm_bundled.js")
        message(STATUS "WASM: bundling HPI archives from ${TAK_GAME_DIR}")
    else()
        message(STATUS "WASM: engine-only build, no game data bundled")
    endif()
    # web/shell.html is the page: it collects the player's own archives
    # (folder picker / drag-and-drop / OPFS cache) into /game before
    # main() runs. FS and the run-dependency API must be reachable from it.
    set_property(TARGET tak-re APPEND PROPERTY LINK_DEPENDS
        "${CMAKE_SOURCE_DIR}/web/shell.html"
        "${CMAKE_SOURCE_DIR}/scripts/wasm_pre.js")
    target_link_options(tak-re PRIVATE
        "SHELL:--shell-file ${CMAKE_SOURCE_DIR}/web/shell.html"
        "-sFORCE_FILESYSTEM=1"
        "-sEXPORTED_RUNTIME_METHODS=FS,addRunDependency,removeRunDependency"
        "SHELL:--pre-js ${CMAKE_SOURCE_DIR}/scripts/wasm_pre.js"
        "-sEXIT_RUNTIME=0"
        "-sASYNCIFY=0"
        "--profiling-funcs"
    )
    set_target_properties(tak-re PROPERTIES SUFFIX ".html")
else()
    target_compile_definitions(tak-re PRIVATE
        TAK_DATA_DIR="${TAK_DATA_DIR}"
        TAK_GAME_DIR="${TAK_GAME_DIR}"
        $<$<CONFIG:Debug>:TAK_DEBUG=1>
    )
endif()

# ── The Asset Atlas page's decoders (web/atlas.html) ───────────────────────
# The engine's own HPI, GAF, palette, picture and 3DO readers, built into
# a small module the atlas runs in a worker. Never linked into the game.
if(EMSCRIPTEN)
    add_executable(atlas-dec
        atlas/atlas_dec.c
        core/hpi/hpi.c
        core/hpi/hpi_decompress.c
        core/memory.c
        core/io.c
        core/util.c
        render/gaf.c
        render/obj3d.c
        render/palette.c
        render/pal_lookup.c
        render/jpg_decode.c
        render/png_decode.c
        ${CMAKE_SOURCE_DIR}/third_party/miniz.c
    )
    target_include_directories(atlas-dec PRIVATE
        ${CMAKE_SOURCE_DIR}/include
        ${CMAKE_SOURCE_DIR}/third_party
    )
    target_link_libraries(atlas-dec PRIVATE SDL2::SDL2)
    # A worker reads the visitor's files in place through WORKERFS, so
    # the heap holds one file at a time and starts small.
    target_link_options(atlas-dec PRIVATE
        "-sMODULARIZE=1"
        "-sEXPORT_NAME=AtlasDec"
        "-sENVIRONMENT=worker,node"
        "-sINITIAL_MEMORY=67108864"
        "-sALLOW_MEMORY_GROWTH=1"
        "-sSTACK_SIZE=1048576"
        "-sFORCE_FILESYSTEM=1"
        "-lworkerfs.js"
        "-sEXPORTED_RUNTIME_METHODS=FS,WORKERFS,HEAPU8,HEAP32,HEAPU32,HEAPF32,UTF8ToString,stringToUTF8,lengthBytesUTF8"
        "-sEXIT_RUNTIME=0"
    )
endif()

# ── SDL2.dll beside the binaries (Windows) ──────────────────────────────────
# One target owns the copy. Nine targets copying the same file into the
# same directory raced under a parallel build and failed with the file
# locked, so everything that needs it depends on this instead.
if(WIN32)
    # The directory is made first: copy_if_different treats a
    # destination that does not exist yet as a file name, which on a
    # clean tree wrote a file called Release where the directory goes.
    add_custom_target(tak_sdl2_runtime ALL
        COMMAND ${CMAKE_COMMAND} -E make_directory
            ${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:SDL2::SDL2>
            ${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/$<TARGET_FILE_NAME:SDL2::SDL2>
        COMMENT "Copying SDL2.dll beside the binaries"
        VERBATIM
    )
endif()

if(WIN32)
    add_dependencies(tak-re tak_sdl2_runtime)
endif()

# The screen and simulation sources shared by both screen-level test
# binaries. test_movement and test_command_pipeline are the data free ones.
set(TAK_SCREEN_TEST_SOURCES
    game/maps.c
    game/sides.c
    core/dataset.c
    render/main_menu.c
    ui/gui_loader.c
    ui/gui_render.c
    ui/simple_screen.c
    ui/battle_setup.c
    ui/map_browser.c
    ui/multiplayer.c
    ui/map_transfer.c
    game/map_share.c
    game/shipped_maps.c
    ui/select_game.c
    ui/translate.c
    ui/options.c
    ui/keybinds_screen.c
    ui/rules_dialog.c
    ui/keybinds_view.c
    ui/loading.c
    ui/credits.c
    ui/story.c
    ui/ingame.c
    ui/click_map.c
    ui/hud_layout.c
    ui/hud_info.c
    ui/ingame_debug_keys.c
    ui/ingame_keys.c
    ui/keybinds.c
    ui/keybinds_store.c
    ui/capture.c
    ui/save_browser.c
    ui/build_line.c
    ui/replay_session.c
    ui/web_stats.c
    ui/message_box.c
    ui/briefing.c
    ui/game_info.c
    game/savelist.c
    game/savegame.c
    game/sim_hash.c
    game/map_fingerprint.c
    core/savefile.c
    core/sha256.c
    ui/ingame_menu.c ui/perf_probe.c
    ui/chat.c
    ui/console_cmd.c
    ui/end_screen.c
    ui/camera.c
    ui/hud.c
    ui/hud_cursor.c
    ui/hud_text.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/parser/tdf_parser.c
    net/protocol.c
    core/memory.c
    core/crash.c
    core/settings.c
    core/paths.c
    core/util.c
    core/trig.c
    core/io.c
    core/game_loop.c
    core/battle_config.c
    core/rules.c
    sound/sound.c
    sound/music.c
    sound/soundclass.c
    sound/game_sound.c
    sound/fallen_cue.c
    sound/ambient.c
    game/ai.c
    game/game_speed.c
    game/ai_influence.c
    game/ai_htn.c
    game/ai_squad.c
    game/ai_facts.c
    game/ai_goap.c
    game/ai_tasknet.c
    game/ai_plan.c
    game/tnt.c
    game/world.c
    game/sim_rand.c
    game/sim_hash.c
    game/battle_record.c
    game/economy.c
    game/moveinfo.c
    game/pathing.c
    game/occupancy.c
    game/shot_path.c
    game/fog.c
    game/features.c
    game/mission.c
    game/mission_script.c
    game/map_scenario.c
    game/sides.c
    core/dataset.c
    render/palette.c
    render/pal_lookup.c
    render/gaf.c
    render/blit.c
    render/font.c
    render/ui.c
    render/bink_player.c
    sound/clip_audio.c
    render/terrain.c
    render/tak_gpu.c
    render/jpg_decode.c
    render/minimap.c
    render/units.c
    render/view_shake.c
    render/obj3d.c
    render/tex_atlas.c
    render/cob.c
    render/cob_vm.c
    render/debug_panel.c
    platform/sdl2_platform.c
    ${TAK_VIEW_SOURCES}
    ${TAK_NET_SOURCES}
    ${TAK_THIRD_PARTY_SOURCES}
)

# ── The simulation's own trigonometry ───────────────────────────────────────
# Built for the browser too, and deliberately before the return below:
# it needs no game data and no SDL, and the browser is one of the
# platforms whose arithmetic has to agree. See src/core/trig.c.
add_executable(test_trig
    core/test_trig.c
    core/trig.c
)

target_include_directories(test_trig PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

if(NOT MSVC AND NOT EMSCRIPTEN)
    target_link_libraries(test_trig PRIVATE m)
endif()

# ── The 3D view's camera, pinned in numbers ─────────────────────────
# No SDL and no data, built for the browser too, so the pointer lands
# on the same ground on every platform. See src/render/camera3d.c.
add_executable(test_camera3d
    render/test_camera3d.c
    render/camera3d.c
)

target_include_directories(test_camera3d PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

if(NOT MSVC AND NOT EMSCRIPTEN)
    target_link_libraries(test_camera3d PRIVATE m)
endif()

# ── Tests + tools (native only) ─────────────────────────────────────────────
# The browser build produces just the game, the trig gate above, and
# nothing else; ctest targets and inspectors stay desktop-side.

# ── The cross-platform simulation gate ──────────────────────────────
# Also built for the browser, and for the same reason as test_trig
# above: it needs no game data, and the browser is one of the platforms
# whose simulation has to agree. It runs a synthetic battle through the
# real mover and the real combat path and pins TAK_SimHash over it. See
# src/game/sim_probe.c.
add_executable(test_sim_probe
    game/sim_probe.c
    ${TAK_SCREEN_TEST_SOURCES}
)
target_include_directories(test_sim_probe PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(test_sim_probe PRIVATE
    SDL_MAIN_HANDLED
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)
target_link_libraries(test_sim_probe PRIVATE SDL2::SDL2)
if(AVCODEC_LIBRARY)
    target_include_directories(test_sim_probe PRIVATE ${AVCODEC_INCLUDE_DIR})
    target_link_libraries(test_sim_probe PRIVATE ${TAK_FFMPEG_LIBS})
endif()
if(WIN32)
    target_link_libraries(test_sim_probe PRIVATE user32 gdi32 winmm ws2_32 advapi32)
    add_dependencies(test_sim_probe tak_sdl2_runtime)
endif()
if(NOT MSVC AND NOT EMSCRIPTEN)
    target_link_libraries(test_sim_probe PRIVATE m)
endif()

# The screen to world mapping, pinned in numbers. No SDL and no data,
# built for the browser too, so a click lands on the same world pixel
# on every platform we ship. See src/ui/click_map.c.
add_executable(test_click_map
    ui/test_click_map.c
    ui/click_map.c
)

target_include_directories(test_click_map PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

# The battle screen's regions at each screen size, pinned in numbers.
add_executable(test_hud_layout
    ui/test_hud_layout.c
    ui/hud_layout.c
)

target_include_directories(test_hud_layout PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

if(EMSCRIPTEN)
    return()
endif()

# ── TDF parser tests ─────────────────────────────────────────────────────────
# Uses the real tak_memory allocator. The historical tak_memory_stub.c is
# kept around but no longer compiled into any target.
add_executable(test_tdf_parser
    core/parser/test_tdf_parser.c
    core/parser/tdf_parser.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${CMAKE_SOURCE_DIR}/third_party/miniz.c
)

target_include_directories(test_tdf_parser PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)

# ── GUI loader tests ────────────────────────────────────────────────────────
add_executable(test_gui_loader
    ui/test_gui_loader.c
    ui/gui_loader.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/util.c
    core/io.c
    ${TAK_THIRD_PARTY_SOURCES}
)
target_include_directories(test_gui_loader PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_link_libraries(test_gui_loader PRIVATE SDL2::SDL2 SDL2::SDL2main)
if(WIN32)
    add_dependencies(test_gui_loader tak_sdl2_runtime)
endif()
# ── UI screens smoke tests ─────────────────────────────────────────────────

add_executable(test_ui_screens
    ui/test_ui_screens.c
    ${TAK_SCREEN_TEST_SOURCES}
)
target_include_directories(test_ui_screens PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_link_libraries(test_ui_screens PRIVATE SDL2::SDL2 SDL2::SDL2main)
if(AVCODEC_LIBRARY)
    target_include_directories(test_ui_screens PRIVATE ${AVCODEC_INCLUDE_DIR})
    target_link_libraries(test_ui_screens PRIVATE
        ${TAK_FFMPEG_LIBS})
endif()
if(WIN32)
    target_link_libraries(test_ui_screens PRIVATE user32 gdi32 winmm ws2_32 advapi32)
    add_dependencies(test_ui_screens tak_sdl2_runtime)
endif()
target_compile_definitions(test_ui_screens PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)


# The unit stall soak harness (issue #60). Same engine sources as the
# screen tests, its own main, so it can run alone.
add_executable(test_unit_stall
    ui/test_unit_stall.c
    game/maps.c
    render/main_menu.c
    ui/ingame_menu.c
    ui/perf_probe.c
    ui/gui_loader.c
    ui/gui_render.c
    ui/simple_screen.c
    ui/battle_setup.c
    ui/map_browser.c
    ui/multiplayer.c
    ui/map_transfer.c
    game/map_share.c
    game/shipped_maps.c
    ui/select_game.c
    ui/net_session.c
    net/player_id.c
    game/data_fingerprint.c
    core/modset.c
    core/mod_registry.c
    core/mod_install.c
    net/http_get.c
    ui/mod_fetch.c
    net/client.c
    net/ws.c
    net/ws_conn.c
    net/link_native.c
    net/link_web.c
    net/net_socket.c
    ui/translate.c
    ui/options.c
    ui/keybinds_screen.c
    ui/rules_dialog.c
    ui/keybinds_view.c
    ui/loading.c
    ui/credits.c
    ui/story.c
    ui/ingame.c
    ui/click_map.c
    ui/hud_layout.c
    ui/hud_info.c
    ui/ingame_debug_keys.c
    ui/ingame_keys.c
    ui/keybinds.c
    ui/keybinds_store.c
    ui/capture.c
    ui/save_browser.c
    ui/build_line.c
    ui/replay_session.c
    ui/web_stats.c
    ui/message_box.c
    ui/briefing.c
    ui/game_info.c
    game/savelist.c
    game/savegame.c
    game/sim_hash.c
    game/map_fingerprint.c
    core/savefile.c
    core/sha256.c
    ui/ingame_menu.c
    ui/perf_probe.c
    ui/chat.c
    ui/console_cmd.c
    ui/end_screen.c
    ui/camera.c
    ui/hud.c
    ui/hud_cursor.c
    ui/hud_text.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/parser/tdf_parser.c
    net/protocol.c
    core/memory.c
    core/crash.c
    core/settings.c
    core/paths.c
    core/util.c
    core/trig.c
    core/io.c
    core/game_loop.c
    core/battle_config.c
    core/rules.c
    core/dataset.c
    sound/sound.c
    sound/music.c
    sound/soundclass.c
    sound/game_sound.c
    sound/fallen_cue.c
    sound/ambient.c
    game/ai.c
    game/game_speed.c
    game/ai_influence.c
    game/ai_htn.c
    game/ai_squad.c
    game/ai_facts.c
    game/ai_goap.c
    game/ai_tasknet.c
    game/ai_plan.c
    game/tnt.c
    game/world.c
    game/sim_rand.c
    game/sim_hash.c
    net/commands.c
    net/command_queue.c
    net/replay.c
    net/command_emit.c
    net/match.c
    net/command_exec.c
    game/battle_record.c
    game/economy.c
    game/moveinfo.c
    game/pathing.c
    game/occupancy.c
    game/shot_path.c
    game/fog.c
    game/features.c
    game/mission.c
    game/mission_script.c
    game/map_scenario.c
    game/sides.c
    render/palette.c
    render/pal_lookup.c
    render/gaf.c
    render/blit.c
    render/font.c
    render/ui.c
    render/bink_player.c
    sound/clip_audio.c
    render/terrain.c
    render/tak_gpu.c
    render/jpg_decode.c
    render/minimap.c
    render/units.c
    render/view_shake.c
    render/obj3d.c
    render/tex_atlas.c
    render/cob.c
    render/cob_vm.c
    render/debug_panel.c
    platform/sdl2_platform.c
    ${TAK_VIEW_SOURCES}
    ${TAK_THIRD_PARTY_SOURCES}
)
target_include_directories(test_unit_stall PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_link_libraries(test_unit_stall PRIVATE SDL2::SDL2 SDL2::SDL2main)
if(AVCODEC_LIBRARY)
    target_include_directories(test_unit_stall PRIVATE ${AVCODEC_INCLUDE_DIR})
    target_link_libraries(test_unit_stall PRIVATE
        ${TAK_FFMPEG_LIBS})
endif()
if(WIN32)
    target_link_libraries(test_unit_stall PRIVATE user32 gdi32 winmm ws2_32 advapi32)
    add_dependencies(test_unit_stall tak_sdl2_runtime)
endif()
target_compile_definitions(test_unit_stall PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

target_compile_definitions(test_gui_loader PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

# test_movement: the same engine, driven with synthetic defs and a
# synthetic world, so movement runs in CI with no game files.
add_executable(test_movement
    render/test_movement.c
    ${TAK_SCREEN_TEST_SOURCES}
)
target_include_directories(test_movement PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_link_libraries(test_movement PRIVATE SDL2::SDL2 SDL2::SDL2main)
if(AVCODEC_LIBRARY)
    target_include_directories(test_movement PRIVATE ${AVCODEC_INCLUDE_DIR})
    target_link_libraries(test_movement PRIVATE
        ${TAK_FFMPEG_LIBS})
endif()
if(WIN32)
    target_link_libraries(test_movement PRIVATE user32 gdi32 winmm ws2_32 advapi32)
    add_dependencies(test_movement tak_sdl2_runtime)
endif()
target_compile_definitions(test_movement PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

# test_line_of_fire: shots meet what they fly into and a side takes on
# only what it sees, on the same synthetic world with no game files.
add_executable(test_line_of_fire
    render/test_line_of_fire.c
    ${TAK_SCREEN_TEST_SOURCES}
)
target_include_directories(test_line_of_fire PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_link_libraries(test_line_of_fire PRIVATE SDL2::SDL2 SDL2::SDL2main)
if(AVCODEC_LIBRARY)
    target_include_directories(test_line_of_fire PRIVATE ${AVCODEC_INCLUDE_DIR})
    target_link_libraries(test_line_of_fire PRIVATE
        ${TAK_FFMPEG_LIBS})
endif()
if(WIN32)
    target_link_libraries(test_line_of_fire PRIVATE user32 gdi32 winmm ws2_32 advapi32)
    add_dependencies(test_line_of_fire tak_sdl2_runtime)
endif()
target_compile_definitions(test_line_of_fire PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

# test_command_pipeline: the same engine, driven with synthetic defs
# and a synthetic world, so the command path runs in CI with no game
# files.
add_executable(test_command_pipeline
    net/test_command_pipeline.c
    ${TAK_SCREEN_TEST_SOURCES}
    # The real relay, for a drop in played through it (#292).
    net/relay.c
    net/room.c
    net/turnclock.c
    net/ledger.c
)
target_include_directories(test_command_pipeline PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_link_libraries(test_command_pipeline PRIVATE SDL2::SDL2 SDL2::SDL2main)
if(AVCODEC_LIBRARY)
    target_include_directories(test_command_pipeline PRIVATE ${AVCODEC_INCLUDE_DIR})
    target_link_libraries(test_command_pipeline PRIVATE
        ${TAK_FFMPEG_LIBS})
endif()
if(WIN32)
    target_link_libraries(test_command_pipeline PRIVATE user32 gdi32 winmm ws2_32 advapi32)
    add_dependencies(test_command_pipeline tak_sdl2_runtime)
endif()
target_compile_definitions(test_command_pipeline PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

# test_capture: the fixed fog capture's flags, fog dump and scout walk,
# with a synthetic world, so it runs in CI with no game files.
add_executable(test_capture
    ui/test_capture.c
    ${TAK_SCREEN_TEST_SOURCES}
)
target_include_directories(test_capture PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_link_libraries(test_capture PRIVATE SDL2::SDL2 SDL2::SDL2main)
if(AVCODEC_LIBRARY)
    target_include_directories(test_capture PRIVATE ${AVCODEC_INCLUDE_DIR})
    target_link_libraries(test_capture PRIVATE
        ${TAK_FFMPEG_LIBS})
endif()
if(WIN32)
    target_link_libraries(test_capture PRIVATE user32 gdi32 winmm ws2_32 advapi32)
    add_dependencies(test_capture tak_sdl2_runtime)
endif()
target_compile_definitions(test_capture PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

# test_build_facing: buildings placed turned, with synthetic defs and a
# synthetic world, so it runs in CI with no game files.
add_executable(test_build_facing
    render/test_build_facing.c
    ${TAK_SCREEN_TEST_SOURCES}
)
target_include_directories(test_build_facing PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_link_libraries(test_build_facing PRIVATE SDL2::SDL2 SDL2::SDL2main)
if(AVCODEC_LIBRARY)
    target_include_directories(test_build_facing PRIVATE ${AVCODEC_INCLUDE_DIR})
    target_link_libraries(test_build_facing PRIVATE
        ${TAK_FFMPEG_LIBS})
endif()
if(WIN32)
    target_link_libraries(test_build_facing PRIVATE user32 gdi32 winmm ws2_32 advapi32)
    add_dependencies(test_build_facing tak_sdl2_runtime)
endif()
target_compile_definitions(test_build_facing PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

# test_orders: factory queues, rally points, Shift queued orders and
# turned gates, with synthetic defs and a flat world.
add_executable(test_orders
    render/test_orders.c
    ${TAK_SCREEN_TEST_SOURCES}
)
target_include_directories(test_orders PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_link_libraries(test_orders PRIVATE SDL2::SDL2 SDL2::SDL2main)
if(AVCODEC_LIBRARY)
    target_include_directories(test_orders PRIVATE ${AVCODEC_INCLUDE_DIR})
    target_link_libraries(test_orders PRIVATE
        ${TAK_FFMPEG_LIBS})
endif()
if(WIN32)
    target_link_libraries(test_orders PRIVATE user32 gdi32 winmm ws2_32 advapi32)
    add_dependencies(test_orders tak_sdl2_runtime)
endif()
target_compile_definitions(test_orders PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

# Simulation modules that must stay integer only. The list grows with
# each new one: see cmake/float_guard.cmake.
set(TAK_INTEGER_ONLY_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/game/occupancy.c
    ${CMAKE_CURRENT_SOURCE_DIR}/game/shot_path.c
    ${CMAKE_CURRENT_SOURCE_DIR}/game/pathing.c
    ${CMAKE_CURRENT_SOURCE_DIR}/game/moveinfo.c
    ${CMAKE_CURRENT_SOURCE_DIR}/game/ai_influence.c
    ${CMAKE_CURRENT_SOURCE_DIR}/game/ai_htn.c
    ${CMAKE_CURRENT_SOURCE_DIR}/game/ai_squad.c
    ${CMAKE_CURRENT_SOURCE_DIR}/game/ai_facts.c
    ${CMAKE_CURRENT_SOURCE_DIR}/game/ai_goap.c
    ${CMAKE_CURRENT_SOURCE_DIR}/game/ai_tasknet.c
    ${CMAKE_CURRENT_SOURCE_DIR}/game/ai_plan.c
    ${CMAKE_CURRENT_SOURCE_DIR}/net/commands.c
)
string(JOIN "|" TAK_INTEGER_ONLY_ARG ${TAK_INTEGER_ONLY_SOURCES})

# Files that may use float but must take their trigonometry from
# include/tak_trig.h rather than the platform's libm. units.c writes
# heading, pitch and the subpixel position, all of which the sim hash
# reads, and tak_math.h is the shared 3D header it builds poses with.
# The rest were already clean when the guard was written and are named
# so they stay that way. Files that may not use float at all are in
# TAK_INTEGER_ONLY_SOURCES above instead. See cmake/libm_guard.cmake.
set(TAK_OWN_TRIG_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/render/units.c
    ${CMAKE_CURRENT_SOURCE_DIR}/render/cob.c
    ${CMAKE_CURRENT_SOURCE_DIR}/render/cob_vm.c
    ${CMAKE_CURRENT_SOURCE_DIR}/render/obj3d.c
    ${CMAKE_CURRENT_SOURCE_DIR}/render/terrain.c
    ${CMAKE_CURRENT_SOURCE_DIR}/game/world.c
    ${CMAKE_CURRENT_SOURCE_DIR}/game/economy.c
    ${CMAKE_CURRENT_SOURCE_DIR}/game/features.c
    ${CMAKE_CURRENT_SOURCE_DIR}/game/fog.c
    ${CMAKE_CURRENT_SOURCE_DIR}/game/ai.c
    ${CMAKE_CURRENT_SOURCE_DIR}/game/mission.c
    ${CMAKE_CURRENT_SOURCE_DIR}/game/mission_script.c
    ${CMAKE_CURRENT_SOURCE_DIR}/game/map_scenario.c
    ${CMAKE_CURRENT_SOURCE_DIR}/game/sim_rand.c
    ${CMAKE_CURRENT_SOURCE_DIR}/game/sim_hash.c
    ${CMAKE_CURRENT_SOURCE_DIR}/game/game_speed.c
    ${CMAKE_CURRENT_SOURCE_DIR}/net/command_exec.c
    ${CMAKE_CURRENT_SOURCE_DIR}/net/command_queue.c
    ${CMAKE_CURRENT_SOURCE_DIR}/net/match.c
    ${CMAKE_SOURCE_DIR}/include/tak_math.h
)
string(JOIN "|" TAK_OWN_TRIG_ARG ${TAK_OWN_TRIG_SOURCES})

# ── HPI decompression + public API tests ────────────────────────────────────
# Writing an archive the reader takes back, file for file. Data free.
add_executable(test_hpi_write
    core/hpi/test_hpi_write.c
    core/hpi/hpi.c
    core/hpi/hpi_decompress.c
    core/hpi/hpi_write.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)
target_include_directories(test_hpi_write PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)

add_executable(test_hpi
    core/hpi/test_hpi.c
    core/hpi/hpi.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)

target_include_directories(test_hpi PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)

target_compile_definitions(test_hpi PRIVATE
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

# ── Cross-platform I/O tests ────────────────────────────────────────────────
add_executable(test_io
    core/test_io.c
    core/io.c
)

# The harness itself. It prints the per case elapsed time every suite in
# the tree reports through, so that line gets its own tests. No game data.
add_executable(test_framework_self
    core/test_framework_self.c
)

target_include_directories(test_framework_self PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

# The shared glob matcher. No game data, so it runs everywhere.
add_executable(test_util
    core/test_util.c
    core/util.c
    core/memory.c
)

target_include_directories(test_util PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

target_include_directories(test_io PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

# ── HPI VFS tests ───────────────────────────────────────────────────────────
add_executable(test_hpi_vfs
    core/hpi/test_hpi_vfs.c
    core/hpi/hpi_vfs.c
    game/data_fingerprint.c
    core/modset.c
    core/sha256.c
    core/hpi/hpi.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)

target_include_directories(test_hpi_vfs PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)

target_compile_definitions(test_hpi_vfs PRIVATE
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

# ── Mod set tests ──────────────────────────────────────────────────────────
# A few text files in a scratch folder, so CI runs it.
add_executable(test_modset
    core/test_modset.c
    core/modset.c
    core/memory.c
)

target_include_directories(test_modset PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

# ── Mod registry tests ─────────────────────────────────────────────────────
# The registry file, the check on a download, installs into a scratch
# folder, and the relay's download stream. Synthetic zips and archives,
# so CI runs it.
add_executable(test_mod_registry
    core/test_mod_registry.c
    core/mod_registry.c
    core/mod_install.c
    core/modset.c
    core/sha256.c
    net/mod_proxy.c
    net/http_api.c
    net/stats.c
    net/ws.c
    net/ledger.c
    net/protocol.c
    game/data_fingerprint.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)

target_include_directories(test_mod_registry PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(test_mod_registry PRIVATE
    TAK_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)

# Join in the desktop lobby on a game whose mod the registry has, against
# a loopback server. Data free, so CI runs it.
add_executable(test_mod_fetch
    ui/test_mod_fetch.c
    ui/mod_fetch.c
    net/http_get.c
    net/net_socket.c
    core/mod_registry.c
    core/mod_install.c
    core/modset.c
    core/sha256.c
    core/settings.c
    core/paths.c
    core/util.c
    core/memory.c
    ${TAK_THIRD_PARTY_SOURCES}
)
target_include_directories(test_mod_fetch PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
    ${CMAKE_CURRENT_SOURCE_DIR}/net
)
target_compile_definitions(test_mod_fetch PRIVATE SDL_MAIN_HANDLED)
target_link_libraries(test_mod_fetch PRIVATE SDL2::SDL2)
if(WIN32)
    target_link_libraries(test_mod_fetch PRIVATE ws2_32)
    add_dependencies(test_mod_fetch tak_sdl2_runtime)
endif()

# ── Data set detection tests ───────────────────────────────────────────────
# Synthetic archives only, so CI runs it.
add_executable(test_dataset
    core/test_dataset.c
    core/dataset.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)

target_include_directories(test_dataset PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)

# ── Side table tests ───────────────────────────────────────────────────────
# Synthetic archives only, so CI runs it.
add_executable(test_sides
    game/test_sides.c
    game/sides.c
    core/dataset.c
    core/parser/tdf_parser.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)

target_include_directories(test_sides PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)

# ── Map fingerprint tests ───────────────────────────────────────────────────
add_executable(test_map_fingerprint
    game/test_map_fingerprint.c
    game/map_fingerprint.c
    game/maps.c
    core/sha256.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)

target_include_directories(test_map_fingerprint PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)

target_compile_definitions(test_map_fingerprint PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

# ── Map source tests ────────────────────────────────────────────────────────
add_executable(test_maps
    game/test_maps.c
    game/maps.c
    game/map_share.c
    game/shipped_maps.c
    game/map_fingerprint.c
    ui/map_browser.c
    ui/translate.c
    core/battle_config.c
    core/rules.c
    core/parser/tdf_parser.c
    core/sha256.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)

target_include_directories(test_maps PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(test_maps PRIVATE SDL_MAIN_HANDLED)
target_link_libraries(test_maps PRIVATE SDL2::SDL2)

# ── Game loop timer tests ───────────────────────────────────────────────────
add_executable(test_gameloop
    core/test_gameloop.c
    core/game_loop.c
)

target_include_directories(test_gameloop PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

target_link_libraries(test_gameloop PRIVATE
    SDL2::SDL2
    SDL2::SDL2main
)

if(WIN32)
    add_dependencies(test_gameloop tak_sdl2_runtime)
endif()

# ── Memory allocator tests ───────────────────────────────────────────────────
# Where the game writes the player's own files. Data free, so CI runs it.
add_executable(test_paths
    core/test_paths.c
    core/paths.c
    core/settings.c
    core/util.c
    core/memory.c
)

target_include_directories(test_paths PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

target_compile_definitions(test_paths PRIVATE SDL_MAIN_HANDLED)
target_link_libraries(test_paths PRIVATE SDL2::SDL2)

if(WIN32)
    add_dependencies(test_paths tak_sdl2_runtime)
endif()

# The .oksave container. Data free, so CI runs it.
add_executable(test_savefile
    core/test_savefile.c
    core/savefile.c
    core/sha256.c
    core/memory.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)

target_include_directories(test_savefile PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)

add_executable(test_memory
    core/test_memory.c
    core/memory.c
    core/util.c
)

target_include_directories(test_memory PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

# ── Sound layer tests (device-free) ────────────────────────────────────
add_executable(test_sound
    sound/test_sound.c
    sound/sound.c
    sound/soundclass.c
    sound/game_sound.c
    sound/fallen_cue.c
    sound/music.c
    game/sides.c
    core/dataset.c
    core/parser/tdf_parser.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)

target_include_directories(test_sound PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(test_sound PRIVATE
    TAK_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)

# ── Palette tests ────────────────────────────────────────────────────────
add_executable(test_palette
    render/test_palette.c
    render/palette.c
    render/pal_lookup.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)

target_include_directories(test_palette PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)

target_compile_definitions(test_palette PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

target_link_libraries(test_palette PRIVATE
    SDL2::SDL2
    SDL2::SDL2main
)

if(WIN32)
    add_dependencies(test_palette tak_sdl2_runtime)
endif()

# ── TNT loader tests ─────────────────────────────────────────────────────
add_executable(test_tnt
    game/test_tnt.c
    game/maps.c
    game/tnt.c
    core/parser/tdf_parser.c
    render/palette.c
    render/pal_lookup.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)

target_include_directories(test_tnt PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)

target_compile_definitions(test_tnt PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

target_link_libraries(test_tnt PRIVATE
    SDL2::SDL2
    SDL2::SDL2main
)

if(WIN32)
    add_dependencies(test_tnt tak_sdl2_runtime)
endif()

# ── 3DO parser tests (Phase C M2) ────────────────────────────────────────
add_executable(test_obj3d
    render/test_obj3d.c
    render/obj3d.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)
target_include_directories(test_obj3d PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(test_obj3d PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

# ── glTF reader tests ────────────────────────────────────
# Builds .glb files in memory and reads them back, so it needs no game
# data and runs wherever CI runs.
add_executable(test_gltf
    render/test_gltf.c
    render/gltf.c
    render/model_gltf.c
    render/png_decode.c
    render/jpg_decode.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    core/crash.c
    ${TAK_THIRD_PARTY_SOURCES}
)
target_include_directories(test_gltf PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(test_gltf PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)
target_link_libraries(test_gltf PRIVATE SDL2::SDL2 SDL2::SDL2main)
if(WIN32)
    target_link_libraries(test_gltf PRIVATE dbghelp)
endif()

# ── JPG decode tests (M5) ────────────────────────────────────────────────
add_executable(test_jpg
    render/test_jpg.c
    render/jpg_decode.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)
target_include_directories(test_jpg PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(test_jpg PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)
target_link_libraries(test_jpg PRIVATE SDL2::SDL2 SDL2::SDL2main)
if(AVCODEC_LIBRARY)
    target_include_directories(test_jpg PRIVATE ${AVCODEC_INCLUDE_DIR})
    target_link_libraries(test_jpg PRIVATE
        ${TAK_FFMPEG_LIBS})
endif()
if(WIN32)
    add_dependencies(test_jpg tak_sdl2_runtime)
endif()

# ── Blit tests (Blit_RGBA_Opaque) ────────────────────────────────────────
add_executable(test_blit
    render/test_blit.c
    render/blit.c
)

target_include_directories(test_blit PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

target_link_libraries(test_blit PRIVATE
    SDL2::SDL2
    SDL2::SDL2main
)

if(WIN32)
    add_dependencies(test_blit tak_sdl2_runtime)
endif()

# ── GAF loader tests ─────────────────────────────────────────────────────
add_executable(test_gaf
    render/test_gaf.c
    render/gaf.c
    render/palette.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)

target_include_directories(test_gaf PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)

target_compile_definitions(test_gaf PRIVATE
    TAK_GAME_DIR="${TAK_GAME_DIR}"
    TAK_DATA_DIR="${TAK_DATA_DIR}"
)

target_link_libraries(test_gaf PRIVATE
    SDL2::SDL2
    SDL2::SDL2main
)

if(WIN32)
    add_dependencies(test_gaf tak_sdl2_runtime)
endif()

# ── Install rules ────────────────────────────────────────────────────────────
install(TARGETS tak-re RUNTIME DESTINATION bin)

# ── Phase C recon: cross-reference textures ───────────────────────────
add_executable(probe_textures
    ${CMAKE_SOURCE_DIR}/tools/probe_textures.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)
target_include_directories(probe_textures PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(probe_textures PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

# ── Phase C recon: dump a 3DO file ─────────────────────────────────────
add_executable(probe_3do
    ${CMAKE_SOURCE_DIR}/tools/probe_3do.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)
target_include_directories(probe_3do PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(probe_3do PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

# ── Phase C recon: list unit FBIs ──────────────────────────────────────
add_executable(probe_units
    ${CMAKE_SOURCE_DIR}/tools/probe_units.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)
target_include_directories(probe_units PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(probe_units PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

# ── COB parser tests (Phase D M1) ─────────────────────────────────────
add_executable(test_cob
    render/test_cob.c
    render/cob.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)
target_include_directories(test_cob PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(test_cob PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

# ── COB VM tests (Phase D M2+) ────────────────────────────────────────
add_executable(test_cob_vm
    render/test_cob_vm.c
    render/cob.c
    render/cob_vm.c
    game/sim_rand.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)
target_include_directories(test_cob_vm PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(test_cob_vm PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

# ── Probe: list entries in an in-game HUD GAF ─────────────────────────
add_executable(probe_hud_gaf
    ${CMAKE_SOURCE_DIR}/tools/probe_hud_gaf.c
    render/gaf.c
    render/palette.c
    render/pal_lookup.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)
target_include_directories(probe_hud_gaf PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(probe_hud_gaf PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)
target_link_libraries(probe_hud_gaf PRIVATE SDL2::SDL2 SDL2::SDL2main)

# ── Probe: dump COB script binary structure ───────────────────────────
add_executable(probe_cob
    ${CMAKE_SOURCE_DIR}/tools/probe_cob.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)
target_include_directories(probe_cob PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(probe_cob PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

# ── Probe: dump Zhon monarch texture palette indices ──────────────────
add_executable(cob_inspect
    ${CMAKE_SOURCE_DIR}/tools/cob_inspect.c
    render/cob.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)
target_include_directories(cob_inspect PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(cob_inspect PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

add_executable(probe_zhn_pixels
    ${CMAKE_SOURCE_DIR}/tools/probe_zhn_pixels.c
    render/gaf.c
    render/palette.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)
target_include_directories(probe_zhn_pixels PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(probe_zhn_pixels PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)
target_link_libraries(probe_zhn_pixels PRIVATE SDL2::SDL2 SDL2::SDL2main)
if(WIN32)
    add_dependencies(probe_zhn_pixels tak_sdl2_runtime)
endif()

# ── Phase B2 recon tool (R1..R5) ───────────────────────────────────────
add_executable(recon_terrain
    ${CMAKE_SOURCE_DIR}/tools/recon_terrain.c
    game/tnt.c
    render/palette.c
    render/pal_lookup.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)
target_include_directories(recon_terrain PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(recon_terrain PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)
target_link_libraries(recon_terrain PRIVATE SDL2::SDL2 SDL2::SDL2main)
if(WIN32)
    add_dependencies(recon_terrain tak_sdl2_runtime)
endif()

# ── Economy unit tests ──────────────────────────────────────────────
# A file out of the archives, for looking at what an install ships.
add_executable(hpi_cat
    ${CMAKE_SOURCE_DIR}/tools/hpi_cat.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)
target_include_directories(hpi_cat PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(hpi_cat PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

add_executable(map_inspect
    ${CMAKE_SOURCE_DIR}/tools/map_inspect.c
    game/map_fingerprint.c
    game/maps.c
    game/tnt.c
    core/sha256.c
    render/palette.c
    render/pal_lookup.c
    core/parser/tdf_parser.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)
target_include_directories(map_inspect PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(map_inspect PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)
target_link_libraries(map_inspect PRIVATE SDL2::SDL2 SDL2::SDL2main)
if(WIN32)
    add_dependencies(map_inspect tak_sdl2_runtime)
endif()

add_executable(asset_validate
    ${CMAKE_SOURCE_DIR}/tools/asset_validate.c
    core/parser/tdf_parser.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)
target_include_directories(asset_validate PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(asset_validate PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

# A mission's order lists and its map script, against a unit store of
# the test's own. --data plays the first shipped mission's script.
add_executable(test_mission_script
    game/test_mission_script.c
    game/mission_script.c
    game/mission.c
    game/sim_rand.c
    render/cob.c
    render/cob_vm.c
    core/parser/tdf_parser.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)
target_include_directories(test_mission_script PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(test_mission_script PRIVATE
    SDL_MAIN_HANDLED
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)
target_link_libraries(test_mission_script PRIVATE SDL2::SDL2)

add_executable(test_mission
    game/test_mission.c
    game/mission.c
    core/parser/tdf_parser.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)
target_include_directories(test_mission PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(test_mission PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

add_executable(test_economy
    game/test_economy.c
    game/economy.c
)
target_include_directories(test_economy PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

add_executable(test_ai_planners
    game/test_ai_planners.c
    game/ai_facts.c
    game/ai_goap.c
    game/ai_tasknet.c
    game/ai_squad.c
)
target_include_directories(test_ai_planners PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

add_executable(test_view_shake
    render/test_view_shake.c
    render/view_shake.c
)
target_include_directories(test_view_shake PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

add_executable(test_pathing
    game/test_pathing.c
    game/pathing.c
    game/occupancy.c
    core/memory.c
)
target_include_directories(test_pathing PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_link_libraries(test_pathing PRIVATE SDL2::SDL2 SDL2::SDL2main)

add_executable(test_moveinfo
    game/test_moveinfo.c
    game/moveinfo.c
    core/parser/tdf_parser.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/util.c
    core/io.c
    ${TAK_THIRD_PARTY_SOURCES}
)
target_include_directories(test_moveinfo PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(test_moveinfo PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

add_executable(test_ai
    game/test_ai.c
    game/ai.c
    core/trig.c
    game/ai_influence.c
    game/ai_htn.c
    game/ai_squad.c
    game/ai_facts.c
    game/ai_goap.c
    game/ai_tasknet.c
    game/ai_plan.c
)
target_include_directories(test_ai PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(test_ai PRIVATE SDL_MAIN_HANDLED)
target_link_libraries(test_ai PRIVATE SDL2::SDL2)

# The AI's per-think census against the per-builder scan it replaced:
# the same orders over random populations, and a --bench mode.
add_executable(test_ai_census
    game/test_ai_census.c
    game/ai.c
    core/trig.c
    game/ai_influence.c
    game/ai_htn.c
    game/ai_squad.c
    game/ai_facts.c
    game/ai_goap.c
    game/ai_tasknet.c
    game/ai_plan.c
)
target_include_directories(test_ai_census PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(test_ai_census PRIVATE SDL_MAIN_HANDLED)
target_link_libraries(test_ai_census PRIVATE SDL2::SDL2)

# The game state inside the save container. The headless entry point:
# it writes and reads a save with no platform and no window. The test
# owns the world and both registries, so savegame.c reads them through
# the same accessors the engine uses.
add_executable(test_savegame
    game/test_savegame.c
    game/battle_record.c
    game/savegame.c
    game/occupancy.c
    game/sim_hash.c
    game/sim_rand.c
    game/map_fingerprint.c
    game/maps.c
    core/savefile.c
    core/sha256.c
    core/battle_config.c
    core/rules.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)
target_include_directories(test_savegame PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(test_savegame PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)
# tak_world.h reaches tak_platform.h, which includes SDL.h, so the
# headers have to be on the include path. The test opens no window and
# starts no SDL subsystem.
target_compile_definitions(test_savegame PRIVATE SDL_MAIN_HANDLED)
# The allocator's debug mode fills a freed block with a poison byte, so
# a save refusal that names a string the reader has already freed fails
# here on every platform instead of only on the ones whose system
# allocator happens to scribble. Nothing else in this target reads
# TAK_DEBUG, and no shipping build is affected.
target_compile_definitions(test_savegame PRIVATE TAK_DEBUG=1)
target_link_libraries(test_savegame PRIVATE SDL2::SDL2)
if(WIN32)
    add_dependencies(test_savegame tak_sdl2_runtime)
endif()

# One number for the whole simulation. The test owns the world and the
# unit array, so sim_hash.c reads them through the same accessors the
# engine uses. Data free, so CI runs it.
add_executable(test_sim_hash
    game/test_sim_hash.c
    game/sim_hash.c
    game/sim_rand.c
    core/rules.c
)
target_include_directories(test_sim_hash PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(test_sim_hash PRIVATE SDL_MAIN_HANDLED)
target_link_libraries(test_sim_hash PRIVATE SDL2::SDL2)

# A saved battle is the battle that was saved. The real engine on a
# real map: it saves part way through a skirmish, keeps running, then
# brings the battle back out of the file into a fresh world and
# compares the simulation hash tick for tick.
add_executable(test_savestate
    game/test_savestate.c
    game/savegame.c
    game/sim_hash.c
    game/map_fingerprint.c
    core/savefile.c
    core/sha256.c
    ${TAK_SCREEN_TEST_SOURCES}
)
target_include_directories(test_savestate PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_link_libraries(test_savestate PRIVATE SDL2::SDL2 SDL2::SDL2main)
if(AVCODEC_LIBRARY)
    target_include_directories(test_savestate PRIVATE ${AVCODEC_INCLUDE_DIR})
    target_link_libraries(test_savestate PRIVATE
        ${TAK_FFMPEG_LIBS})
endif()
if(WIN32)
    target_link_libraries(test_savestate PRIVATE user32 gdi32 winmm ws2_32 advapi32)
    add_dependencies(test_savestate tak_sdl2_runtime)
endif()
target_compile_definitions(test_savestate PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

# Renderer owned texture caches: a cached texture is never handed to a
# renderer that did not make it. A binary of its own because the
# fixture leaks one render target on purpose, which moves a pixel probe
# when it shares a process with one. Needs the game data.
add_executable(test_render_cache
    render/test_render_cache.c
    game/savegame.c
    game/sim_hash.c
    game/map_fingerprint.c
    core/savefile.c
    core/sha256.c
    ${TAK_SCREEN_TEST_SOURCES}
)
target_include_directories(test_render_cache PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_link_libraries(test_render_cache PRIVATE SDL2::SDL2 SDL2::SDL2main)
if(AVCODEC_LIBRARY)
    target_include_directories(test_render_cache PRIVATE ${AVCODEC_INCLUDE_DIR})
    target_link_libraries(test_render_cache PRIVATE
        ${TAK_FFMPEG_LIBS})
endif()
if(WIN32)
    target_link_libraries(test_render_cache PRIVATE user32 gdi32 winmm ws2_32 advapi32)
    add_dependencies(test_render_cache tak_sdl2_runtime)
endif()
target_compile_definitions(test_render_cache PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

# The 3D view leaves the classic view untouched: a toggle there and
# back gives byte identical classic pixels, the camera and selection
# survive, and the view's accessors hand out what it needs. Opens a
# window with a GL context and needs the game data.
add_executable(test_view3d
    render/test_view3d.c
    game/savegame.c
    game/sim_hash.c
    game/map_fingerprint.c
    core/savefile.c
    core/sha256.c
    ${TAK_SCREEN_TEST_SOURCES}
)
target_include_directories(test_view3d PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_link_libraries(test_view3d PRIVATE SDL2::SDL2 SDL2::SDL2main)
if(AVCODEC_LIBRARY)
    target_include_directories(test_view3d PRIVATE ${AVCODEC_INCLUDE_DIR})
    target_link_libraries(test_view3d PRIVATE
        ${TAK_FFMPEG_LIBS})
endif()
if(WIN32)
    target_link_libraries(test_view3d PRIVATE user32 gdi32 winmm ws2_32 advapi32)
    add_custom_command(TARGET test_view3d POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:SDL2::SDL2> $<TARGET_FILE_DIR:test_view3d>)
endif()
target_compile_definitions(test_view3d PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

# Game speed: the level, the range, the message, the timer that runs on
# it, and the proof that the simulation comes out the same at every
# speed for the same number of ticks. Data free, so CI runs it.
add_executable(test_game_speed
    game/test_game_speed.c
    game/game_speed.c
    game/sim_hash.c
    game/sim_rand.c
    core/rules.c
    core/game_loop.c
    ui/ingame_keys.c
    ui/keybinds.c
)
target_include_directories(test_game_speed PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(test_game_speed PRIVATE SDL_MAIN_HANDLED)
target_link_libraries(test_game_speed PRIVATE SDL2::SDL2)

# The debug hotkey decoder in a developer build, where the tools do
# exist and every one of them has to take Alt. Data free.
add_executable(test_ingame_debug_keys
    ui/test_ingame_debug_keys.c
    ui/ingame_debug_keys.c
)
target_include_directories(test_ingame_debug_keys PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(test_ingame_debug_keys PRIVATE SDL_MAIN_HANDLED TAK_DEBUG=1)
target_link_libraries(test_ingame_debug_keys PRIVATE SDL2::SDL2)

# The same file again, built the way a player's copy is built. Nothing
# it presses may reach a development tool. Data free.
add_executable(test_ingame_keys_shipped
    ui/test_ingame_debug_keys.c
    ui/ingame_debug_keys.c
)
target_include_directories(test_ingame_keys_shipped PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(test_ingame_keys_shipped PRIVATE SDL_MAIN_HANDLED)
target_link_libraries(test_ingame_keys_shipped PRIVATE SDL2::SDL2)

# The key table: the built in schemes, a player's own and its file,
# pressed through the decoders. Data free.
add_executable(test_keybinds
    ui/test_keybinds.c
    ui/keybinds.c
    ui/keybinds_store.c
    ui/ingame_keys.c
    core/settings.c
    core/paths.c
    core/util.c
    core/memory.c
)
target_include_directories(test_keybinds PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(test_keybinds PRIVATE SDL_MAIN_HANDLED)
target_link_libraries(test_keybinds PRIVATE SDL2::SDL2)

add_executable(test_fog
    game/test_fog.c
    game/fog.c
    core/memory.c
    core/trig.c
)
target_include_directories(test_fog PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(test_fog PRIVATE SDL_MAIN_HANDLED)
target_link_libraries(test_fog PRIVATE SDL2::SDL2)

add_executable(test_commands
    net/test_commands.c
    net/commands.c
)
target_include_directories(test_commands PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

# test_replay: the replay file on its own, written and read back with
# synthetic commands, so it needs no game files and no world.
add_executable(test_replay
    net/test_replay.c
    net/replay.c
    net/commands.c
    core/battle_config.c
    core/rules.c
    game/data_fingerprint.c
    core/hpi/hpi_vfs.c
    core/modset.c
    core/sha256.c
    core/hpi/hpi.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)
target_include_directories(test_replay PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)

# ── Relay protocol codec ────────────────────────────────────────────────────
# The relay core is a pure state machine with no sockets in it, so its tests
# are data free and run everywhere.
add_executable(test_protocol
    net/test_protocol.c
    net/protocol.c
    core/rules.c
)
target_include_directories(test_protocol PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

# ── WebSocket framing ───────────────────────────────────────────────────────
# RFC 6455, checked against the RFC's own published vectors. No sockets and
# no game data, so it runs everywhere CI runs.
add_executable(test_ws
    net/test_ws.c
    net/ws.c
)
target_include_directories(test_ws PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

# The mod registry the relay offers, carried in the binary so a deploy
# needs no file beside it. Editing the registry reconfigures.
set(TAK_MOD_REGISTRY_JSON ${CMAKE_SOURCE_DIR}/web/mods/registry.json)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${TAK_MOD_REGISTRY_JSON})
file(READ ${TAK_MOD_REGISTRY_JSON} _tak_mods_hex HEX)
string(LENGTH "${_tak_mods_hex}" _tak_mods_len)
math(EXPR _tak_mods_len "${_tak_mods_len} / 2")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _tak_mods_bytes "${_tak_mods_hex}")
file(WRITE ${CMAKE_BINARY_DIR}/generated/mod_registry_builtin.c.new
    "/* Generated from web/mods/registry.json by src/CMakeLists.txt. */\n"
    "#include <stddef.h>\n"
    "static const unsigned char k_json[] = {${_tak_mods_bytes}0};\n"
    "const char *const tak_mod_registry_json = (const char *)k_json;\n"
    "const size_t tak_mod_registry_json_len = ${_tak_mods_len};\n")
configure_file(${CMAKE_BINARY_DIR}/generated/mod_registry_builtin.c.new
               ${CMAKE_BINARY_DIR}/generated/mod_registry_builtin.c COPYONLY)

# okrelay: the dedicated relay server. The loop owns sockets and
# nothing else, because everything worth getting right is tested
# without a network in test_relay_loopback, test_ws and test_ws_conn.
add_executable(okrelay
    net/server_main.c
    net/net_socket.c
    net/ws_conn.c
    net/ws.c
    net/relay.c
    net/room.c
    net/turnclock.c
    net/protocol.c
    net/ledger.c
    net/player_id.c
    core/sha256.c
    net/http_api.c
    net/stats.c
    net/mod_proxy.c
    net/mod_fetch.c
    core/mod_registry.c
    ${CMAKE_BINARY_DIR}/generated/mod_registry_builtin.c
    core/battle_config.c
    core/rules.c
    core/memory.c
    core/util.c
)
# Mod downloads go out over https, which takes libcurl. A relay built
# without it answers 501 to a download and does everything else.
if(NOT EMSCRIPTEN)
    find_package(CURL QUIET)
endif()
if(CURL_FOUND)
    target_compile_definitions(okrelay PRIVATE TAK_RELAY_CURL=1)
    target_link_libraries(okrelay PRIVATE CURL::libcurl)
    message(STATUS "okrelay: mod downloads through libcurl ${CURL_VERSION_STRING}")
else()
    message(STATUS "okrelay: no libcurl, mod downloads answer 501")
endif()
# What is missing from that list is the point. No map fingerprint code,
# no VFS, no archive reader: the relay compares the 32 bytes a host's
# client computed and never computes one itself, so it cannot read a
# map even if someone asked it to.
target_include_directories(okrelay PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/net
)
if(WIN32)
    target_link_libraries(okrelay PRIVATE ws2_32)
endif()

# relay_smoke: one real client against one real relay over one real
# socket. Not a ctest case, because it needs a server to talk to and a
# port to talk on. See the file for how to run it.
add_executable(relay_smoke
    net/relay_smoke.c
    net/net_socket.c
    net/ws_conn.c
    net/ws.c
    net/protocol.c
)
target_include_directories(relay_smoke PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/net
)
if(WIN32)
    target_link_libraries(relay_smoke PRIVATE ws2_32)
endif()

# relay_link: one real client, over one real socket, against one real
# relay, driven through the same link API the browser uses. Not a
# ctest case, for the same reason relay_smoke is not: it needs a
# server and a port.
add_executable(relay_link
    net/relay_link.c
    net/link_native.c
    net/net_socket.c
    net/client.c
    net/ws_conn.c
    net/ws.c
    net/protocol.c
    core/memory.c
    core/rules.c
)
target_include_directories(relay_link PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/net
)
if(WIN32)
    target_link_libraries(relay_link PRIVATE ws2_32)
endif()

# The client half of a session, with no transport in it. The second
# half of its test wires it to the real relay core, since both are
# transport free and a protocol each side only tests against its
# author's idea of the other side has two implementations of one bug.
add_executable(test_client
    net/test_client.c
    net/client.c
    net/match.c
    net/commands.c
    net/command_queue.c
    net/relay.c
    net/room.c
    net/turnclock.c
    net/protocol.c
    net/ledger.c
    net/player_id.c
    core/sha256.c
    core/battle_config.c
    core/rules.c
    core/memory.c
    core/util.c
)
target_include_directories(test_client PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

# ── The leaderboard's ledger and its JSON API ───────────────────────────────
# Both are file and network free: the ledger is fed records and a scratch
# file, the API is fed request bytes and reads the ledger.
add_executable(test_ledger
    net/test_ledger.c
    net/ledger.c
    net/player_id.c
    core/sha256.c
    net/protocol.c
)
target_include_directories(test_ledger PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

add_executable(test_http_api
    net/test_http_api.c
    net/http_api.c
    net/ledger.c
    net/stats.c
    net/ws.c
    core/sha256.c
    net/protocol.c
)
target_include_directories(test_http_api PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

# ── What the engine tells the browser page about play ───────────────────────
add_executable(test_web_stats
    ui/test_web_stats.c
    ui/web_stats.c
    core/battle_config.c
    core/rules.c
)
target_include_directories(test_web_stats PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

# ── The site's visit counts ─────────────────────────────────────────────────
# Fed batches and a clock by hand, with a scratch folder for the day files.
add_executable(test_stats
    net/test_stats.c
    net/stats.c
    core/sha256.c
)
target_include_directories(test_stats PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

# One WebSocket connection as a byte pump, with no sockets in it.
add_executable(test_ws_conn
    net/test_ws_conn.c
    net/ws_conn.c
    net/ws.c
)
target_include_directories(test_ws_conn PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

# The frame parser's fuzz target. Built without a fuzzing engine it runs a
# deterministic sweep, so CI exercises it on every build. With clang:
#   -fsanitize=fuzzer,address -DTAK_FUZZ_ENGINE
add_executable(fuzz_gltf
    render/fuzz_gltf.c
    render/gltf.c
    render/png_decode.c
    render/jpg_decode.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)
target_include_directories(fuzz_gltf PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(fuzz_gltf PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

add_executable(fuzz_protocol
    net/fuzz_protocol.c
    net/protocol.c
)
target_include_directories(fuzz_protocol PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

# ── Relay battle room ───────────────────────────────────────────────────────
# The room itself links no archive code. The test does, only to compute real
# map fingerprints from synthetic bytes, so the matching map rule is checked
# against the engine's own hash.
add_executable(test_room
    net/test_room.c
    net/room.c
    net/protocol.c
    core/battle_config.c
    core/rules.c
    game/map_fingerprint.c
    game/maps.c
    core/sha256.c
    core/hpi/hpi.c
    core/hpi/hpi_vfs.c
    core/hpi/hpi_decompress.c
    core/memory.c
    core/io.c
    core/util.c
    ${TAK_THIRD_PARTY_SOURCES}
)
target_include_directories(test_room PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
)
target_compile_definitions(test_room PRIVATE
    TAK_DATA_DIR="${TAK_DATA_DIR}"
    TAK_GAME_DIR="${TAK_GAME_DIR}"
)

# ── Relay turn clock ────────────────────────────────────────────────────────
add_executable(test_turnclock
    net/test_turnclock.c
    net/turnclock.c
    net/protocol.c
)
target_include_directories(test_turnclock PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

# ── Relay loopback: eight clients, one relay, one process ───────────────────
add_executable(test_relay_loopback
    net/test_relay_loopback.c
    net/relay.c
    net/room.c
    net/turnclock.c
    net/protocol.c
    net/ledger.c
    net/player_id.c
    core/sha256.c
    net/transport_fake.c
    core/battle_config.c
    core/rules.c
)
target_include_directories(test_relay_loopback PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

# ── Shipped-document checks ─────────────────────────────────────────────────
# Reads the repo's own markdown. No game data, so CI runs it.
add_executable(test_docs
    core/test_docs.c
)
target_include_directories(test_docs PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)
target_compile_definitions(test_docs PRIVATE
    TAK_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)

add_executable(test_bytes
    net/test_bytes.c
)
target_include_directories(test_bytes PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

# test_bink -- diagnostic tool for .bik files. Subcommands: info / count / extract.
# Needs FFmpeg headers; skipped entirely when they're absent (CI).
if(AVCODEC_LIBRARY AND AVCODEC_INCLUDE_DIR)
    add_executable(test_bink render/test_bink.c)
    target_include_directories(test_bink PRIVATE
        ${CMAKE_SOURCE_DIR}/include ${AVCODEC_INCLUDE_DIR})
    target_link_libraries(test_bink PRIVATE
        ${TAK_FFMPEG_LIBS})
endif()

if(BUILD_TESTING)
    add_test(NAME test_tdf_parser  COMMAND test_tdf_parser)
    add_test(NAME test_gui_loader  COMMAND test_gui_loader)
    # The in-memory cases need no game data, so CI runs them.
    add_test(NAME test_gui_loader_no_data COMMAND test_gui_loader --no-data)
    # test_ui_screens is most of the suite's wall clock, so ctest runs it
    # as eight shards at once. The binary packs its cases into the shards
    # by measured time (src/ui/test_ui_case_times.h, regenerated with
    # scripts/ui-case-times.py), so the eight finish together.
    set(_ui_shard_tests "")
    foreach(_ui_shard 1 2 3 4 5 6 7 8)
        add_test(NAME test_ui_screens_${_ui_shard}
                 COMMAND test_ui_screens --shard=${_ui_shard}/8)
        list(APPEND _ui_shard_tests test_ui_screens_${_ui_shard})
    endforeach()
    # Proof that the shards are disjoint, cover everything and none is
    # empty: the binary walks its whole registration and runs nothing.
    # No game data, so CI runs it too.
    add_test(NAME test_ui_screens_shards
             COMMAND test_ui_screens --verify-shards --shard=1/8)
    # The screen cases that read the most kinds of game file, for the
    # pass over the extracted data folder. See scripts/run-suite.sh.
    add_test(NAME test_ui_screens_layout
             COMMAND test_ui_screens
                     --case-list=${CMAKE_CURRENT_SOURCE_DIR}/ui/test_ui_layout_cases.txt)
    # The golden screen cases, for ctest -L golden. The shards already run
    # them, so the gate leaves this entry out.
    add_test(NAME test_ui_screens_golden
             COMMAND test_ui_screens
                     --case-list=${CMAKE_CURRENT_SOURCE_DIR}/ui/test_ui_golden_cases.txt)
    # Every name on the golden list is a case. No game data, so CI runs it.
    add_test(NAME test_ui_screens_golden_list
             COMMAND test_ui_screens --verify-shards
                     --case-list=${CMAKE_CURRENT_SOURCE_DIR}/ui/test_ui_golden_cases.txt)
    add_test(NAME test_hpi         COMMAND test_hpi)
    add_test(NAME test_io          COMMAND test_io)
    add_test(NAME test_util        COMMAND test_util)
    add_test(NAME test_trig        COMMAND test_trig)
    add_test(NAME test_click_map   COMMAND test_click_map)
    add_test(NAME test_hud_layout  COMMAND test_hud_layout)
    add_test(NAME test_camera3d    COMMAND test_camera3d)
    add_test(NAME test_framework_self COMMAND test_framework_self)
    add_test(NAME test_hpi_vfs     COMMAND test_hpi_vfs)
    add_test(NAME test_dataset     COMMAND test_dataset)
    add_test(NAME test_modset      COMMAND test_modset)
    add_test(NAME test_mod_registry COMMAND test_mod_registry)
    add_test(NAME test_mod_fetch   COMMAND test_mod_fetch)
    add_test(NAME test_sides       COMMAND test_sides)
    add_test(NAME test_maps        COMMAND test_maps)
    add_test(NAME test_map_fingerprint COMMAND test_map_fingerprint)
    add_test(NAME test_gameloop    COMMAND test_gameloop)
    add_test(NAME test_memory      COMMAND test_memory)
    add_test(NAME test_paths       COMMAND test_paths)
    add_test(NAME test_savefile    COMMAND test_savefile)
    add_test(NAME test_savegame    COMMAND test_savegame)
    # The cases that need no install run in CI.
    add_test(NAME test_savegame_no_data COMMAND test_savegame --no-data)
    add_test(NAME test_sim_hash    COMMAND test_sim_hash)
    add_test(NAME test_savestate   COMMAND test_savestate)
    add_test(NAME test_game_speed  COMMAND test_game_speed)
    add_test(NAME test_ingame_debug_keys COMMAND test_ingame_debug_keys)
    add_test(NAME test_ingame_keys_shipped COMMAND test_ingame_keys_shipped)
    add_test(NAME test_keybinds COMMAND test_keybinds)
    add_test(NAME test_sound       COMMAND test_sound)
    add_test(NAME test_palette     COMMAND test_palette)
    add_test(NAME test_tnt         COMMAND test_tnt)
    add_test(NAME test_obj3d       COMMAND test_obj3d)
    add_test(NAME test_gltf        COMMAND test_gltf)
    add_test(NAME test_jpg         COMMAND test_jpg)
    # The data free half, for a runner with no game files.
    add_test(NAME test_jpg_no_data COMMAND test_jpg --no-data)
    add_test(NAME test_blit        COMMAND test_blit)
    add_test(NAME test_gaf         COMMAND test_gaf)
    add_test(NAME test_cob         COMMAND test_cob)
    add_test(NAME test_cob_vm      COMMAND test_cob_vm)
    add_test(NAME test_cob_vm_selftest COMMAND test_cob_vm --selftest)
    add_test(NAME test_cob_vm_corpus COMMAND test_cob_vm --corpus)
    add_test(NAME test_cob_inspect COMMAND cob_inspect --histogram --disasm --script Create scripts/araking.cob)
    add_test(NAME test_cob_inspect_all COMMAND cob_inspect --validate-all)
    add_test(NAME test_map_inspect COMMAND map_inspect --selftest)
    add_test(NAME test_map_inspect_all COMMAND map_inspect --validate-all)
    add_test(NAME test_map_inspect_missions COMMAND map_inspect --validate-missions)
    add_test(NAME test_campaign_index COMMAND map_inspect --validate-campaign-index)
    add_test(NAME test_asset_validate_units COMMAND asset_validate --units)
    add_test(NAME test_asset_validate_mission_units COMMAND asset_validate --mission-units)
    add_test(NAME test_mission     COMMAND test_mission)
    add_test(NAME test_mission_script COMMAND test_mission_script)
    add_test(NAME test_mission_script_data COMMAND test_mission_script --data)
    add_test(NAME test_economy     COMMAND test_economy)
    add_test(NAME test_view_shake  COMMAND test_view_shake)
    add_test(NAME test_ai_planners COMMAND test_ai_planners)
    add_test(NAME test_pathing     COMMAND test_pathing)
    add_test(NAME test_moveinfo    COMMAND test_moveinfo)
    add_test(NAME test_ai          COMMAND test_ai)
    add_test(NAME test_ai_census   COMMAND test_ai_census)
    add_test(NAME test_fog         COMMAND test_fog)
    add_test(NAME test_commands    COMMAND test_commands)
    add_test(NAME test_replay      COMMAND test_replay)
    add_test(NAME test_docs        COMMAND test_docs)
    add_test(NAME test_bytes       COMMAND test_bytes)
    add_test(NAME test_command_pipeline COMMAND test_command_pipeline)
    add_test(NAME test_protocol    COMMAND test_protocol)
    add_test(NAME test_ws          COMMAND test_ws)
    add_test(NAME test_ws_conn     COMMAND test_ws_conn)
    add_test(NAME test_client      COMMAND test_client)
    add_test(NAME fuzz_protocol    COMMAND fuzz_protocol)
    add_test(NAME fuzz_gltf        COMMAND fuzz_gltf)
    add_test(NAME test_room        COMMAND test_room)
    add_test(NAME test_turnclock   COMMAND test_turnclock)
    add_test(NAME test_relay_loopback COMMAND test_relay_loopback)
    add_test(NAME test_ledger      COMMAND test_ledger)
    add_test(NAME test_http_api    COMMAND test_http_api)
    add_test(NAME test_stats       COMMAND test_stats)
    add_test(NAME test_web_stats   COMMAND test_web_stats)
    add_test(NAME test_unit_stall  COMMAND test_unit_stall)
    # The #60 soak is a measurement, run on demand: ctest -L on-demand.
    add_test(NAME test_unit_stall_soak COMMAND test_unit_stall --soak)
    add_test(NAME test_render_cache COMMAND test_render_cache)
    add_test(NAME test_view3d COMMAND test_view3d)
    add_test(NAME test_hpi_write COMMAND test_hpi_write)
    add_test(NAME test_movement    COMMAND test_movement)
    add_test(NAME test_line_of_fire COMMAND test_line_of_fire)
    add_test(NAME test_build_facing COMMAND test_build_facing)
    add_test(NAME test_orders      COMMAND test_orders)
    add_test(NAME test_capture     COMMAND test_capture)
    add_test(NAME test_sim_probe   COMMAND test_sim_probe)
    add_test(NAME test_float_guard COMMAND ${CMAKE_COMMAND}
             -DFILES=${TAK_INTEGER_ONLY_ARG}
             -P ${CMAKE_SOURCE_DIR}/cmake/float_guard.cmake)
    add_test(NAME test_libm_guard COMMAND ${CMAKE_COMMAND}
             -DFILES=${TAK_OWN_TRIG_ARG}
             -P ${CMAKE_SOURCE_DIR}/cmake/libm_guard.cmake)
    add_test(NAME test_ui_order_lint
             COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_CURRENT_SOURCE_DIR}
                     -P ${CMAKE_SOURCE_DIR}/cmake/order_lint.cmake)
    # No test may reach the player's own options.cfg. See tak_isolate_prefs.
    add_test(NAME test_prefs_guard
             COMMAND ${CMAKE_COMMAND}
                     -DMANIFEST=${CMAKE_BINARY_DIR}/prefs_guard_manifest.txt
                     -DROOT=${CMAKE_SOURCE_DIR} -DBUILD=${CMAKE_BINARY_DIR}
                     -P ${CMAKE_SOURCE_DIR}/cmake/prefs_guard.cmake)
    # The leaderboard page's own logic, in node. Registered either way so
    # every tree declares the same tests, and says so where node is missing.
    find_program(TAK_NODE node)
    if(TAK_NODE)
        add_test(NAME test_leaderboard_page COMMAND ${TAK_NODE} ${CMAKE_SOURCE_DIR}/web/test_leaderboard.js)
        add_test(NAME test_counts_page COMMAND ${TAK_NODE} ${CMAKE_SOURCE_DIR}/web/test_counts.js)
    else()
        add_test(NAME test_leaderboard_page COMMAND ${CMAKE_COMMAND} -E echo "node not found, the leaderboard page logic was not run")
        add_test(NAME test_counts_page COMMAND ${CMAKE_COMMAND} -E echo "node not found, the counts page logic was not run")
    endif()

    # Each test runs in a directory of its own. Between them the suites
    # write about two dozen fixed file names, options.cfg, and the
    # test_vfs_loose_tmp, test_paths_scratch and test_output trees. They all used to share <build>/src, so two test
    # processes running at once would have written each other's files.
    # Reading the TESTS property rather than listing names keeps this
    # right for every test added later.
    get_property(_tak_test_names DIRECTORY PROPERTY TESTS)
    foreach(_tak_test IN LISTS _tak_test_names)
        set(_tak_test_wd "${CMAKE_CURRENT_BINARY_DIR}/testrun/${_tak_test}")
        file(MAKE_DIRECTORY "${_tak_test_wd}")
        set_tests_properties(${_tak_test} PROPERTIES
            WORKING_DIRECTORY "${_tak_test_wd}")
    endforeach()

    # No real windows, so the suite runs at ctest -j. A desktop window per
    # test process is the per session resource Windows ran out of when
    # tests overlapped. Every test draws into a software surface, and one
    # that reads pixels back reads them through the software renderer,
    # which gives the same bytes under dummy as under the windows driver.
    # test_view3d needs a real GL context, so it keeps the real driver and
    # is the only test that opens a window.
    foreach(_tak_test IN LISTS _tak_test_names)
        if(NOT _tak_test STREQUAL "test_view3d")
            set_tests_properties(${_tak_test} PROPERTIES
                ENVIRONMENT "SDL_VIDEODRIVER=dummy")
        endif()
    endforeach()

    # A stated timeout rather than the 1500 second default nobody chose.
    # A shard is about 75 seconds Release and the slowest case 47, so ten
    # minutes covers a Debug build on a loaded box and a hang still ends
    # while someone is watching.
    set_tests_properties(
        ${_ui_shard_tests}
        PROPERTIES TIMEOUT 600)

    # Tests that load real game data. CI has none (and can't legally be
    # given any), so it runs `ctest --label-exclude needs-data`.
    # Maintainers run the full suite before merging.
    set_tests_properties(
        test_gui_loader test_hpi test_hpi_vfs
        ${_ui_shard_tests}
        test_palette test_tnt test_obj3d test_jpg test_gaf test_cob
        test_cob_vm test_cob_vm_corpus test_cob_inspect test_cob_inspect_all
        test_map_inspect test_map_inspect_all test_map_inspect_missions
        test_campaign_index
        test_asset_validate_units test_asset_validate_mission_units
        test_mission test_mission_script_data test_moveinfo test_savegame test_savestate
        test_unit_stall test_render_cache test_view3d
        PROPERTIES LABELS "needs-data")
    # Measurements and soaks, left out of the gate and of CI. Run them
    # with ctest -L on-demand.
    set_tests_properties(test_unit_stall_soak
        PROPERTIES LABELS "needs-data;on-demand")

    # The tests whose file lookups differ between the extracted data
    # folder and the original archives. The gate runs everything on the
    # archives, as players have them, and only these on the extracted
    # folder. test_ui_screens_layout runs in that second pass alone.
    set_tests_properties(
        test_gui_loader test_hpi test_hpi_vfs
        test_palette test_tnt test_obj3d test_jpg test_gaf test_cob
        test_cob_vm test_cob_vm_corpus test_cob_inspect test_cob_inspect_all
        test_map_inspect test_map_inspect_all test_map_inspect_missions
        test_campaign_index
        test_asset_validate_units test_asset_validate_mission_units
        test_mission test_mission_script_data test_moveinfo test_savegame test_savestate
        test_render_cache
        PROPERTIES LABELS "needs-data;layout")
    set_tests_properties(test_ui_screens_layout
        PROPERTIES LABELS "needs-data;layout;layout-only" TIMEOUT 600)
    # The golden set, what every change runs. docs/testing-tiers.md says
    # what each one guards.
    set_property(TEST
        test_sim_probe test_sim_hash test_trig test_float_guard test_libm_guard
        test_game_speed
        test_protocol fuzz_protocol test_commands test_turnclock test_client
        test_relay_loopback test_command_pipeline test_replay
        test_map_fingerprint test_ws
        test_savefile test_savegame test_savegame_no_data test_savestate
        test_tdf_parser test_hpi test_gaf test_obj3d test_cob
        test_cob_vm_selftest test_tnt
        test_view3d test_render_cache
        test_movement test_line_of_fire test_orders test_pathing
        test_framework_self test_ui_screens_golden_list
        APPEND PROPERTY LABELS golden)
    set_tests_properties(test_ui_screens_golden
        PROPERTIES LABELS "needs-data;golden;golden-only" TIMEOUT 600)
endif()

# ── The engine as a library (include/ok_embed.h) ─────────────────────────────
# okengine is the whole engine behind a C API for a host such as Unity,
# headless on SDL's dummy driver. Off by default. Unity is 64-bit, so
# build it in an x64 tree of its own.
option(TAK_BUILD_EMBED "Build the okengine shared library and its test" OFF)
if(TAK_BUILD_EMBED)
    set(TAK_EMBED_SOURCES
        embed/ok_embed.c
        core/hpi/hpi_write.c
        game/savegame.c
        game/sim_hash.c
        game/map_fingerprint.c
        core/savefile.c
        core/sha256.c
        ${TAK_SCREEN_TEST_SOURCES}
    )
    add_library(okengine SHARED ${TAK_EMBED_SOURCES})
    target_include_directories(okengine PRIVATE
        ${CMAKE_SOURCE_DIR}/include
        ${CMAKE_SOURCE_DIR}/third_party
    )
    # Its per-user folder is its own, never the desktop game's options.cfg.
    target_compile_definitions(okengine PRIVATE OKX_SHARED OKX_BUILD SDL_MAIN_HANDLED
        TAK_PREF_APP="okengine")
    target_link_libraries(okengine PRIVATE SDL2::SDL2)
    # Empty unless the tree found FFmpeg, which every Bink caller then compiles against.
    target_link_libraries(okengine PRIVATE ${TAK_FFMPEG_LIBS})
    if(WIN32)
        target_link_libraries(okengine PRIVATE user32 gdi32 winmm ws2_32 advapi32)
        add_custom_command(TARGET okengine POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_FILE:SDL2::SDL2> $<TARGET_FILE_DIR:okengine>)
    endif()

    # Boots a real map through the API and checks what a host would draw.
    add_executable(test_embed embed/test_embed.c)
    target_include_directories(test_embed PRIVATE
        ${CMAKE_SOURCE_DIR}/include
        ${CMAKE_SOURCE_DIR}/src
    )
    target_compile_definitions(test_embed PRIVATE OKX_SHARED SDL_MAIN_HANDLED
        TAK_DATA_DIR="${TAK_DATA_DIR}"
        TAK_GAME_DIR="${TAK_GAME_DIR}"
    )
    target_link_libraries(test_embed PRIVATE okengine)
    if(WIN32)
        target_link_libraries(test_embed PRIVATE ws2_32)
    endif()
    if(BUILD_TESTING)
        add_test(NAME test_embed COMMAND test_embed)
        set_tests_properties(test_embed PROPERTIES LABELS "needs-data")
    endif()
endif()
if(TAK_BUILD_EMBED)
    # Multiplayer through okengine against a real relay. A program, not a
    # ctest case, because it needs a server and a port:
    #   okrelay --port 8799 &
    #   embed_net_smoke ws://127.0.0.1:8799/play
    add_executable(embed_net_smoke embed/embed_net_smoke.c)
    target_include_directories(embed_net_smoke PRIVATE ${CMAKE_SOURCE_DIR}/include)
    target_compile_definitions(embed_net_smoke PRIVATE OKX_SHARED SDL_MAIN_HANDLED
        TAK_DATA_DIR="${TAK_DATA_DIR}"
        TAK_GAME_DIR="${TAK_GAME_DIR}"
    )
    target_link_libraries(embed_net_smoke PRIVATE okengine SDL2::SDL2)
    add_executable(embed_net_stress embed/embed_net_stress.c)
    target_include_directories(embed_net_stress PRIVATE ${CMAKE_SOURCE_DIR}/include)
    target_compile_definitions(embed_net_stress PRIVATE OKX_SHARED SDL_MAIN_HANDLED
        TAK_DATA_DIR="${TAK_DATA_DIR}"
        TAK_GAME_DIR="${TAK_GAME_DIR}"
    )
    target_link_libraries(embed_net_stress PRIVATE okengine SDL2::SDL2)
endif()

# A test run used to rewrite the player's own options.cfg: a new
# device token, the volumes at zero, a rejoin forgotten. Every test
# binary now compiles the paths module as a test build, which never
# asks the platform where that file lives, and every test runs with
# TAK_CONFIG_DIR naming a folder of its own. It runs whether or not
# tests are enabled, deferred to the end of the directory so a test or
# target added anywhere in this file is covered, and it writes what it
# did for test_prefs_guard to check.
function(tak_isolate_prefs)
    get_property(_names DIRECTORY PROPERTY TESTS)
    get_property(_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    foreach(_t IN LISTS _targets)
        get_target_property(_type ${_t} TYPE)
        if(_type STREQUAL "EXECUTABLE" AND _t MATCHES "^test_")
            target_compile_definitions(${_t} PRIVATE TAK_TEST_BUILD=1)
        endif()
    endforeach()
    foreach(_t IN LISTS _names)
        set_property(TEST ${_t} APPEND PROPERTY ENVIRONMENT
            "TAK_CONFIG_DIR=${CMAKE_CURRENT_BINARY_DIR}/testrun/${_t}/prefs")
    endforeach()
    set(_manifest "")
    foreach(_t IN LISTS _names)
        get_test_property(${_t} ENVIRONMENT _env)
        set(_dir "")
        foreach(_kv IN LISTS _env)
            if(_kv MATCHES "^TAK_CONFIG_DIR=(.*)$")
                set(_dir "${CMAKE_MATCH_1}")
            endif()
        endforeach()
        string(APPEND _manifest "test|${_t}|${_dir}\n")
    endforeach()
    foreach(_t IN LISTS _targets)
        get_target_property(_type ${_t} TYPE)
        get_target_property(_srcs ${_t} SOURCES)
        if(NOT _type STREQUAL "EXECUTABLE" OR NOT _srcs MATCHES "(^|;|/)core/paths\\.c(;|$)")
            continue()
        endif()
        get_target_property(_defs ${_t} COMPILE_DEFINITIONS)
        set(_iso 0)
        if(_defs MATCHES "(^|;)TAK_TEST_BUILD(=|;|$)")
            set(_iso 1)
        endif()
        string(APPEND _manifest "binary|${_t}|${_iso}\n")
    endforeach()
    foreach(_t IN LISTS _targets)
        get_target_property(_type ${_t} TYPE)
        get_target_property(_srcs ${_t} SOURCES)
        if(NOT _type MATCHES "_LIBRARY$" OR NOT _srcs MATCHES "(^|;|/)core/paths\\.c(;|$)")
            continue()
        endif()
        get_target_property(_defs ${_t} COMPILE_DEFINITIONS)
        set(_app "")
        if(_defs MATCHES "(^|;)TAK_PREF_APP=\"?([A-Za-z0-9_]+)")
            set(_app "${CMAKE_MATCH_2}")
        endif()
        string(APPEND _manifest "library|${_t}|${_app}\n")
    endforeach()
    file(WRITE "${CMAKE_BINARY_DIR}/prefs_guard_manifest.txt" "${_manifest}")
endfunction()
cmake_language(DEFER CALL tak_isolate_prefs)

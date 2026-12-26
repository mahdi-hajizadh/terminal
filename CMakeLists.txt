cmake_minimum_required(VERSION 3.25)
project(terminal VERSION 0.8.0 LANGUAGES C ASM_NASM)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

option(TERMINAL_SANITIZE "Enable ASan and UBSan" OFF)
option(TERMINAL_FUZZ "Enable Clang libFuzzer target (fuzz_terminal)" OFF)
option(TERMINAL_BUILD_APP "Build the SDL3 graphical terminal executable" ON)
option(TERMINAL_BUILD_SHARED "Build the libterminal shared library" ON)

include(GNUInstallDirs)

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(BIDI_PKG REQUIRED IMPORTED_TARGET harfbuzz fribidi)
pkg_check_modules(GFX_PKG REQUIRED IMPORTED_TARGET libpng zlib)

add_library(termasm OBJECT
    src/assembly/syscall.asm
    src/assembly/scan.asm
)
set_target_properties(termasm PROPERTIES POSITION_INDEPENDENT_CODE ON)

set(TERMCORE_SOURCES
    src/terminal/utf8.c
    src/terminal/parser.c
    src/terminal/screen.c
    src/terminal/bidi.c
    src/terminal/graphics.c
    src/terminal/url.c
    src/terminal/terminal.c
)

add_library(termcore STATIC
    $<TARGET_OBJECTS:termasm>
    ${TERMCORE_SOURCES}
)
set_target_properties(termcore PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(termcore PUBLIC include)
target_link_libraries(termcore PUBLIC PkgConfig::BIDI_PKG PkgConfig::GFX_PKG)
target_compile_definitions(termcore PUBLIC
    $<$<COMPILE_LANGUAGE:C>:_GNU_SOURCE>)
target_compile_options(termcore PUBLIC
    $<$<COMPILE_LANGUAGE:C>:-Wall;-Wextra;-Wpedantic>)

if(TERMINAL_FUZZ)
    if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR "TERMINAL_FUZZ requires Clang (pass -DCMAKE_C_COMPILER=clang)")
    endif()
    target_compile_options(termcore PUBLIC
        $<$<COMPILE_LANGUAGE:C>:-fsanitize=fuzzer-no-link,address,undefined;-fno-omit-frame-pointer>)
    target_link_options(termcore PUBLIC -fsanitize=address,undefined)
elseif(TERMINAL_SANITIZE)
    target_compile_options(termcore PUBLIC
        $<$<COMPILE_LANGUAGE:C>:-fsanitize=address,undefined;-fno-omit-frame-pointer>)
    target_link_options(termcore PUBLIC -fsanitize=address,undefined)
endif()

if(TERMINAL_BUILD_SHARED AND NOT TERMINAL_FUZZ)
    add_library(terminal_shared SHARED
        $<TARGET_OBJECTS:termasm>
        ${TERMCORE_SOURCES}
    )
    set_target_properties(terminal_shared PROPERTIES
        OUTPUT_NAME terminal
        VERSION ${PROJECT_VERSION}
        SOVERSION ${PROJECT_VERSION_MAJOR}
        POSITION_INDEPENDENT_CODE ON
    )
    target_include_directories(terminal_shared PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    )
    target_link_libraries(terminal_shared PRIVATE PkgConfig::BIDI_PKG PkgConfig::GFX_PKG)
    target_compile_definitions(terminal_shared PRIVATE _GNU_SOURCE)
    target_compile_options(terminal_shared PRIVATE -Wall -Wextra -Wpedantic)
    if(TERMINAL_SANITIZE)
        target_compile_options(terminal_shared PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(terminal_shared PRIVATE -fsanitize=address,undefined)
    endif()

    configure_file(
        assets/terminal.pc.in
        ${CMAKE_CURRENT_BINARY_DIR}/terminal.pc
        @ONLY
    )

    install(TARGETS terminal_shared
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )
    install(FILES
        include/terminal/asm.h
        include/terminal/bidi.h
        include/terminal/cli.h
        include/terminal/config.h
        include/terminal/frontend.h
        include/terminal/graphics.h
        include/terminal/motion.h
        include/terminal/parser.h
        include/terminal/pty.h
        include/terminal/screen.h
        include/terminal/sprites.h
        include/terminal/terminal.h
        include/terminal/url.h
        include/terminal/utf8.h
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/terminal
    )
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/terminal.pc
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig
    )
endif()

add_library(termpty STATIC
    src/process/pty.c
    src/process/child.c
    src/process/io_thread.c
)
target_link_libraries(termpty PUBLIC termcore Threads::Threads)

enable_testing()

if(TERMINAL_FUZZ)
    add_executable(fuzz_terminal tests/fuzz_terminal.c)
    target_link_libraries(fuzz_terminal PRIVATE termcore)
    target_link_options(fuzz_terminal PRIVATE -fsanitize=fuzzer,address,undefined)
else()
    add_executable(test_asm tests/test_asm.c)
    target_link_libraries(test_asm PRIVATE termcore)
    add_test(NAME asm COMMAND test_asm)

    add_executable(test_utf8 tests/test_utf8.c)
    target_link_libraries(test_utf8 PRIVATE termcore)
    add_test(NAME utf8 COMMAND test_utf8)

    add_executable(test_parser tests/test_parser.c)
    target_link_libraries(test_parser PRIVATE termcore)
    add_test(NAME parser COMMAND test_parser)

    add_executable(test_screen tests/test_screen.c)
    target_link_libraries(test_screen PRIVATE termcore)
    add_test(NAME screen COMMAND test_screen)

    add_executable(test_reflow tests/test_reflow.c)
    target_link_libraries(test_reflow PRIVATE termcore)
    add_test(NAME reflow COMMAND test_reflow)

    add_executable(test_bidi tests/test_bidi.c)
    target_link_libraries(test_bidi PRIVATE termcore)
    add_test(NAME bidi COMMAND test_bidi)

    add_executable(test_graphics tests/test_graphics.c)
    target_link_libraries(test_graphics PRIVATE termcore)
    add_test(NAME graphics COMMAND test_graphics)

    add_executable(test_url tests/test_url.c)
    target_link_libraries(test_url PRIVATE termcore)
    add_test(NAME url COMMAND test_url)

    add_executable(test_config tests/test_config.c src/frontend/config.c)
    target_include_directories(test_config PRIVATE include)
    target_compile_definitions(test_config PRIVATE _GNU_SOURCE)
    target_compile_options(test_config PRIVATE -Wall -Wextra -Wpedantic)
    if(TERMINAL_SANITIZE)
        target_compile_options(test_config PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(test_config PRIVATE -fsanitize=address,undefined)
    endif()
    add_test(NAME config COMMAND test_config)

    add_executable(test_cli tests/test_cli.c src/frontend/cli.c)
    target_include_directories(test_cli PRIVATE include)
    target_compile_definitions(test_cli PRIVATE _GNU_SOURCE)
    target_compile_options(test_cli PRIVATE -Wall -Wextra -Wpedantic)
    if(TERMINAL_SANITIZE)
        target_compile_options(test_cli PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(test_cli PRIVATE -fsanitize=address,undefined)
    endif()
    add_test(NAME cli COMMAND test_cli)

    add_executable(test_pty tests/test_pty.c)
    target_link_libraries(test_pty PRIVATE termpty)
    add_test(NAME pty COMMAND test_pty)

    add_executable(bench_scan tests/bench_scan.c)
    target_link_libraries(bench_scan PRIVATE termcore)

    add_executable(bench_throughput tests/bench_throughput.c)
    target_link_libraries(bench_throughput PRIVATE termcore)

    add_executable(pty_relay src/process/pty_relay.c)
    target_link_libraries(pty_relay PRIVATE termpty)
endif()

if(TERMINAL_BUILD_APP AND NOT TERMINAL_FUZZ)
    find_package(SDL3 QUIET CONFIG)
    find_package(SDL3_ttf QUIET CONFIG)

    if(SDL3_FOUND AND SDL3_ttf_FOUND)
        set(TERMINAL_SDL_TARGETS SDL3::SDL3 SDL3_ttf::SDL3_ttf)
    else()
        pkg_check_modules(SDL3_PKG REQUIRED IMPORTED_TARGET sdl3 sdl3-ttf)
        set(TERMINAL_SDL_TARGETS PkgConfig::SDL3_PKG)
    endif()

    add_executable(test_sprites tests/test_sprites.c src/frontend/sprites.c)
    target_include_directories(test_sprites PRIVATE include)
    target_compile_definitions(test_sprites PRIVATE _GNU_SOURCE)
    target_compile_options(test_sprites PRIVATE -Wall -Wextra -Wpedantic)
    if(TERMINAL_SANITIZE)
        target_compile_options(test_sprites PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(test_sprites PRIVATE -fsanitize=address,undefined)
    endif()
    target_link_libraries(test_sprites PRIVATE ${TERMINAL_SDL_TARGETS} m)
    add_test(NAME sprites COMMAND test_sprites)

    add_executable(test_motion tests/test_motion.c src/frontend/motion.c)
    target_include_directories(test_motion PRIVATE include)
    target_compile_definitions(test_motion PRIVATE _GNU_SOURCE)
    target_compile_options(test_motion PRIVATE -Wall -Wextra -Wpedantic)
    if(TERMINAL_SANITIZE)
        target_compile_options(test_motion PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(test_motion PRIVATE -fsanitize=address,undefined)
    endif()
    target_link_libraries(test_motion PRIVATE ${TERMINAL_SDL_TARGETS} m)
    add_test(NAME motion COMMAND test_motion)

    add_executable(terminal
        src/main.c
        src/frontend/cli.c
        src/frontend/config.c
        src/frontend/layout.c
        src/frontend/window.c
        src/frontend/font.c
        src/frontend/sprites.c
        src/frontend/motion.c
        src/frontend/renderer.c
        src/frontend/input.c
    )
    target_link_libraries(terminal PRIVATE
        termpty
        termcore
        ${TERMINAL_SDL_TARGETS}
        m
    )

    configure_file(
        assets/io.github.mahdi_hajizadh.Terminal.desktop.in
        ${CMAKE_CURRENT_BINARY_DIR}/io.github.mahdi_hajizadh.Terminal.desktop
        @ONLY
    )
    install(TARGETS terminal
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/io.github.mahdi_hajizadh.Terminal.desktop
        DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/applications
    )
    install(FILES assets/io.github.mahdi_hajizadh.Terminal.svg
        DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/scalable/apps
    )
    install(FILES
        assets/shell-integration/bash.sh
        assets/shell-integration/bash-init.sh
        assets/shell-integration/fish.fish
        assets/shell-integration/cli-tools.sh
        assets/shell-integration/cli-tools.fish
        DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/terminal/shell-integration
    )
    install(FILES
        assets/shell-integration/zsh/.zshrc
        DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/terminal/shell-integration/zsh
    )
    install(FILES
        assets/shell-integration/fish/vendor_conf.d/terminal-shell-integration.fish
        DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/terminal/shell-integration/fish/vendor_conf.d
    )
endif()

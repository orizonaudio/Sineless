# Compiler settings shared by all project targets.
add_library(orizon_warnings INTERFACE)
if(MSVC)
    # /utf-8: sources are UTF-8. /permissive-: standard conformance. /Zc:__cplusplus: the real
    # standard version in __cplusplus.
    target_compile_options(orizon_warnings INTERFACE /W4 /WX /permissive- /utf-8 /Zc:__cplusplus)
    # /fp:precise: the VST3 SDK's CMake adds /fp:fast to every target, ours included, and an
    # optimised build may then assume there is no NaN or infinity, which the engine measures
    # around and sends for "no value". The last /fp option wins, and a target's own options come
    # after the directory's.
    target_compile_options(orizon_warnings INTERFACE /fp:precise)
else()
    target_compile_options(orizon_warnings INTERFACE -Wall -Wextra -Wpedantic -Werror)

    # Compile-time check of functions marked ORIZON_NONBLOCKING.
    include(CheckCXXCompilerFlag)
    check_cxx_compiler_flag(-Wfunction-effects ORIZON_HAS_FUNCTION_EFFECTS)
    if(ORIZON_HAS_FUNCTION_EFFECTS)
        target_compile_options(orizon_warnings INTERFACE -Wfunction-effects)
    endif()
endif()

# Debug builds check the standard library's preconditions: an index out of range, the front of an
# empty container, bounds passed to std::clamp the wrong way round. A broken one is undefined
# behaviour, which a release build may run through silently. libc++'s extensive mode and
# libstdc++'s assertions keep the ABI; MSVC's debug library checks these already.
if(NOT MSVC)
    add_compile_definitions(
        $<$<CONFIG:Debug>:_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE>
        $<$<CONFIG:Debug>:_GLIBCXX_ASSERTIONS>)
endif()

option(ORIZON_THREAD_SANITIZER "Build with ThreadSanitizer" OFF)
if(ORIZON_THREAD_SANITIZER)
    if(MSVC)
        message(FATAL_ERROR "ORIZON_THREAD_SANITIZER needs Clang or GCC: MSVC has no ThreadSanitizer")
    endif()
    add_compile_options(-fsanitize=thread)
    add_link_options(-fsanitize=thread)
endif()

option(ORIZON_ADDRESS_SANITIZER "Build with AddressSanitizer (memory errors; leaks too, but not with MSVC), and UndefinedBehaviorSanitizer where the compiler has it" OFF)
if(ORIZON_ADDRESS_SANITIZER AND MSVC)
    # MSVC's links its runtime itself (/INFERASANLIBS), with either C runtime, and needs debug
    # information for its reports. It does not combine with the run-time checks (/RTC) or
    # incremental linking, which CMake's Debug defaults add. Its runtime DLL must be on the PATH,
    # as the Visual Studio developer environment puts it (scripts/windows-env.ps1).
    add_compile_options(/fsanitize=address /Zi)
    add_link_options(/DEBUG /INCREMENTAL:NO)
    foreach(language C CXX)
        string(REGEX REPLACE "/RTC[1csu]+" "" CMAKE_${language}_FLAGS_DEBUG "${CMAKE_${language}_FLAGS_DEBUG}")
    endforeach()
elseif(ORIZON_ADDRESS_SANITIZER)
    # With UndefinedBehaviorSanitizer too (MSVC has none), stopping at its first report so the
    # test fails: out-of-range float-to-integer casts (NaN travels as "no value"), signed overflow
    # in positions at high sample rates, bad shifts, invalid bool or enum loads. The fuzz build
    # found such a cast in the editor's session.
    add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=undefined
                        -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

# Run-time check: RealtimeSanitizer aborts when a nonblocking function allocates, locks or blocks.
option(ORIZON_REALTIME_SANITIZER "Build with RealtimeSanitizer (needs Clang 20+, not AppleClang)" OFF)
if(ORIZON_REALTIME_SANITIZER)
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR CMAKE_CXX_COMPILER_VERSION VERSION_LESS 20)
        message(FATAL_ERROR "ORIZON_REALTIME_SANITIZER needs Clang 20 or later (not AppleClang)")
    endif()
    add_compile_options(-fsanitize=realtime)
    add_link_options(-fsanitize=realtime)
endif()

# Fails configuration if <target> links any of the given targets, directly or transitively.
function(orizon_forbid_dependencies target)
    set(pending ${target})
    set(seen "")
    while(pending)
        list(POP_FRONT pending current)
        if(current IN_LIST seen OR NOT TARGET ${current})
            continue()
        endif()
        list(APPEND seen ${current})
        get_target_property(links ${current} LINK_LIBRARIES)
        get_target_property(interfaceLinks ${current} INTERFACE_LINK_LIBRARIES)
        foreach(link IN LISTS links interfaceLinks)
            if(link IN_LIST ARGN)
                message(FATAL_ERROR "Module '${target}' must not depend on '${link}'")
            endif()
            list(APPEND pending ${link})
        endforeach()
    endwhile()
endfunction()

# Fuzzing: libFuzzer with AddressSanitizer and UndefinedBehaviorSanitizer. The whole build is
# instrumented for coverage, so the fuzzers are guided through the engine's code, not only their
# own. Clang on Linux only: libFuzzer ships with Clang, and CI fuzzes on Linux.
option(ORIZON_FUZZ "Build the libFuzzer targets in engine/tests/fuzz (Clang on Linux)" OFF)
if(ORIZON_FUZZ)
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
        message(FATAL_ERROR "ORIZON_FUZZ needs Clang on Linux (try the fuzz preset)")
    endif()
    # -O1 even in Debug, as libFuzzer recommends, and the standard library left untraced: filling
    # each capture buffer one traced float at a time would leave a few runs a second.
    add_compile_options(-fsanitize=fuzzer-no-link,address,undefined -fno-sanitize-recover=all
                        -fno-omit-frame-pointer -O1
                        -fsanitize-coverage-ignorelist=${PROJECT_SOURCE_DIR}/engine/tests/fuzz/coverage-ignorelist.txt)
    add_link_options(-fsanitize=address,undefined)
endif()

option(ORIZON_BENCH "Build the performance benchmarks (analysis_bench, perf_bench, process_bench)" OFF)

# A configure for clang-tidy's compile database alone (the windows-x64-lint preset, which
# scripts\check.ps1 lints the Windows sources from), never built: it may use a generator that does
# not compile the Windows editor's shaders, whose headers it takes from a Visual Studio build.
option(ORIZON_LINT_ONLY "Configure for clang-tidy's compile database only; never built" OFF)
set(ORIZON_SHADER_HEADERS_DIR "${PROJECT_SOURCE_DIR}/build/windows-x64/editor" CACHE PATH
    "With ORIZON_LINT_ONLY: the folder whose shaders/ holds the Windows editor's compiled shader headers")

# The test property that turns Metal's API validation on for the tests that draw at a display's
# pace (editor/CMakeLists.txt says why), set off CI only: GitHub Actions sets CI in the environment
# CMake configures in.
if(DEFINED ENV{CI})
    set(ORIZON_LOCAL_METAL_VALIDATION "")
else()
    set(ORIZON_LOCAL_METAL_VALIDATION ENVIRONMENT MTL_DEBUG_LAYER=1)
endif()

# The webview editor.

# Build the UI with Vite and embed it in the binary.
# Vite runs through node directly: npm is a batch file on Windows, and a build step that calls a
# batch file without `call` never returns to its next command.
find_program(NODE_EXECUTABLE node REQUIRED)
# Vite comes with the packages npm ci installs; without them the build would stop at this step on a
# bare Node error.
if(NOT EXISTS ${PROJECT_SOURCE_DIR}/node_modules/vite/bin/vite.js)
    message(FATAL_ERROR "The editor's page is built with Vite: run npm ci in ${PROJECT_SOURCE_DIR}")
endif()
set(uiOutputDir ${CMAKE_CURRENT_BINARY_DIR}/ui-dist)
set(embeddedAssetData ${CMAKE_CURRENT_BINARY_DIR}/generated/EmbeddedAssetData.cpp)
file(GLOB_RECURSE uiInputs CONFIGURE_DEPENDS
    ${PROJECT_SOURCE_DIR}/ui/src/*
    ${PROJECT_SOURCE_DIR}/protocol/src/*
)
list(APPEND uiInputs ${PROJECT_SOURCE_DIR}/ui/index.html ${PROJECT_SOURCE_DIR}/ui/vite.config.ts)
add_custom_command(
    OUTPUT ${embeddedAssetData}
    # The page's brand follows SINELESS_BRANDING (cmake/Branding.cmake, ui/vite.config.ts).
    COMMAND ${CMAKE_COMMAND} -E env "SINELESS_BRANDING=$<IF:$<BOOL:${SINELESS_BRANDING}>,ON,OFF>"
            ${NODE_EXECUTABLE} ${PROJECT_SOURCE_DIR}/node_modules/vite/bin/vite.js build ui
            --outDir ${uiOutputDir} --emptyOutDir --logLevel warn
    COMMAND ${CMAKE_COMMAND} -DINPUT_DIR=${uiOutputDir} -DOUTPUT_FILE=${embeddedAssetData}
            -P ${PROJECT_SOURCE_DIR}/cmake/EmbedAssets.cmake
    DEPENDS ${uiInputs} ${PROJECT_SOURCE_DIR}/cmake/EmbedAssets.cmake
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
    COMMENT "Building and embedding the UI"
    VERBATIM
)

# The editor whatever the plugin format (editor_core: EditorCore, the webview, the session with
# the page). Each format's view around it is in that format's folder (formats/vst3, formats/au).
add_library(editor_core STATIC
    src/ChosenSize.cpp
    src/DelayReturn.cpp
    src/EditorCore.cpp
    src/EmbeddedAssets.cpp
    src/FrameBarcode.cpp
    src/FrameFlow.cpp
    src/FrameView.cpp
    src/PageRules.cpp
    src/PictureChange.cpp
    src/PointerHold.cpp
    src/PresentedCounts.cpp
    src/Session.cpp
    src/TraceGeometry.cpp
    src/TraceLayerCore.cpp
    src/TraceView.cpp
    src/Transport.cpp
    src/WakeGrid.cpp
    ${embeddedAssetData}
)
target_include_directories(editor_core PUBLIC include PRIVATE src)
target_link_libraries(editor_core PUBLIC engine PRIVATE branding orizon_warnings)
if(APPLE)
    target_sources(editor_core PRIVATE src/mac/DisplayScaleMac.cpp src/mac/MetalTraceRenderer.mm
                                       src/mac/TraceLayerMac.mm src/mac/UiDispatcherMac.mm
                                       src/mac/WebViewMac.mm)
    target_link_libraries(editor_core PRIVATE "-framework Cocoa" "-framework Metal"
                                              "-framework QuartzCore" "-framework WebKit")
    # With ARC, dispatch objects are released as Objective-C objects: the timers too.
    set_source_files_properties(src/mac/MetalTraceRenderer.mm src/mac/TraceLayerMac.mm
                                src/mac/UiDispatcherMac.mm src/mac/WebViewMac.mm
                                PROPERTIES COMPILE_OPTIONS -fobjc-arc)
elseif(WIN32)
    target_sources(editor_core PRIVATE src/win/D3D11TraceRenderer.cpp src/win/DisplayScaleWin.cpp
                                       src/win/TraceLayerWin.cpp src/win/UiDispatcherWin.cpp
                                       src/win/WebViewWin.cpp)
    target_link_libraries(editor_core PRIVATE webview2 shlwapi shell32 ole32 d3d11 dxgi dcomp)
    if(ORIZON_LINT_ONLY)
        # Configured for clang-tidy only, never built: the shader headers are a Visual Studio
        # build's.
        target_include_directories(editor_core PRIVATE ${ORIZON_SHADER_HEADERS_DIR})
    else()
        # The trace renderer's shaders (src/win/shaders) are compiled here, when the editor is
        # built, into headers of bytecode that D3D11TraceRenderer.cpp includes: the plugin carries
        # no shader compiler and loads none. Only the Visual Studio generators compile .hlsl
        # sources; with another, the headers would never be written.
        if(NOT CMAKE_GENERATOR MATCHES "^Visual Studio")
            message(FATAL_ERROR
                "The Windows editor's shaders are compiled by a Visual Studio generator; "
                "${CMAKE_GENERATOR} does not compile .hlsl sources. Configure with a Visual Studio "
                "generator (the windows-x64 preset).")
        endif()
        set(traceShaderDir ${CMAKE_CURRENT_BINARY_DIR}/shaders)
        file(MAKE_DIRECTORY ${traceShaderDir})
        foreach(shader BandPixel BandVertex ClearPixel CompositePixel CompositeVertex LayerPixel
                       TracePixel TraceVertex)
            if(shader MATCHES "Vertex$")
                set(shaderType Vertex)
            else()
                set(shaderType Pixel)
            endif()
            target_sources(editor_core PRIVATE src/win/shaders/${shader}.hlsl)
            # Feature level 11_0's shader model. /Gis: IEEE strictness, the page's arithmetic
            # exactly, so that a test that is false for NaN stays one (TracePixel.hlsl drops a pixel
            # on one). The header alone: no compiled shader object beside it.
            set_source_files_properties(src/win/shaders/${shader}.hlsl PROPERTIES
                VS_SHADER_TYPE ${shaderType}
                VS_SHADER_MODEL 5.0
                VS_SHADER_ENTRYPOINT main
                VS_SHADER_FLAGS "/Gis"
                VS_SHADER_OUTPUT_HEADER_FILE "${traceShaderDir}/${shader}.h"
                VS_SHADER_VARIABLE_NAME "k${shader}Shader"
                VS_SHADER_OBJECT_FILE_NAME "")
        endforeach()
        # What the stages include: listed so that they show beside them, and compiled by nothing.
        target_sources(editor_core PRIVATE src/win/shaders/Band.hlsli src/win/shaders/Fade.hlsli
                                           src/win/shaders/Trace.hlsli)
        set_source_files_properties(src/win/shaders/Band.hlsli src/win/shaders/Fade.hlsli
                                    src/win/shaders/Trace.hlsli PROPERTIES HEADER_FILE_ONLY TRUE)
        target_include_directories(editor_core PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
    endif()
else()
    target_sources(editor_core PRIVATE src/linux/PlatformLinux.cpp) # Built for the checks.
endif()

if(BUILD_TESTING)
    add_executable(editor_tests
        tests/ChosenSizeTests.cpp
        tests/DelayReturnTests.cpp
        tests/EmbeddedAssetsTests.cpp
        tests/FrameBarcodeTests.cpp
        tests/FrameFlowTests.cpp
        tests/FrameViewTests.cpp
        tests/MinimumHeightTests.cpp
        tests/PageRulesTests.cpp
        tests/PictureChangeTests.cpp
        tests/PointerHoldTests.cpp
        tests/PresentedCountsTests.cpp
        tests/SessionRecordingTests.cpp
        tests/SessionTests.cpp
        tests/TraceGeometryTests.cpp
        tests/TraceLayerCoreTests.cpp
        tests/TraceViewTests.cpp
        tests/TransportTests.cpp
        tests/WakeGridTests.cpp
    )
    target_compile_definitions(editor_tests
        PRIVATE ORIZON_PROTOCOL_TEST_DATA_DIR="${PROJECT_SOURCE_DIR}/protocol/tests/data"
                ORIZON_EDITOR_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
                ORIZON_RECORDINGS_DIR="${PROJECT_SOURCE_DIR}/protocol/tests/data/sessions"
                ORIZON_TEST_BRAND_MARK="${PROJECT_SOURCE_DIR}/ui/src/brand/mark.svg"
                ORIZON_TEST_UI_TOKENS="${PROJECT_SOURCE_DIR}/ui/src/tokens.css")
    # tests/support: BareView, the editor with no plugin format around it.
    target_include_directories(editor_tests PRIVATE src tests/support)
    target_link_libraries(editor_tests
        PRIVATE editor_core engine_test_support branding orizon_warnings GTest::gtest_main)
    if(APPLE)
        target_sources(editor_tests PRIVATE tests/DisplayWaitTests.mm tests/EditorTests.mm tests/MetalTraceRendererTests.mm
                                            tests/NativeTracesTests.mm tests/TraceLayerTests.mm)
        target_link_libraries(editor_tests PRIVATE "-framework Cocoa" "-framework Metal"
                                                   "-framework QuartzCore" "-framework WebKit" z)
        set_source_files_properties(tests/DisplayWaitTests.mm tests/EditorTests.mm tests/MetalTraceRendererTests.mm
                                    tests/NativeTracesTests.mm tests/TraceLayerTests.mm
                                    PROPERTIES COMPILE_OPTIONS -fobjc-arc)
        # The layout probe, built twice from one source (tests/layout/LayoutProbe.mm): against the
        # build's SDK, and linked as macOS 11.0, the SDK REAPER 7.83 is built with. WebKit keeps
        # some layout for apps built against older SDKs, keyed to the main executable's (#424);
        # LayoutAcrossSdksTest compares the two. The probe links only Cocoa and WebKit, and reads
        # the editor's sizes from headers, so its link can name any SDK.
        foreach(probe layout_probe layout_probe_old_sdk)
            add_executable(${probe} tests/layout/LayoutProbe.mm)
            target_include_directories(${probe} PRIVATE
                include $<TARGET_PROPERTY:engine,INTERFACE_INCLUDE_DIRECTORIES>)
            target_link_libraries(${probe} PRIVATE protocol orizon_warnings "-framework Cocoa"
                                                   "-framework WebKit")
            set_source_files_properties(tests/layout/LayoutProbe.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
            # The page it loads is the editor's, built with editor_core.
            add_dependencies(${probe} editor_core)
        endforeach()
        target_link_options(layout_probe_old_sdk PRIVATE
            "LINKER:-platform_version,macos,${CMAKE_OSX_DEPLOYMENT_TARGET},11.0")
        target_sources(editor_tests PRIVATE tests/LayoutAcrossSdksTests.mm)
        set_source_files_properties(tests/LayoutAcrossSdksTests.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
        target_compile_definitions(editor_tests PRIVATE
            ORIZON_LAYOUT_PROBE="$<TARGET_FILE:layout_probe>"
            ORIZON_LAYOUT_PROBE_OLD_SDK="$<TARGET_FILE:layout_probe_old_sdk>"
            ORIZON_LAYOUT_WALK="${CMAKE_CURRENT_SOURCE_DIR}/tests/layout/walk.js"
            ORIZON_UI_DIST="${uiOutputDir}")
        add_dependencies(editor_tests layout_probe layout_probe_old_sdk)
    elseif(WIN32)
        target_sources(editor_tests PRIVATE tests/D3D11TraceRendererTestsWin.cpp
                                            tests/EditorTestsWin.cpp tests/TraceLayerTestsWin.cpp)
        # The web view tests add their own handlers to WebView2's events.
        target_link_libraries(editor_tests PRIVATE webview2)
    endif()
    # The editor tests run alone, though the other tests run in parallel: on Windows every
    # process's views share one WebView2 browser process, which some tests end on purpose, and a
    # page loaded beside a full machine misses the tests' timeouts.
    # Metal's API validation (read by Metal only, so macOS only) checks how the native traces call
    # Metal: a binding shorter than the shader's argument stops the test, as nothing checks a
    # release build. The renderer's tests, which draw every pipeline and binding offscreen with no
    # display link, always run with it. The others draw at a display's pace and wait a second or
    # two for it, which validation's extra work can overrun on CI's virtual Macs: they run with it
    # off CI only (GitHub Actions sets CI), where the real drawable and its presenting are checked.
    gtest_discover_tests(editor_tests DISCOVERY_TIMEOUT 30
                         TEST_FILTER "MetalTraceRenderer*:Traces/MetalTraceRendererGrowth.*"
                         PROPERTIES RUN_SERIAL TRUE ENVIRONMENT MTL_DEBUG_LAYER=1)
    gtest_discover_tests(editor_tests DISCOVERY_TIMEOUT 30
                         TEST_FILTER "-MetalTraceRenderer*:Traces/MetalTraceRendererGrowth.*"
                         PROPERTIES RUN_SERIAL TRUE ${ORIZON_LOCAL_METAL_VALIDATION})
endif()

# The performance benchmark: the real page under a simulated host, in WKWebView (macOS only).
# See bench/PerfBench.mm.
if(ORIZON_BENCH AND APPLE)
    add_executable(perf_bench bench/PerfBench.mm)
    target_include_directories(perf_bench PRIVATE src tests/support)
    target_link_libraries(perf_bench
        PRIVATE editor_core engine_bench_support orizon_warnings "-framework Cocoa"
                "-framework WebKit" "-framework IOKit")
    set_source_files_properties(bench/PerfBench.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    if(BUILD_TESTING)
        # perf_bench refuses a scenario it cannot play, rather than playing another under its name:
        # one that pans while frozen, one that is triggered (it plays free-running), ones that set
        # track names, their own host block or more instances than they show (it plays 10 ms blocks
        # and the shown tracks, unnamed), and one that is not there. It refuses before it opens a
        # window. (A zoomed one it plays: --view.)
        foreach(scenario compare-15-frozen-pan single-triggered multi-7-four-bars-stepped
                         multi-7-four-bars-stepped-64 multi-7-of-64-instances-stepped
                         no-such-scenario)
            add_test(NAME PerfBench.Refuses.${scenario}
                     COMMAND ${CMAKE_COMMAND} -DBENCH=$<TARGET_FILE:perf_bench>
                             -DARGS=--scenario=${scenario}
                             "-DREFUSES=no scenario perf_bench can play is named ${scenario}"
                             -P ${PROJECT_SOURCE_DIR}/engine/bench/BenchTest.cmake)
        endforeach()
    endif()

    # The showcase video, filmed from the real page frame by frame. See showcase/Showcase.mm.
    add_executable(showcase showcase/Showcase.mm)
    target_include_directories(showcase PRIVATE tests/support)
    target_link_libraries(showcase
        PRIVATE editor_core orizon_warnings "-framework Cocoa" "-framework WebKit"
                "-framework AVFoundation" "-framework CoreMedia" "-framework CoreVideo"
                "-framework CoreText")
    set_source_files_properties(showcase/Showcase.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
endif()

configure_file(include/engine/Version.h.in ${CMAKE_CURRENT_BINARY_DIR}/include/engine/Version.h @ONLY)

add_library(engine STATIC
    src/AnalysisWorker.cpp
    src/Analyzer.cpp
    src/analyzer/CommandInbox.cpp
    src/analyzer/Compare.cpp
    src/analyzer/FrameBody.cpp
    src/analyzer/Freeze.cpp
    src/analyzer/LaneFrames.cpp
    src/analyzer/LaneMapping.cpp
    src/analyzer/Lanes.cpp
    src/analyzer/Pacing.cpp
    src/analyzer/Readouts.cpp
    src/analyzer/SingleView.cpp
    src/analyzer/SweepPlacer.cpp
    src/analyzer/WindowPlacement.cpp
    src/analyzer/Reads.cpp
    src/BlockClock.cpp
    src/BlockStats.cpp
    src/CaptureRing.cpp
    src/ChannelViews.cpp
    src/EngineRegistry.cpp
    src/Fft.cpp
    src/FrameEncoder.cpp
    src/FramePacing.cpp
    src/FreeRunning.cpp
    src/HoldBuffer.cpp
    src/InstanceRegistry.cpp
    src/LaneHold.cpp
    src/Meter.cpp
    src/MonotonicClock.cpp
    src/Motion.cpp
    src/PairAnalysis.cpp
    src/Reducer.cpp
    src/Reconstruction.cpp
    src/SettingJson.cpp
    src/Settings.cpp
    src/State.cpp
    src/Sweep.cpp
    src/SweepImage.cpp
    src/Timeline.cpp
    src/Trigger.cpp
    src/Version.cpp
)
target_include_directories(engine PUBLIC include ${CMAKE_CURRENT_BINARY_DIR}/include)
# The analyzer's components (src/analyzer) are private to the engine.
target_include_directories(engine PRIVATE src)
target_link_libraries(engine PUBLIC protocol nlohmann_json::nlohmann_json PRIVATE orizon_warnings)
# The engine's loops run per sample, and the development build is the one tried in hosts: it is
# optimised even in Debug builds (debug information stays). MSVC's Debug run-time checks cannot be
# combined with optimisation, so Windows hosts are tried with a release build instead.
if(NOT MSVC)
    target_compile_options(engine PRIVATE $<$<CONFIG:Debug>:-O2>)
endif()

if(BUILD_TESTING)
    # Test-only library that replaces the global allocation operators.
    add_library(engine_test_support STATIC tests/support/AllocationCounter.cpp)
    target_include_directories(engine_test_support PUBLIC tests/support)
    target_link_libraries(engine_test_support PRIVATE orizon_warnings)

    add_executable(engine_test_support_tests tests/support/AllocationCounterTests.cpp)
    target_link_libraries(engine_test_support_tests
        PRIVATE engine_test_support orizon_warnings GTest::gtest_main)
    gtest_discover_tests(engine_test_support_tests DISCOVERY_TIMEOUT 30)

    add_executable(engine_tests
        tests/AnalysisWorkerTests.cpp
        tests/AnalyzerGridTests.cpp
        tests/AnalyzerTests.cpp
        tests/BlockClockTests.cpp
        tests/BlockStatsTests.cpp
        tests/CaptureRingTests.cpp
        tests/ChannelViewsTests.cpp
        tests/EngineRegistryTests.cpp
        tests/FftTests.cpp
        tests/FrameEncoderTests.cpp
        tests/FramePacingTests.cpp
        tests/FreeRunningTests.cpp
        tests/HoldBufferTests.cpp
        tests/InstanceRegistryTests.cpp
        tests/LaneHoldTests.cpp
        tests/MatrixTests.cpp
        tests/MeterTests.cpp
        tests/MotionTests.cpp
        tests/PacedAnalyzerTests.cpp
        tests/PacedSweepTests.cpp
        tests/PairAnalysisTests.cpp
        tests/ReconstructionTests.cpp
        tests/RecordBlockTests.cpp
        tests/ColumnWaveTests.cpp
        tests/ReducerTests.cpp
        tests/SettingsTests.cpp
        tests/SignalCorpusTests.cpp
        tests/StateFaultTests.cpp
        tests/StateTests.cpp
        tests/SweepImageTests.cpp
        tests/SweepTests.cpp
        tests/TimelineTests.cpp
        tests/TriggerTests.cpp
        tests/VersionTests.cpp
    )
    target_compile_definitions(engine_tests
        PRIVATE ORIZON_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
                ORIZON_PROTOCOL_TEST_DATA_DIR="${PROJECT_SOURCE_DIR}/protocol/tests/data"
                ORIZON_CORPUS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/corpus")
    target_link_libraries(engine_tests
        PRIVATE engine engine_test_support orizon_warnings GTest::gtest_main)
    if(MSVC)
        # The parameterised suites instantiate more templates than an optimised object file holds
        # sections for by default.
        target_compile_options(engine_tests PRIVATE /bigobj)
    endif()
    gtest_discover_tests(engine_tests DISCOVERY_TIMEOUT 30)

endif()

if(ORIZON_BENCH)
    # What the benchmarks share: the scenarios they play and the material, the same every run.
    add_library(engine_bench_support INTERFACE)
    target_include_directories(engine_bench_support INTERFACE bench/include)
    target_link_libraries(engine_bench_support INTERFACE protocol)

    # The analysis's work per frame, deterministic: counted under Cachegrind in CI
    # (scripts/engine-work.sh), timed on its own.
    add_executable(analysis_bench bench/AnalysisBench.cpp)
    target_link_libraries(analysis_bench PRIVATE engine engine_bench_support orizon_warnings)

    if(BUILD_TESTING)
        # The bench writes the run the engine-work gate reads; it refuses a scenario none of whose
        # frames shows anything (here, with no columns to draw), so that CI never compares one
        # that measures nothing; it refuses a name or a number it cannot read; and it fails when
        # it cannot write its results.
        set(benchTest ${CMAKE_COMMAND} -DBENCH=$<TARGET_FILE:analysis_bench>)
        set(benchScript ${CMAKE_CURRENT_SOURCE_DIR}/bench/BenchTest.cmake)
        set(benchRun "--scenario=single-one-bar --frames=2")
        add_test(NAME AnalysisBench.WritesARunTheGateReads
                 COMMAND ${benchTest} "-DARGS=${benchRun}"
                         -DJSON=${CMAKE_CURRENT_BINARY_DIR}/bench-test/single-one-bar.json
                         -DNODE=${NODE_EXECUTABLE}
                         -DGATE=${PROJECT_SOURCE_DIR}/scripts/engine-work.ts -P ${benchScript})
        add_test(NAME AnalysisBench.RefusesAScenarioThatShowsNothing
                 COMMAND ${benchTest} "-DARGS=${benchRun} --columns=0"
                         "-DREFUSES=the scenario measures nothing" -P ${benchScript})
        add_test(NAME AnalysisBench.RefusesAnUnknownScenario
                 COMMAND ${benchTest} -DARGS=--scenario=no-such-scenario
                         "-DREFUSES=Unknown scenario" -P ${benchScript})
        # Frozen and panned, every frame shows another part of the held audio: measured, it shows
        # something, so the refusal above covers it as well.
        add_test(NAME AnalysisBench.MeasuresAFrozenViewPanned
                 COMMAND ${benchTest} "-DARGS=--scenario=compare-15-frozen-pan --frames=4"
                         -P ${benchScript})
        # A stepped scenario runs the analysis worker's steps between the frames it measures, as the
        # plugin does, so that the engine-work check counts the work done between frames too.
        add_test(NAME AnalysisBench.StepsBetweenFramesAsTheWorkerDoes
                 COMMAND ${benchTest} "-DARGS=--scenario=multi-7-four-bars-stepped --frames=3"
                         "-DEXPECTS=steps between frames: [1-9]" -P ${benchScript})
        add_test(NAME AnalysisBench.RefusesAFrameCountThatIsNotANumber
                 COMMAND ${benchTest} "-DARGS=${benchRun} --frames=abc"
                         "-DREFUSES=analysis_bench:" -P ${benchScript})
        add_test(NAME AnalysisBench.SaysWhenItCannotWriteItsResults
                 COMMAND ${benchTest} "-DARGS=${benchRun}"
                         -DJSON=${CMAKE_CURRENT_BINARY_DIR}/bench-test-missing/single-one-bar.json
                         "-DREFUSES=Could not write" -P ${benchScript})
    endif()
endif()

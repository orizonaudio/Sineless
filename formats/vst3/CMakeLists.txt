# The VST3 processor, controller and factory.
add_library(vst3 STATIC
    src/Controller.cpp
    src/Processor.cpp
)
target_include_directories(vst3 PUBLIC src)
target_link_libraries(vst3
    PUBLIC engine editor sdk branding "$<$<PLATFORM_ID:Darwin>:-framework CoreFoundation>"
    PRIVATE orizon_warnings
)

# The bundle takes the product's name (cmake/Branding.cmake): Sineless.vst3, or the unbranded one.
smtg_add_vst3plugin(SinelessVST3 PACKAGE_NAME ${SINELESS_PRODUCT_NAME} SOURCES_LIST src/Factory.cpp)
target_link_libraries(SinelessVST3 PRIVATE vst3 orizon_warnings)
# The licences travel with the plugin (cmake/Licences.cmake).
orizon_licence_files(VST3 pluginLicences)
smtg_target_add_plugin_resources(SinelessVST3 RESOURCES ${pluginLicences})
set_target_properties(SinelessVST3 PROPERTIES
    MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/resource/Info.plist.in
    MACOSX_BUNDLE_GUI_IDENTIFIER ${SINELESS_BUNDLE_ID}
    MACOSX_BUNDLE_BUNDLE_NAME ${SINELESS_PRODUCT_NAME}
    MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
    MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
)
# Finder shows the bundle as one item only when it has a PkgInfo file, which the SDK writes
# for the Xcode generator alone.
if(APPLE)
    add_custom_command(TARGET SinelessVST3 POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_CURRENT_SOURCE_DIR}/resource/PkgInfo
            $<TARGET_BUNDLE_CONTENT_DIR:SinelessVST3>/PkgInfo
        VERBATIM
    )
endif()

if(BUILD_TESTING)
    add_executable(vst3_tests
        tests/EngineLinkTests.cpp tests/ProcessorTests.cpp tests/StateFaultTests.cpp
        tests/StateTests.cpp)
    # The SDK ships MemoryStream (a host-side IBStream) as a source file only.
    target_sources(vst3_tests
        PRIVATE ${vst3sdk_SOURCE_DIR}/public.sdk/source/common/memorystream.cpp)
    target_link_libraries(vst3_tests
        PRIVATE vst3 sdk_hosting engine_test_support orizon_warnings GTest::gtest_main)
    gtest_discover_tests(vst3_tests DISCOVERY_TIMEOUT 30)
    add_test(NAME Plugin.CarriesItsLicences
        COMMAND ${CMAKE_COMMAND} "-DRESOURCES=$<TARGET_FILE_DIR:SinelessVST3>/../Resources"
                -DWINDOWS=${WIN32} -DBRANDED=${SINELESS_BRANDING}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/CarriesItsLicences.cmake)
endif()

# The audio-thread benchmark: process() timed against the block deadline. See bench/ProcessBench.cpp.
if(ORIZON_BENCH)
    add_executable(process_bench bench/ProcessBench.cpp)
    target_link_libraries(process_bench PRIVATE vst3 orizon_warnings)
endif()

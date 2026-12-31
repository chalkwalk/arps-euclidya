if(NOT TARGET Catch2::Catch2WithMain)
    include(FetchContent)
    FetchContent_Declare(Catch2
        GIT_REPOSITORY https://github.com/catchorg/Catch2.git
        GIT_TAG v3.7.1)
    FetchContent_MakeAvailable(Catch2)
endif()

# Prevent Catch2 headers from tripping -Werror on our strict flags.
get_target_property(_c2inc Catch2 INTERFACE_INCLUDE_DIRECTORIES)
set_target_properties(Catch2 PROPERTIES
    INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${_c2inc}")
get_target_property(_c2wm_inc Catch2WithMain INTERFACE_INCLUDE_DIRECTORIES)
set_target_properties(Catch2WithMain PROPERTIES
    INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${_c2wm_inc}")

juce_add_console_app(ArpsTests PRODUCT_NAME "ArpsTests")

target_sources(ArpsTests PRIVATE
    ${ARPS_CORE_SOURCES}
    TestMain.cpp
    TestMpeCondition.cpp
    TestEuclideanMigration.cpp
    TestMacroResolution.cpp
    TestNodeProcess.cpp
    TestQuantizerNode.cpp
    TestWalkNode.cpp
    TestNodeProcessMore.cpp
    TestHarmonicAnalysis.cpp
    TestGraphEngineTopology.cpp
    TestPortTypes.cpp
    TestGraphStateRoundTrip.cpp
    TestNodeRegistry.cpp
    TestClockManager.cpp
    TestMidiOutTransport.cpp
    TestReleaseRegressions.cpp
    TestBuiltInSynth.cpp)

target_include_directories(ArpsTests PRIVATE ${CMAKE_SOURCE_DIR}/src)

target_compile_definitions(ArpsTests PRIVATE
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    ARPS_BUILD_TESTS=1
    ARPS_TEST_DATA_DIR="${CMAKE_SOURCE_DIR}/patches")

target_link_libraries(ArpsTests PRIVATE
    chalkwalk::music
    chalkwalk::seed
    chalkwalk::dsp
    NodeLayoutData
    FactoryScaleData
    juce::juce_audio_utils
    Catch2::Catch2WithMain
    juce::juce_recommended_config_flags)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(ArpsTests PRIVATE
        -Wall -Wextra -Wpedantic
        -Wsign-conversion -Wfloat-conversion -Wshadow -Werror)
endif()

add_test(NAME ArpsUnitTests COMMAND ArpsTests)

# ---------------------------------------------------------------------------
# The promotion floor.
#
# `DESIGN.md` says this project contributes its tuning work to the shared
# libraries and receives the Euclidean generator back. chalkwalk-music is
# C++17 and this tree is C++20, so a file on its way out can take a C++20
# feature -- or merely drop an include and reach it transitively -- and still
# build and pass here. It fails when somebody tries to move it, which is far
# too late and lands on the wrong person.
#
# WHICH files are leaving is the interesting part, and it is declared in
# cmake/PromotionSet.cmake rather than inferred from what happens to compile
# without JUCE -- half this tree's node headers do that by accident.
# ---------------------------------------------------------------------------
add_test(NAME promotion-readiness
         COMMAND ${CMAKE_COMMAND}
                 -DSRC_DIR=${CMAKE_SOURCE_DIR}/src
                 -DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}
                 -DCXX_FRONTEND_VARIANT=${CMAKE_CXX_COMPILER_FRONTEND_VARIANT}
                 -DEXTRA_INCLUDES=${CMAKE_SOURCE_DIR}/libs/music/include
                 -P ${CMAKE_SOURCE_DIR}/cmake/CheckPromotionReadiness.cmake)
# Reported as skipped, not passed, where the script declines to run (MSVC).
set_tests_properties(promotion-readiness PROPERTIES
    SKIP_REGULAR_EXPRESSION "promotion-readiness: SKIPPED")

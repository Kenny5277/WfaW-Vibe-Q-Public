cmake_minimum_required(VERSION 3.22)
project(WfaWVibeQ VERSION 0.1.0 LANGUAGES CXX)
message(STATUS "C++ compiler: ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
if(MSVC)
    message(STATUS "VS toolset: ${CMAKE_VS_PLATFORM_TOOLSET}; Windows SDK: ${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
include(CTest)

option(WFAW_BUILD_PLUGIN "Build the JUCE VST3 shell" ON)
add_library(wfaw_core INTERFACE)
target_include_directories(wfaw_core INTERFACE src/core)
find_package(Threads REQUIRED)

if(BUILD_TESTING)
    add_executable(phase6_oversampling tests/phase6_oversampling.cpp)
    target_link_libraries(phase6_oversampling PRIVATE wfaw_core)
    add_test(NAME phase6_oversampling COMMAND phase6_oversampling)
    add_executable(phase5f_dynamics tests/phase5f_dynamics.cpp)
    target_link_libraries(phase5f_dynamics PRIVATE wfaw_core)
    add_test(NAME phase5f_dynamics COMMAND phase5f_dynamics)
    add_executable(phase5f_sidechain_tools tests/phase5f_sidechain_tools.cpp)
    target_link_libraries(phase5f_sidechain_tools PRIVATE wfaw_core)
    add_test(NAME phase5f_sidechain_tools COMMAND phase5f_sidechain_tools)
    add_executable(phase5e_sidechain tests/phase5e_sidechain.cpp)
    target_link_libraries(phase5e_sidechain PRIVATE wfaw_core)
    add_test(NAME phase5e_sidechain COMMAND phase5e_sidechain)
    add_executable(phase5d_learn_core tests/phase5d_learn.cpp)
    target_link_libraries(phase5d_learn_core PRIVATE wfaw_core)
    add_test(NAME phase5d_learn_core COMMAND phase5d_learn_core)
    set(WFAW_PHASE5E_CORE "" CACHE PATH "Pinned Phase 5E core checkout for the audio comparison")
    if(WFAW_PHASE5E_CORE)
        add_executable(phase5f_audio tests/phase5c_audio.cpp)
        target_link_libraries(phase5f_audio PRIVATE wfaw_core)
        add_executable(phase5e_audio_reference tests/phase5c_audio.cpp)
        target_include_directories(phase5e_audio_reference PRIVATE "${WFAW_PHASE5E_CORE}")
        add_test(NAME phase5f_audio_equivalence
            COMMAND "${CMAKE_COMMAND}" "-DBASELINE=$<TARGET_FILE:phase5e_audio_reference>"
                "-DCANDIDATE=$<TARGET_FILE:phase5f_audio>" "-DOUT=${CMAKE_CURRENT_BINARY_DIR}"
                -P "${PROJECT_SOURCE_DIR}/ci/compare-phase5-audio.cmake")
    endif()

    add_executable(phase5a_foundation_test tests/phase5a_foundation_test.cpp)
    target_link_libraries(phase5a_foundation_test PRIVATE wfaw_core Threads::Threads)
    add_test(NAME phase5a_foundation COMMAND phase5a_foundation_test)

    add_executable(phase4e_research_test tests/phase4e_research_test.cpp)
    target_link_libraries(phase4e_research_test PRIVATE wfaw_core)
    add_test(NAME phase4e_research COMMAND phase4e_research_test)

    add_executable(state_smoke tests/state_smoke.cpp)
    target_link_libraries(state_smoke PRIVATE wfaw_core)
    add_test(NAME state_v1 COMMAND state_smoke)

    foreach(test_target IN ITEMS filter_design_test filter_experiments eq_engine_test engine_modulation eq_state_test response_plot_test graph_workspace_test filter_glyphs_test output_gain_test)
        add_executable(${test_target} tests/${test_target}.cpp)
        target_link_libraries(${test_target} PRIVATE wfaw_core)
    endforeach()
    add_test(NAME filter_design COMMAND filter_design_test)
    add_test(NAME filter_experiments COMMAND filter_experiments "${CMAKE_CURRENT_BINARY_DIR}/transition.csv")
    add_test(NAME eq_engine COMMAND eq_engine_test)
    add_test(NAME engine_modulation COMMAND engine_modulation "${CMAKE_CURRENT_BINARY_DIR}/modulation.csv")
    add_test(NAME eq_state_migrations COMMAND eq_state_test)
    add_test(NAME output_gain COMMAND output_gain_test)
    foreach(test_target IN ITEMS phase4a_routing_test phase4a_morph_test phase4a_covariance_test phase4a_engine_test phase4a_replay_test)
        add_executable(${test_target} tests/${test_target}.cpp)
        target_link_libraries(${test_target} PRIVATE wfaw_core)
        add_test(NAME ${test_target} COMMAND ${test_target})
    endforeach()
    foreach(test_target IN ITEMS auto_hybrid_test auto_production_test auto_engine_gain_test auto_replay_gain_test auto_worker_test)
        add_executable(${test_target} tests/${test_target}.cpp)
        target_link_libraries(${test_target} PRIVATE wfaw_core Threads::Threads)
        add_test(NAME ${test_target} COMMAND ${test_target})
    endforeach()
    add_test(NAME response_plot COMMAND response_plot_test)
    add_test(NAME graph_workspace COMMAND graph_workspace_test)
    add_test(NAME filter_glyphs COMMAND filter_glyphs_test)
    foreach(test_target IN ITEMS spectrum_analyzer_test spectrum_eq_integration_test)
        add_executable(${test_target} tests/${test_target}.cpp)
        target_link_libraries(${test_target} PRIVATE wfaw_core Threads::Threads)
    endforeach()
    add_test(NAME spectrum_analyzer COMMAND spectrum_analyzer_test)
    add_test(NAME spectrum_eq_integration COMMAND spectrum_eq_integration_test)
    add_executable(spectrum_grab_test tests/spectrum_grab_test.cpp)
    target_link_libraries(spectrum_grab_test PRIVATE wfaw_core)
    add_test(NAME spectrum_grab COMMAND spectrum_grab_test)
    foreach(test_target IN ITEMS audition_test audition_integration_test)
        add_executable(${test_target} tests/${test_target}.cpp)
        target_link_libraries(${test_target} PRIVATE wfaw_core Threads::Threads)
    endforeach()
    add_test(NAME audition COMMAND audition_test)
    add_test(NAME audition_integration COMMAND audition_integration_test)

    find_package(Python3 3.10 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME pcm_comparator
            COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s tests -p test_pcm.py -v)
        set_tests_properties(pcm_comparator PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    endif()
endif()

if(NOT WFAW_BUILD_PLUGIN)
    return()
endif()

enable_language(C)
set(WFAW_JUCE_DIR "${PROJECT_SOURCE_DIR}/.deps/JUCE" CACHE PATH "Clean pinned JUCE checkout")
set(juce_revision 654bdbc7a9db0dae90849b44abe91f339e9f0768)
find_package(Git REQUIRED)
if(NOT EXISTS "${WFAW_JUCE_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "JUCE checkout missing. See DEPENDENCIES.md or set WFAW_JUCE_DIR.")
endif()
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${WFAW_JUCE_DIR}" rev-parse HEAD
    RESULT_VARIABLE git_result OUTPUT_VARIABLE juce_head OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT git_result EQUAL 0 OR NOT juce_head STREQUAL juce_revision)
    message(FATAL_ERROR "Expected JUCE 9.0.6 at ${juce_revision}, found '${juce_head}'.")
endif()
add_subdirectory("${WFAW_JUCE_DIR}" "${PROJECT_BINARY_DIR}/juce" EXCLUDE_FROM_ALL)

if(BUILD_TESTING)
    add_executable(phase6_juce tests/phase6_juce.cpp)
    target_compile_definitions(phase6_juce PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
    target_link_libraries(phase6_juce PRIVATE wfaw_core juce::juce_dsp juce::juce_recommended_config_flags)
endif()

include(cmake/BuildMilestone.cmake)
execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --verify HEAD
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    RESULT_VARIABLE wfaw_git_result OUTPUT_VARIABLE wfaw_full_revision
    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
set(WFAW_BUILD_REVISION "local")
if(wfaw_git_result EQUAL 0)
    string(SUBSTRING "${wfaw_full_revision}" 0 7 WFAW_BUILD_REVISION)
    execute_process(COMMAND "${GIT_EXECUTABLE}" symbolic-ref -q HEAD
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
        OUTPUT_VARIABLE wfaw_branch_ref OUTPUT_STRIP_TRAILING_WHITESPACE)
    foreach(path HEAD "${wfaw_branch_ref}" packed-refs)
        if(NOT path STREQUAL "")
            execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --path-format=absolute --git-path "${path}"
                WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
                OUTPUT_VARIABLE wfaw_ref_file OUTPUT_STRIP_TRAILING_WHITESPACE)
            if(EXISTS "${wfaw_ref_file}")
                set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${wfaw_ref_file}")
            endif()
        endif()
    endforeach()
endif()
string(TIMESTAMP WFAW_BUILD_DATE "%Y-%m-%d" UTC)
configure_file(cmake/BuildInfo.h.in generated/BuildInfo.h @ONLY)
message(STATUS "WfaW Phase ${WFAW_PHASE} · ${WFAW_BUILD_REVISION} · ${WFAW_BUILD_DATE} UTC")

function(wfaw_add_plugin target name bundle code)
    juce_add_plugin(${target}
        COMPANY_NAME "World from a Window"
        BUNDLE_ID "${bundle}"
        PLUGIN_MANUFACTURER_CODE Wfaw
        PLUGIN_CODE ${code}
        PRODUCT_NAME "${name}"
        FORMATS VST3
        VST3_CATEGORIES Fx EQ
        IS_SYNTH FALSE
        NEEDS_MIDI_INPUT FALSE
        NEEDS_MIDI_OUTPUT FALSE
        COPY_PLUGIN_AFTER_BUILD FALSE)
    target_sources(${target} PRIVATE src/plugin/Processor.cpp)
    target_include_directories(${target} PRIVATE "${PROJECT_BINARY_DIR}/generated")
    target_compile_definitions(${target} PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0)
    target_link_libraries(${target} PRIVATE wfaw_core juce::juce_audio_processors
        juce::juce_recommended_config_flags Threads::Threads)
    if(WIN32)
        target_link_libraries(${target} PRIVATE comctl32)
    endif()
endfunction()

wfaw_add_plugin(WfaWVibeQ "WfaW Vibe Q" "audio.worldfromawindow.vibeq" Wvqe)
option(WFAW_OVERSAMPLING_DIAGNOSTIC "Build the separately identified Phase 6 qualification VST3" OFF)
if(WFAW_OVERSAMPLING_DIAGNOSTIC)
    wfaw_add_plugin(WfaWOversamplingDiagnostic "WfaW Vibe Q Oversampling Diagnostic"
        "audio.worldfromawindow.vibeq.oversamplingdiagnostic" Wvqd)
    target_compile_definitions(WfaWOversamplingDiagnostic PRIVATE WFAW_OVERSAMPLING_DIAGNOSTIC=1)
endif()
option(WFAW_DRAG_DIAGNOSTICS "Enable graph drag trace capture" OFF)
set(WFAW_DIAGNOSTIC_BUILD_ID "local" CACHE STRING "Visible drag diagnostic build identifier")
if(WFAW_DRAG_DIAGNOSTICS)
    target_compile_definitions(WfaWVibeQ PRIVATE WFAW_DRAG_DIAGNOSTICS=1
        WFAW_DIAGNOSTIC_BUILD_ID="${WFAW_DIAGNOSTIC_BUILD_ID}")
endif()

if(BUILD_TESTING)
    if(WFAW_OVERSAMPLING_DIAGNOSTIC AND WIN32)
        add_executable(phase6_diagnostic tests/phase6_diagnostic.cpp)
        target_include_directories(phase6_diagnostic PRIVATE src/plugin
            $<TARGET_PROPERTY:WfaWOversamplingDiagnostic,INCLUDE_DIRECTORIES>)
        target_compile_definitions(phase6_diagnostic PRIVATE
            $<TARGET_PROPERTY:WfaWOversamplingDiagnostic,COMPILE_DEFINITIONS>)
        target_link_libraries(phase6_diagnostic PRIVATE WfaWOversamplingDiagnostic juce::juce_recommended_config_flags)
        add_test(NAME phase6_diagnostic COMMAND phase6_diagnostic)

        add_executable(phase6_vst3 tests/phase6_vst3.cpp)
        target_compile_definitions(phase6_vst3 PRIVATE JUCE_PLUGINHOST_VST3=1 JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
        target_link_libraries(phase6_vst3 PRIVATE juce::juce_audio_processors juce::juce_recommended_config_flags)
        set(WFAW_PHASE5F_VST3 "" CACHE PATH "Verified Phase 5F VST3 bundle for native regression")
        if(WFAW_PHASE5F_VST3)
            add_test(NAME phase6_vst3 COMMAND phase6_vst3 "${WFAW_PHASE5F_VST3}"
                "$<TARGET_FILE_DIR:WfaWVibeQ_VST3>/../.." "$<TARGET_FILE_DIR:WfaWOversamplingDiagnostic_VST3>/../..")
        endif()
    endif()

    # Link the production processor archive so both tests and wrapper use the same objects.
    add_executable(processor_smoke tests/processor_smoke.cpp)
    target_include_directories(processor_smoke PRIVATE $<TARGET_PROPERTY:WfaWVibeQ,INCLUDE_DIRECTORIES>)
    target_compile_definitions(processor_smoke PRIVATE $<TARGET_PROPERTY:WfaWVibeQ,COMPILE_DEFINITIONS>)
    target_link_libraries(processor_smoke PRIVATE WfaWVibeQ juce::juce_recommended_config_flags)
    add_test(NAME processor_lifecycle COMMAND processor_smoke)
    add_test(NAME phase5a_native_performance COMMAND processor_smoke --phase5a-benchmark)
    add_test(NAME phase5e_native_performance COMMAND processor_smoke --phase5e-performance)
    add_test(NAME phase5f_native_performance COMMAND processor_smoke --phase5f-performance)
    if(WIN32)
        add_test(NAME phase5c_native_graph COMMAND processor_smoke --phase5c-graph)
        add_test(NAME phase5c_native_inspector COMMAND processor_smoke --phase5c-inspector)
        add_test(NAME phase5d_native_threshold_learning COMMAND processor_smoke --phase5d-learn)
        add_test(NAME phase5e_native_sidechain COMMAND processor_smoke --phase5e-sidechain)
        add_test(NAME phase5f_native_inspector COMMAND processor_smoke --phase5f-inspector)
        add_test(NAME phase5f_native_sidechain_tools COMMAND processor_smoke --phase5f-sidechain-tools)
    endif()
endif()

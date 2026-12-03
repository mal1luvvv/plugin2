cmake_minimum_required(VERSION 3.22)
project(BeatSampler VERSION 0.2.0)

include(FetchContent)
FetchContent_Declare(JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 7.0.12 GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(JUCE)

# ---- DSP unit tests (plain C++, no JUCE): bpm, key, slicing, pitch shift
enable_testing()
add_executable(core_tests tests/core_tests.cpp)
target_compile_features(core_tests PRIVATE cxx_std_17)
add_test(NAME core_tests COMMAND core_tests)

# ---- the plugin
juce_add_plugin(BeatSampler
    COMPANY_NAME "YourName"
    IS_SYNTH TRUE
    NEEDS_MIDI_INPUT TRUE
    PLUGIN_MANUFACTURER_CODE Yrnm
    PLUGIN_CODE Bsmp
    FORMATS VST3
    COPY_PLUGIN_AFTER_BUILD FALSE
    PRODUCT_NAME "BeatSampler")

juce_generate_juce_header(BeatSampler)

target_sources(BeatSampler PRIVATE
    Source/PluginProcessor.cpp
    Source/PluginEditor.cpp)

target_compile_definitions(BeatSampler PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_USE_MP3AUDIOFORMAT=1
    JUCE_VST3_CAN_REPLACE_VST2=0)

target_link_libraries(BeatSampler PRIVATE
    juce::juce_audio_utils
    PUBLIC juce::juce_recommended_config_flags)

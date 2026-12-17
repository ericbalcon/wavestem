cmake_minimum_required(VERSION 3.22)

# Must be set before project(): Eric's Intel Mac runs Catalina 10.15 — never raise above 10.13.
set(CMAKE_OSX_DEPLOYMENT_TARGET "10.13" CACHE STRING "Minimum macOS version" FORCE)
if(APPLE AND NOT CMAKE_OSX_ARCHITECTURES)
  set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "" FORCE)
endif()

project(WaveStem VERSION 1.0.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  add_compile_options(/utf-8)
  add_compile_definitions(_USE_MATH_DEFINES NOMINMAX)
endif()

# DeepFilterNet wrapper (Rust static library, built by native/build_wsdf.sh / CI before CMake)
set(WSDF_LIB "" CACHE FILEPATH "Path to the wsdf static library")
if(NOT WSDF_LIB)
  if(WIN32)
    set(WSDF_LIB "${CMAKE_SOURCE_DIR}/native/wsdf/target/release/wsdf.lib")
  else()
    set(WSDF_LIB "${CMAKE_SOURCE_DIR}/native/wsdf/target/release/libwsdf.a")
  endif()
endif()

set(ENGINE_SOURCES src/engine/Demucs.cpp src/engine/Dsp.cpp)
set(ENGINE_INCLUDES ${CMAKE_SOURCE_DIR}/third_party/onnxruntime/include ${CMAKE_SOURCE_DIR}/native/wsdf)
if(WIN32)
  set(WSDF_SYSLIBS ws2_32 userenv bcrypt ntdll advapi32 kernel32 synchronization)
elseif(APPLE)
  set(WSDF_SYSLIBS "-framework CoreFoundation")
else()
  set(WSDF_SYSLIBS pthread dl m rt util)
endif()

# Command line tests of the engines (no JUCE)
add_executable(SepTest tools/sep_test.cpp ${ENGINE_SOURCES})
target_include_directories(SepTest PRIVATE ${ENGINE_INCLUDES})
target_link_libraries(SepTest PRIVATE ${WSDF_LIB} ${WSDF_SYSLIBS} ${CMAKE_DL_LIBS})
add_executable(DspTest tools/dsp_test.cpp ${ENGINE_SOURCES})
target_include_directories(DspTest PRIVATE ${ENGINE_INCLUDES})
target_link_libraries(DspTest PRIVATE ${WSDF_LIB} ${WSDF_SYSLIBS} ${CMAKE_DL_LIBS})

option(WAVESTEM_TESTS_ONLY "Build only the engine tests (no JUCE)" OFF)
if(WAVESTEM_TESTS_ONLY)
  return()
endif()

if(DEFINED JUCE_SOURCE_DIR AND EXISTS "${JUCE_SOURCE_DIR}/CMakeLists.txt")
  add_subdirectory(${JUCE_SOURCE_DIR} JUCE)
else()
  include(FetchContent)
  FetchContent_Declare(JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 8.0.4 GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(JUCE)
endif()

juce_add_plugin(WaveStem
  COMPANY_NAME "Eric Tripper"
  COMPANY_WEBSITE "https://erictrippermusic.com"
  BUNDLE_ID com.erictripper.wavestem
  PLUGIN_MANUFACTURER_CODE Trpm
  PLUGIN_CODE Wstm
  FORMATS AU VST3 Standalone
  PRODUCT_NAME "WaveStem"
  IS_SYNTH TRUE
  NEEDS_MIDI_INPUT TRUE
  NEEDS_MIDI_OUTPUT FALSE
  IS_MIDI_EFFECT FALSE
  EDITOR_WANTS_KEYBOARD_FOCUS TRUE
  AU_MAIN_TYPE kAudioUnitType_MusicDevice
  VST3_CATEGORIES Instrument Sampler
  NEEDS_WEB_BROWSER TRUE
  NEEDS_WEBVIEW2 TRUE)

juce_add_binary_data(WaveStemData SOURCES ui/index.html)

target_sources(WaveStem PRIVATE src/plugin/PluginProcessor.cpp src/plugin/PluginEditor.cpp ${ENGINE_SOURCES})
target_include_directories(WaveStem PRIVATE src ${ENGINE_INCLUDES})
target_compile_definitions(WaveStem PUBLIC
  JUCE_WEB_BROWSER=1
  JUCE_USE_CURL=0
  JUCE_USE_FLAC=1
  JUCE_USE_OGGVORBIS=1
  JUCE_USE_MP3AUDIOFORMAT=1
  JUCE_USE_WINDOWS_MEDIA_FORMAT=1
  JUCE_VST3_CAN_REPLACE_VST2=0
  JUCE_DISPLAY_SPLASH_SCREEN=0
  JUCE_USE_WIN_WEBVIEW2_WITH_STATIC_LINKING=1)
target_link_libraries(WaveStem PRIVATE WaveStemData ${WSDF_LIB} ${WSDF_SYSLIBS} ${CMAKE_DL_LIBS}
  juce::juce_audio_utils juce::juce_audio_formats juce::juce_gui_extra
  PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_lto_flags juce::juce_recommended_warning_flags)

# End-to-end test of the processor (load, separate, play, export, restore)
option(WAVESTEM_PIPELINE_TEST "Build the processor pipeline test" OFF)
if(WAVESTEM_PIPELINE_TEST)
  juce_add_console_app(PipelineTest PRODUCT_NAME "PipelineTest")
  target_sources(PipelineTest PRIVATE tests/PipelineTest.cpp src/plugin/PluginProcessor.cpp ${ENGINE_SOURCES})
  target_include_directories(PipelineTest PRIVATE src ${ENGINE_INCLUDES})
  target_compile_definitions(PipelineTest PRIVATE WAVESTEM_NO_EDITOR=1 JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_USE_FLAC=1 JUCE_USE_MP3AUDIOFORMAT=1
    JucePlugin_Name="WaveStem" JucePlugin_VersionString="${PROJECT_VERSION}" JUCE_STANDALONE_APPLICATION=0)
  target_link_libraries(PipelineTest PRIVATE ${WSDF_LIB} ${WSDF_SYSLIBS} ${CMAKE_DL_LIBS}
    juce::juce_audio_processors juce::juce_audio_formats juce::juce_recommended_config_flags)
endif()

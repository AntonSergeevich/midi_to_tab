# NASLUX Stage -- мультитрек для репетиций и концертов (Windows).
# Сборка: cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --config Release
# JUCE скачивается сам; свой путь к JUCE -- -DJUCE_DIR=/path/to/JUCE.
cmake_minimum_required(VERSION 3.22)
project(NasluxStage VERSION 0.4.0)
set(CMAKE_CXX_STANDARD 17)
# Windows: среда выполнения C++ -- внутри .exe, ставить ничего не нужно
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
# Русские строки в исходниках -- UTF-8
add_compile_options("$<$<CXX_COMPILER_ID:MSVC>:/utf-8>")

if(JUCE_DIR)
  add_subdirectory(${JUCE_DIR} juce)
else()
  include(FetchContent)
  FetchContent_Declare(JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
                       GIT_TAG 8.0.4 GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(JUCE)
endif()

juce_add_gui_app(NasluxStage
  PRODUCT_NAME "NASLUX Stage"
  COMPANY_NAME "NASLUX"
  # значок программы (окно, панель задач, сам .exe) -- тот же, что у сайта
  ICON_BIG "${CMAKE_CURRENT_SOURCE_DIR}/Resources/icon.png"
  ICON_SMALL "${CMAKE_CURRENT_SOURCE_DIR}/Resources/icon.png"
  # Новая версия = новый релиз stage-v<версия>: программы у людей обновятся
  # сами, только если номер здесь вырос (см. .github/workflows/desktop.yml)
  VERSION 0.5.1)

target_sources(NasluxStage PRIVATE
  Source/Main.cpp Source/Api.cpp Source/Store.cpp Source/Engine.cpp Source/Library.cpp Source/Board.cpp Source/Concert.cpp Source/MainComponent.cpp Source/Updater.cpp)

target_compile_definitions(NasluxStage PRIVATE
  JUCE_WEB_BROWSER=0
  JUCE_USE_CURL=1
  JUCE_USE_MP3AUDIOFORMAT=1
  JUCE_WASAPI=1
  JUCE_DIRECTSOUND=1
  JUCE_APPLICATION_NAME_STRING="$<TARGET_PROPERTY:NasluxStage,JUCE_PRODUCT_NAME>"
  JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:NasluxStage,JUCE_VERSION>")

target_link_libraries(NasluxStage
  PRIVATE juce::juce_gui_extra juce::juce_cryptography juce::juce_audio_utils juce::juce_audio_devices juce::juce_audio_formats
  PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_lto_flags juce::juce_recommended_warning_flags)

# Linux -- только для проверки сборки: сеть через curl (на Windows -- своя)
if(UNIX AND NOT APPLE)
  find_package(CURL REQUIRED)
  target_link_libraries(NasluxStage PRIVATE CURL::libcurl)
endif()

# Проверка звука без звуковой карты: cmake -DNASLUX_TESTS=ON, потом ./NasluxStageTests
option(NASLUX_TESTS "Build engine tests" OFF)
if(NASLUX_TESTS)
  juce_add_console_app(NasluxStageTests PRODUCT_NAME "NasluxStageTests")
  target_sources(NasluxStageTests PRIVATE Tests/EngineTest.cpp Source/Engine.cpp Source/Store.cpp Source/Updater.cpp)
  target_compile_definitions(NasluxStageTests PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_USE_MP3AUDIOFORMAT=1)
  target_link_libraries(NasluxStageTests PRIVATE juce::juce_cryptography juce::juce_audio_utils juce::juce_audio_devices juce::juce_audio_formats
    PUBLIC juce::juce_recommended_config_flags)
endif()

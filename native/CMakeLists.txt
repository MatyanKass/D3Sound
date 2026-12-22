cmake_minimum_required(VERSION 3.16)
project(d3sound VERSION 0.1.0 LANGUAGES C)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  set(D3S_TOP ON)
  if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
  endif()
else()
  set(D3S_TOP OFF)
endif()

option(D3S_BUILD_SHARED "Собрать DLL/SO вместо статической библиотеки" OFF)
option(D3S_AVX2 "Собрать под AVX2 (x86-64-v3)" OFF)
option(D3S_BUILD_TESTS "Тесты" ${D3S_TOP})
option(D3S_BUILD_EXAMPLES "Примеры и замер скорости" ${D3S_TOP})
set(D3S_SANITIZE "" CACHE STRING "Санитайзеры, например address,undefined или thread")

set(D3S_SOURCES
  src/air.c src/convolver.c src/engine.c src/fft.c src/field.c src/hrtf.c src/materials.c src/mesh.c
  src/output.c src/paths.c src/platform.c src/reverb.c src/scene.c src/spatializer.c)

if(D3S_BUILD_SHARED)
  add_library(d3sound SHARED ${D3S_SOURCES})
  target_compile_definitions(d3sound PUBLIC D3S_SHARED PRIVATE D3S_BUILD)
else()
  add_library(d3sound STATIC ${D3S_SOURCES})
endif()
add_library(d3sound::d3sound ALIAS d3sound)

set_target_properties(d3sound PROPERTIES
  C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF
  C_VISIBILITY_PRESET hidden POSITION_INDEPENDENT_CODE ON)
target_include_directories(d3sound PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include> $<INSTALL_INTERFACE:include>)

set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
target_link_libraries(d3sound PUBLIC Threads::Threads)
if(NOT WIN32)
  target_link_libraries(d3sound PUBLIC m)
endif()

if(MSVC)
  target_compile_options(d3sound PRIVATE /W4 /utf-8 $<$<CONFIG:Release>:/O2>)
  target_compile_definitions(d3sound PRIVATE _CRT_SECURE_NO_WARNINGS)
  if(D3S_AVX2)
    target_compile_options(d3sound PRIVATE /arch:AVX2)
  endif()
else()
  # -fno-math-errno и -fno-trapping-math нужны для векторизации и на
  # результат не влияют; -ffast-math не используется: он ломает проверки NaN
  target_compile_options(d3sound PRIVATE -Wall -Wextra -Wshadow
    -fno-math-errno -fno-trapping-math $<$<CONFIG:Release>:-O3>)
  if(D3S_AVX2)
    target_compile_options(d3sound PRIVATE -mavx2 -mfma)
  endif()
endif()

if(D3S_SANITIZE)
  target_compile_options(d3sound PUBLIC -fsanitize=${D3S_SANITIZE} -g -fno-omit-frame-pointer)
  target_link_options(d3sound PUBLIC -fsanitize=${D3S_SANITIZE})
endif()

if(D3S_BUILD_EXAMPLES)
  foreach(name render_wav bench)
    add_executable(d3s_${name} examples/${name}.c)
    target_link_libraries(d3s_${name} PRIVATE d3sound)
    set_target_properties(d3s_${name} PROPERTIES C_STANDARD 11 C_EXTENSIONS OFF)
  endforeach()
endif()

# Тестам нужны внутренние функции, поэтому они линкуются только со статической.
if(D3S_BUILD_TESTS AND NOT D3S_BUILD_SHARED)
  enable_testing()
  foreach(name golden dsp physics engine voices hrtf)
    add_executable(d3s_test_${name} tests/test_${name}.c)
    target_include_directories(d3s_test_${name} PRIVATE src tests)
    target_link_libraries(d3s_test_${name} PRIVATE d3sound)
    set_target_properties(d3s_test_${name} PROPERTIES C_STANDARD 11 C_EXTENSIONS OFF)
    if(MSVC)
      target_compile_options(d3s_test_${name} PRIVATE /utf-8)
    endif()
    target_compile_definitions(d3s_test_${name} PRIVATE D3S_ASSETS="${CMAKE_CURRENT_SOURCE_DIR}/assets")
    add_test(NAME ${name} COMMAND d3s_test_${name})
  endforeach()
endif()

include(GNUInstallDirs)
install(TARGETS d3sound EXPORT d3sound-targets
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR} LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/d3sound DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

cmake_minimum_required(VERSION 3.22)
project(NoiseAnd LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
add_library(noise-core STATIC native/engine.cpp native/third_party/kiss_fft.c)
target_include_directories(noise-core PUBLIC native)
target_compile_options(noise-core PRIVATE -O3 -fvisibility=hidden)
target_link_libraries(noise-core PUBLIC ${CMAKE_DL_LIBS})
add_executable(noise-bench native/cli.cpp)
target_link_libraries(noise-bench PRIVATE noise-core)
if(NOT ANDROID)
    # Long-capture queue balance regression (no model needed): build/host/noise-resampler-test
    add_executable(noise-resampler-test tests/resampler_drift.cpp)
    target_include_directories(noise-resampler-test PRIVATE native)
    target_compile_options(noise-resampler-test PRIVATE -O2)
    add_executable(noise-turns-test tests/turns.cpp)
    target_include_directories(noise-turns-test PRIVATE native)
    # Ten-minute calls in simulated time: build/host/noise-surplus-test
    add_executable(noise-surplus-test tests/surplus_sim.cpp)
    target_include_directories(noise-surplus-test PRIVATE native)
endif()
if(ANDROID)
    target_sources(noise-core PRIVATE native/match.cpp native/speaker.cpp)
    add_executable(noise-match-test EXCLUDE_FROM_ALL tests/check_match.cpp)
    target_link_libraries(noise-match-test PRIVATE noise-core)
    target_link_options(noise-match-test PRIVATE -Wl,-z,max-page-size=16384)
    target_link_libraries(noise-core PUBLIC log)
    add_library(noise-call SHARED native/call.cpp)
    target_link_libraries(noise-call PRIVATE noise-core)
    target_link_options(noise-call PRIVATE -Wl,-z,max-page-size=16384)
    target_link_options(noise-bench PRIVATE -Wl,-z,max-page-size=16384)
    add_library(noise-zygisk SHARED native/zygisk.cpp)
    target_link_libraries(noise-zygisk PRIVATE noise-core log android)
    target_link_options(noise-zygisk PRIVATE -Wl,-z,max-page-size=16384)
    set_target_properties(noise-zygisk PROPERTIES OUTPUT_NAME arm64-v8a PREFIX "")
    # PAL incall-music writer for the cellular bridge (runs from /data/local/tmp).
    add_executable(pal-music native/pal_music.cpp)
    target_include_directories(pal-music PRIVATE native)
    target_compile_definitions(pal-music PRIVATE PAL_VENDOR_EXTRA_OUT_DEVICES=0 PAL_VENDOR_EXTRA_IN_DEVICES=0)
    target_compile_options(pal-music PRIVATE -O2 -Wall)
    target_link_libraries(pal-music PRIVATE ${CMAKE_DL_LIBS})
    target_link_options(pal-music PRIVATE -Wl,-z,max-page-size=16384)
endif()
if(ANDROID AND NOISE_AIDL_DIR)
    file(GLOB_RECURSE AIDL_SOURCES CONFIGURE_DEPENDS "${NOISE_AIDL_DIR}/src/*.cpp")
    add_library(noiseand-aidl SHARED native/aidl_effect.cpp ${AIDL_SOURCES}
        native/third_party/libfmq/src/EventFlag.cpp
        native/third_party/libfmq/src/FmqInternal.cpp
        native/third_party/libfmq/src/ErasedMessageQueue.cpp)
    set_target_properties(noiseand-aidl PROPERTIES CXX_STANDARD 20 OUTPUT_NAME noiseandaidl)
    target_include_directories(noiseand-aidl PRIVATE "${NOISE_AIDL_DIR}/include"
        "${NOISE_BINDER_DIR}/include_cpp" "${NOISE_BINDER_DIR}/include_ndk"
        native/third_party/libfmq/include native/third_party/libfmq/base native/third_party/shim)
    target_compile_options(noiseand-aidl PRIVATE -O2 -fvisibility=hidden -fvisibility-inlines-hidden)
    # libandroid.so is not reachable from the vendor audio HAL namespace; keep the
    # effect library limited to libraries that namespace exposes.
    target_link_libraries(noiseand-aidl PRIVATE noise-core binder_ndk log)
    target_link_options(noiseand-aidl PRIVATE -Wl,--exclude-libs,ALL -Wl,-z,max-page-size=16384)
    add_executable(noise-aidl-test native/aidl_test.cpp
        native/third_party/libfmq/src/EventFlag.cpp
        native/third_party/libfmq/src/FmqInternal.cpp
        native/third_party/libfmq/src/ErasedMessageQueue.cpp)
    set_target_properties(noise-aidl-test PROPERTIES CXX_STANDARD 20)
    target_include_directories(noise-aidl-test PRIVATE "${NOISE_AIDL_DIR}/include"
        "${NOISE_BINDER_DIR}/include_cpp" "${NOISE_BINDER_DIR}/include_ndk" native
        native/third_party/libfmq/include native/third_party/libfmq/base native/third_party/shim)
    target_link_libraries(noise-aidl-test PRIVATE binder_ndk log android dl)
endif()

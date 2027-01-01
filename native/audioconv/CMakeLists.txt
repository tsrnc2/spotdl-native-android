cmake_minimum_required(VERSION 3.22)
project(audioconv LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(AUDIOCONV_BUILD_TESTS "Build the unit tests and the test-only fake converter" ON)
option(AUDIOCONV_CONVERT_TEST "Also compare real conversions with FFmpeg (needs ffmpeg, LAME, numpy, mutagen)" OFF)

add_library(audioconv_core STATIC
    src/app.cpp
    src/cli.cpp
    src/codec_client.cpp
    src/file.cpp
    src/flac_writer.cpp
    src/m4a_writer.cpp
    src/md5.cpp
    src/media_pipeline.cpp
    src/mp3_writer.cpp
    src/mp4_reader.cpp
    src/ogg.cpp
    src/opus_writer.cpp
    src/progress.cpp
    src/resampler.cpp
    src/source.cpp
    src/vorbis_writer.cpp
    src/wav_writer.cpp
    src/webm_reader.cpp)
target_include_directories(audioconv_core PUBLIC src)
target_link_libraries(audioconv_core PUBLIC ${CMAKE_DL_LIBS})  # the encoders are loaded at run time
target_compile_options(audioconv_core PUBLIC -Wall -Wextra -Wpedantic -Werror)

add_executable(audioconv src/main.cpp)
target_link_libraries(audioconv PRIVATE audioconv_core)

if(ANDROID)
    # Packaged like today's libffmpeg.so: an executable with a lib*.so name, so
    # the installer extracts it into nativeLibraryDir where it may be executed.
    set_target_properties(audioconv PROPERTIES OUTPUT_NAME "libaudioconv" SUFFIX ".so")
    # libmp3lame.so lies beside it, so it is found with or without LD_LIBRARY_PATH.
    target_link_options(audioconv PRIVATE -static-libstdc++ -Wl,-z,max-page-size=16384 "-Wl,-rpath,$ORIGIN")
endif()

if(AUDIOCONV_BUILD_TESTS)
    enable_testing()

    add_executable(audioconv_tests
        tests/test_main.cpp
        tests/test_app.cpp
        tests/test_cli.cpp
        tests/test_media.cpp
        tests/test_progress.cpp
        tests/test_writers.cpp)
    target_link_libraries(audioconv_tests PRIVATE audioconv_core)
    add_test(NAME unit COMMAND audioconv_tests)

    # Test only; see tests/fake_main.cpp.
    add_executable(audioconv_fake tests/fake_main.cpp)
    target_link_libraries(audioconv_fake PRIVATE audioconv_core)

    if(NOT ANDROID)
        find_package(Threads REQUIRED)  # the tests' stand-in codec server
        target_link_libraries(audioconv_tests PRIVATE Threads::Threads)
    endif()

    if(ANDROID)
        target_link_options(audioconv_tests PRIVATE -static-libstdc++ -Wl,-z,max-page-size=16384)
        target_link_options(audioconv_fake PRIVATE -static-libstdc++ -Wl,-z,max-page-size=16384)
    else()
        # Runs spotDL's own functions against the two programs. Python is used
        # for this test only; nothing in the product is Python.
        find_package(Python3 COMPONENTS Interpreter)
        if(Python3_Interpreter_FOUND)
            add_test(NAME spotdl_contract
                COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/tests/spotdl_contract_test.py
                    --audioconv $<TARGET_FILE:audioconv>
                    --fake $<TARGET_FILE:audioconv_fake>
                    --spotdl-utils ${CMAKE_CURRENT_SOURCE_DIR}/../../app/src/main/python/spotdl/utils)
            if(AUDIOCONV_CONVERT_TEST)
                add_test(NAME convert
                    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/tests/convert_test.py
                        --audioconv $<TARGET_FILE:audioconv>
                        --spotdl-utils ${CMAKE_CURRENT_SOURCE_DIR}/../../app/src/main/python/spotdl/utils)
            endif()
        endif()
    endif()
endif()

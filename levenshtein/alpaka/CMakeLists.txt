cmake_minimum_required(VERSION 3.25)
project(levenshtein LANGUAGES C CXX)

if(alpaka_DEP_CUDA)
    enable_language(CUDA)
endif()

set(LEV_ALPAKA "" CACHE PATH "alpaka 3 checkout")

find_package(alpaka 3.0.0 CONFIG QUIET)
if(NOT alpaka_FOUND)
    if(LEV_ALPAKA)
        add_subdirectory("${LEV_ALPAKA}" alpaka)
    else()
        include(FetchContent)
        FetchContent_Declare(alpaka
            GIT_REPOSITORY https://github.com/alpaka-group/alpaka.git
            GIT_TAG 3.0.0
            GIT_SHALLOW TRUE)
        FetchContent_MakeAvailable(alpaka)
    endif()
endif()

add_library(levenshtein STATIC levenshtein.cpp)
target_link_libraries(levenshtein PRIVATE alpaka::alpaka)
target_compile_options(levenshtein PRIVATE $<$<COMPILE_LANG_AND_ID:CXX,GNU,Clang>:-march=native>)
alpaka_finalize(levenshtein)

add_executable(validate validate.cpp)
target_compile_features(validate PRIVATE cxx_std_20)
target_link_libraries(validate PRIVATE levenshtein)
enable_testing()
add_test(NAME validate COMMAND validate "${CMAKE_CURRENT_SOURCE_DIR}/../levenshtein-words.txt")

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../c/run.c" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../lib/c/benchmark.c")
    add_executable(run "${CMAKE_CURRENT_SOURCE_DIR}/../c/run.c" "${CMAKE_CURRENT_SOURCE_DIR}/../../lib/c/benchmark.c")
    target_include_directories(run PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../c" "${CMAKE_CURRENT_SOURCE_DIR}/../../lib/c")
    target_link_libraries(run PRIVATE levenshtein m)
endif()

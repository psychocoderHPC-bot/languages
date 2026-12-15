cmake_minimum_required(VERSION 3.25)
project(levenshtein LANGUAGES C CXX)

if(NOT DEFINED alpaka_DEP_OMP)
    find_package(OpenMP COMPONENTS CXX QUIET)
    if(OpenMP_CXX_FOUND)
        set(alpaka_DEP_OMP ON CACHE BOOL "Enable OpenMP dependency")
    else()
        set(alpaka_DEP_OMP OFF CACHE BOOL "Enable OpenMP dependency")
    endif()
endif()

# Keep the Alpaka dependency build limited to library targets.
set(alpaka_TESTS OFF CACHE BOOL "" FORCE)
set(alpaka_DOCS OFF CACHE BOOL "" FORCE)
set(alpaka_BENCHMARKS OFF CACHE BOOL "" FORCE)
set(alpaka_EXAMPLES OFF CACHE BOOL "" FORCE)
set(alpaka_HEADERCHECKS OFF CACHE BOOL "" FORCE)
set(alpaka_CLANG_TIDY OFF CACHE BOOL "" FORCE)
set(alpaka_HOST_MemPinningCanFail ON CACHE BOOL "Allow host NUMA memory pinning to fail")

set(LEV_ALPAKA "" CACHE PATH "alpaka 3 checkout")

find_package(alpaka 3.0.0 CONFIG QUIET)
if(NOT alpaka_FOUND)
    if(LEV_ALPAKA)
        add_subdirectory("${LEV_ALPAKA}" alpaka)
    else()
        include(FetchContent)
        FetchContent_Declare(alpaka
            GIT_REPOSITORY https://github.com/alpaka-group/alpaka.git
            GIT_TAG dev_v3.x
            GIT_SHALLOW TRUE)
        FetchContent_MakeAvailable(alpaka)
    endif()
endif()

set(LEV_ALPAKA_LIB_TARGETS "")
set(LEV_ALPAKA_BUILT_APIS "")
set(ALPAKA_API_LIST Host Cuda Hip OneApi)
foreach(api IN LISTS ALPAKA_API_LIST)
    string(TOLOWER "${api}" api_lower)
    if(TARGET alpaka::${api_lower})
        set(lib_target "levenshtein_alpaka_${api_lower}")
        add_library(${lib_target} SHARED levenshtein.cpp)
        target_include_directories(${lib_target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
        target_compile_definitions(${lib_target} PRIVATE ALPAKA_USE_API=${api})
        target_link_libraries(${lib_target} PRIVATE alpaka::${api_lower})
        target_compile_options(${lib_target} PRIVATE $<$<COMPILE_LANG_AND_ID:CXX,GNU,Clang>:-march=native>)
        alpaka_finalize(${lib_target})
        set_target_properties(${lib_target} PROPERTIES
            LINKER_LANGUAGE CXX
            PREFIX "lib"
            WINDOWS_EXPORT_ALL_SYMBOLS ON)
        list(APPEND LEV_ALPAKA_LIB_TARGETS "${lib_target}")
        list(APPEND LEV_ALPAKA_BUILT_APIS "${api_lower}")
    endif()
endforeach()
if(NOT LEV_ALPAKA_LIB_TARGETS)
    message(FATAL_ERROR "No Alpaka API target is available")
endif()
string(REPLACE ";" "," LEV_ALPAKA_BUILT_APIS "${LEV_ALPAKA_BUILT_APIS}")

add_library(levenshtein_dispatch STATIC dispatcher.cpp)
target_compile_features(levenshtein_dispatch PUBLIC cxx_std_20)
target_include_directories(levenshtein_dispatch PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(levenshtein_dispatch PRIVATE LEV_ALPAKA_BUILT_APIS="${LEV_ALPAKA_BUILT_APIS}")
target_link_libraries(levenshtein_dispatch PUBLIC ${CMAKE_DL_LIBS})

add_executable(validate validate.cpp)
target_compile_features(validate PRIVATE cxx_std_20)
target_link_libraries(validate PRIVATE levenshtein_dispatch)
if(LEV_ALPAKA_LIB_TARGETS)
    add_dependencies(validate ${LEV_ALPAKA_LIB_TARGETS})
endif()
enable_testing()
add_test(NAME validate COMMAND validate "${CMAKE_CURRENT_SOURCE_DIR}/../levenshtein-words.txt")

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/run_main.cpp"
    AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../c/run.c"
    AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../lib/c/benchmark.c")
    add_library(levenshtein_c_driver OBJECT "${CMAKE_CURRENT_SOURCE_DIR}/../c/run.c")
    target_include_directories(levenshtein_c_driver PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/../c"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../lib/c")
    target_compile_definitions(levenshtein_c_driver PRIVATE main=levenshtein_c_main)

    add_library(levenshtein_benchmark_c OBJECT "${CMAKE_CURRENT_SOURCE_DIR}/../../lib/c/benchmark.c")
    target_include_directories(levenshtein_benchmark_c PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../lib/c")

    add_executable(run
        "${CMAKE_CURRENT_SOURCE_DIR}/run_main.cpp"
        $<TARGET_OBJECTS:levenshtein_c_driver>
        $<TARGET_OBJECTS:levenshtein_benchmark_c>)
    target_compile_features(run PRIVATE cxx_std_20)
    if(MSVC)
        target_link_libraries(run PRIVATE levenshtein_dispatch)
    else()
        target_link_libraries(run PRIVATE levenshtein_dispatch m)
    endif()
    if(LEV_ALPAKA_LIB_TARGETS)
        add_dependencies(run ${LEV_ALPAKA_LIB_TARGETS})
    endif()
endif()

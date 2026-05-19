cmake_minimum_required(VERSION 3.20)

project(sat_circuit_optimizer LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(THESIS_ENABLE_VALIDATE "Enable SAT equivalence validation" ON)

set(MOCKTURTLE_ROOT "" CACHE PATH "Path to a mockturtle checkout")
if(NOT MOCKTURTLE_ROOT)
  foreach(candidate
      "${CMAKE_CURRENT_LIST_DIR}/deps/mockturtle"
      "${CMAKE_CURRENT_LIST_DIR}/../mockturtle"
      "${CMAKE_CURRENT_LIST_DIR}/../cirbo/third_party/mockturtle")
    if(EXISTS "${candidate}/CMakeLists.txt")
      set(MOCKTURTLE_ROOT "${candidate}")
      break()
    endif()
  endforeach()
endif()
if(NOT MOCKTURTLE_ROOT OR NOT EXISTS "${MOCKTURTLE_ROOT}/CMakeLists.txt")
  message(FATAL_ERROR
      "mockturtle was not found. Run scripts/setup_deps.sh or pass -DMOCKTURTLE_ROOT=/path/to/mockturtle")
endif()

set(KISSAT_ROOT "" CACHE PATH "Path to a Kissat checkout")
if(NOT KISSAT_ROOT)
  foreach(candidate
      "${CMAKE_CURRENT_LIST_DIR}/deps/kissat"
      "${CMAKE_CURRENT_LIST_DIR}/../kissat")
    if(EXISTS "${candidate}/src/kissat.h")
      set(KISSAT_ROOT "${candidate}")
      break()
    endif()
  endforeach()
endif()
if(NOT KISSAT_ROOT OR NOT EXISTS "${KISSAT_ROOT}/src/kissat.h")
  message(FATAL_ERROR
      "Kissat was not found. Run scripts/setup_deps.sh or pass -DKISSAT_ROOT=/path/to/kissat")
endif()

set(KISSAT_LIBRARY "${KISSAT_ROOT}/build/libkissat.a" CACHE FILEPATH "Path to libkissat.a")
if(NOT EXISTS "${KISSAT_LIBRARY}")
  message(FATAL_ERROR
      "libkissat.a was not found at ${KISSAT_LIBRARY}. Build Kissat first, e.g. scripts/setup_deps.sh")
endif()

set(MOCKTURTLE_EXAMPLES OFF CACHE BOOL "Build mockturtle examples" FORCE)
set(MOCKTURTLE_TEST OFF CACHE BOOL "Build mockturtle tests" FORCE)
add_subdirectory("${MOCKTURTLE_ROOT}" third_party_mockturtle)

add_library(kissat STATIC IMPORTED GLOBAL)
set_target_properties(kissat PROPERTIES
  IMPORTED_LOCATION "${KISSAT_LIBRARY}"
  INTERFACE_INCLUDE_DIRECTORIES "${KISSAT_ROOT}/src"
)

add_library(thesis_opt_lib
  src/bench_io.cpp
  src/cli_args.cpp
  src/cut_enum.cpp
  src/equiv.cpp
  src/grouped_synth_kissat.cpp
  src/normalize.cpp
  src/optimizer.cpp
  src/sat_kissat.cpp
  src/stats.cpp
  src/smallsynth_kissat.cpp
  src/window_catalog.cpp
  src/window_replace.cpp
)

target_include_directories(thesis_opt_lib PUBLIC include)
target_link_libraries(thesis_opt_lib PUBLIC mockturtle lorina kitty kissat)

if(THESIS_ENABLE_VALIDATE)
  target_compile_definitions(thesis_opt_lib PUBLIC THESIS_ENABLE_VALIDATE=1)
endif()

add_executable(thesis_opt src/main.cpp)
target_link_libraries(thesis_opt PRIVATE thesis_opt_lib)

add_executable(thesis_stats src/stats_main.cpp)
target_link_libraries(thesis_stats PRIVATE thesis_opt_lib)

add_executable(thesis_windows src/windows_main.cpp)
target_link_libraries(thesis_windows PRIVATE thesis_opt_lib)

add_executable(thesis_grouped_probe src/grouped_probe_main.cpp)
target_link_libraries(thesis_grouped_probe PRIVATE thesis_opt_lib)

add_executable(thesis_grouped_scan src/grouped_scan_main.cpp)
target_link_libraries(thesis_grouped_scan PRIVATE thesis_opt_lib)

add_executable(thesis_tt_synth src/tt_synth_main.cpp)
target_link_libraries(thesis_tt_synth PRIVATE thesis_opt_lib)

add_executable(thesis_tt_synth_legacy src/tt_synth_legacy_main.cpp)
target_link_libraries(thesis_tt_synth_legacy PRIVATE kissat)

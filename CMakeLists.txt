cmake_minimum_required(VERSION 3.20)
project(rithereal VERSION 0.0.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

option(RITH_WERROR "Treat warnings as errors" OFF)
option(RITH_SANITIZE "Build with address and undefined-behaviour sanitizers" OFF)
# Plugins (docs/plugins.md) share rith's code at run time, so the libraries are
# shared: one copy of every registry for rith and its plugins.
option(RITH_PLUGINS "Build rith_core and rith_cli as shared libraries so plugins can be loaded" ON)
if(RITH_PLUGINS)
  set(RITH_LIB_KIND SHARED)
  set(CMAKE_WINDOWS_EXPORT_ALL_SYMBOLS ON)
else()
  set(RITH_LIB_KIND STATIC)
endif()

add_library(rith_core ${RITH_LIB_KIND}
  src/netlist.cpp
  src/sim.cpp
  src/bench.cpp
  src/verilog.cpp
  src/design.cpp
  src/scan.cpp
  src/scan_out.cpp
  src/tpi.cpp
  src/file_io.cpp
  src/liberty.cpp
  src/fault.cpp
  src/testability.cpp
  src/atpg.cpp
  src/sat.cpp
  src/chains.cpp
  src/stil.cpp
  src/testbench.cpp
  src/sdc.cpp)
target_include_directories(rith_core PUBLIC include)
find_package(Threads REQUIRED)
target_link_libraries(rith_core PUBLIC Threads::Threads)
if(MSVC)
  target_compile_options(rith_core PRIVATE /W4)
else()
  target_compile_options(rith_core PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
  if(RITH_PLUGINS AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    # Calls inside the library stay direct (no interposition), as in a static build.
    target_compile_options(rith_core PRIVATE -fno-semantic-interposition)
  endif()
  if(RITH_WERROR)
    target_compile_options(rith_core PRIVATE -Werror)
  endif()
  if(RITH_SANITIZE)
    target_compile_options(rith_core PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(rith_core PUBLIC -fsanitize=address,undefined)
  endif()
endif()

# The command line as a library (commands, scripts, `rith run`), so tests can drive it.
add_library(rith_cli ${RITH_LIB_KIND}
  src/cli/args.cpp
  src/cli/json.cpp
  src/cli/session.cpp
  src/cli/script.cpp
  src/cli/commands.cpp
  src/cli/flow.cpp
  src/cli/workspace.cpp
  src/cli/plugin.cpp)
target_link_libraries(rith_cli PUBLIC rith_core PRIVATE ${CMAKE_DL_LIBS})
target_compile_definitions(rith_cli PRIVATE RITH_VERSION="${PROJECT_VERSION}")
if(MSVC)
  target_compile_options(rith_cli PRIVATE /W4)
else()
  target_compile_options(rith_cli PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
  if(RITH_WERROR)
    target_compile_options(rith_cli PRIVATE -Werror)
  endif()
endif()

add_executable(rith tools/rith_main.cpp)
target_link_libraries(rith PRIVATE rith_cli)

# A plugin: a shared library linked against rith_cli (docs/plugins.md).
function(rith_add_plugin name)
  add_library(${name} MODULE ${ARGN})
  target_link_libraries(${name} PRIVATE rith_cli)
  set_target_properties(${name} PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden
                                           LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins")
  if(NOT MSVC)
    target_compile_options(${name} PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
    if(RITH_WERROR)
      target_compile_options(${name} PRIVATE -Werror)
    endif()
  endif()
endfunction()
if(RITH_PLUGINS)
  rith_add_plugin(rith_example_plugin plugins/example/example_plugin.cpp)
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(rith_tests tests/test_main.cpp)
  target_link_libraries(rith_tests PRIVATE rith_cli)
  target_compile_definitions(rith_tests PRIVATE RITH_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
  if(RITH_PLUGINS)
    add_dependencies(rith_tests rith_example_plugin)
    target_compile_definitions(rith_tests PRIVATE
      RITH_EXAMPLE_PLUGIN="$<TARGET_FILE:rith_example_plugin>")
  endif()
  add_test(NAME rith_tests COMMAND rith_tests)
endif()

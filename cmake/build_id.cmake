# Run at every build (target ds2coop_build_id): writes OUT (build_id.hpp) with the commit and a hash of every source
# file, so two builds of different code never show the same build id, committed or not. The file is rewritten only
# when its text changes, so an unchanged tree recompiles nothing.
execute_process(COMMAND git rev-parse --short=7 HEAD WORKING_DIRECTORY ${SRC_DIR}
                OUTPUT_VARIABLE git OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(NOT git)
  set(git "nogit")
endif()
file(GLOB_RECURSE files RELATIVE ${SRC_DIR} ${SRC_DIR}/src/*.cpp ${SRC_DIR}/src/*.hpp ${SRC_DIR}/src/*.in
     ${SRC_DIR}/CMakeLists.txt)
list(SORT files)
set(all "")
foreach(f IN LISTS files)
  file(READ ${SRC_DIR}/${f} text)
  string(REPLACE "\r\n" "\n" text "${text}")  # the same id whatever the checkout's line endings
  string(SHA256 h "${text}")
  string(APPEND all "${f}:${h}\n")
endforeach()
string(SHA256 sum "${all}")
string(SUBSTRING ${sum} 0 8 sum)
set(text "#pragma once\n// Generated at every build by cmake/build_id.cmake.\n#define DS2COOP_GIT \"${git}\"\n#define DS2COOP_SOURCE_HASH \"${sum}\"\n")
if(EXISTS ${OUT})
  file(READ ${OUT} old)
endif()
if(NOT old STREQUAL text)
  file(WRITE ${OUT} "${text}")
  message(STATUS "build id: ${git}.${sum}")
endif()

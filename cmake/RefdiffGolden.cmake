# Runs `refdiff <MODE> <ARGS...>` and compares its output with GOLDEN.
# A build flavor whose tables are not the release's (the AMD flavor, cmake/RustGpu.cmake) sets
# LARP_GOLDEN_FLAVOR for the tests it changes: <name>.<flavor>.txt beside GOLDEN is compared instead.
if(NOT "$ENV{LARP_GOLDEN_FLAVOR}" STREQUAL "")
  string(REGEX REPLACE "\.txt$" ".$ENV{LARP_GOLDEN_FLAVOR}.txt" flavored "${GOLDEN}")
  if(NOT EXISTS "${flavored}")
    message(FATAL_ERROR "refdiff ${MODE}: no ${flavored} for the ${LARP_GOLDEN_FLAVOR} flavor")
  endif()
  set(GOLDEN "${flavored}")
endif()
separate_arguments(args UNIX_COMMAND "${ARGS}")
execute_process(COMMAND "${REFDIFF}" ${MODE} ${args} OUTPUT_FILE "${OUT}" RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "refdiff ${MODE} exited ${rc}")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files --ignore-eol "${OUT}" "${GOLDEN}" RESULT_VARIABLE same)
if(NOT same EQUAL 0)
  message(FATAL_ERROR "refdiff ${MODE} output differs from ${GOLDEN}")
endif()

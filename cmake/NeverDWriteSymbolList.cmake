# Writes the functions and the data that a static library defines, and the
# patterns in EXTRA, as a linker's list of symbols:
# cmake -DNM=... -DLIBRARY=... -DEXTRA=... -DOUTPUT=... -P this file.
# The names of its classes' tables (_ZTV, _ZTI, _ZTS, _ZTT) are left out.

execute_process(
  COMMAND "${NM}" -g -P --defined-only "${LIBRARY}"
  OUTPUT_VARIABLE _output
  ERROR_VARIABLE _errors
  RESULT_VARIABLE _result)
if(NOT _result EQUAL 0)
  message(FATAL_ERROR "${NM} could not list ${LIBRARY}: ${_errors}")
endif()

# One line for each symbol: its name, its type, its value and its size.
string(REGEX MATCHALL "[^ \n]+ [A-Za-z] " _symbols "${_output}")
list(TRANSFORM _symbols REPLACE " [A-Za-z] $" "")
list(FILTER _symbols EXCLUDE REGEX "^_ZT[VIST]")
if(NOT _symbols)
  message(FATAL_ERROR "${LIBRARY} defines no symbol")
endif()
list(APPEND _symbols ${EXTRA})
list(REMOVE_DUPLICATES _symbols)
list(SORT _symbols)
list(JOIN _symbols ";\n  " _symbols)
file(WRITE "${OUTPUT}" "{\n  ${_symbols};\n};\n")

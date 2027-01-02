# Write the bytes of INPUT to OUTPUT as a C array initializer. A caller
# that has checked compiler support may request a single #embed directive.
#
#   cmake -DINPUT=<file> -DOUTPUT=<file.inc> [-DUSE_EMBED=ON] -P NeverDEmbedBytes.cmake
if(USE_EMBED)
  # Keep the generated header sensitive to changes in the resource even
  # for compiler caches that only track ordinary includes.
  # The generated include uses a preprocessor extension in C++20. Keep
  # diagnostics in the including C++ source at their usual level.
  file(SHA256 "${INPUT}" _digest)
  file(WRITE "${OUTPUT}" "// SHA256 ${_digest}
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC system_header
#endif
#embed \"${INPUT}\"
")
  return()
endif()

# Eight bytes per line (CMake regular expressions have no counted repetition).
file(READ "${INPUT}" _hex HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _bytes "${_hex}")
string(REGEX REPLACE "((0x[0-9a-f][0-9a-f],)(0x[0-9a-f][0-9a-f],)(0x[0-9a-f][0-9a-f],)(0x[0-9a-f][0-9a-f],)(0x[0-9a-f][0-9a-f],)(0x[0-9a-f][0-9a-f],)(0x[0-9a-f][0-9a-f],)(0x[0-9a-f][0-9a-f],))" "\\1\n" _bytes "${_bytes}")
file(WRITE "${OUTPUT}" "${_bytes}\n")

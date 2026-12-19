# Short commands live beside the programs. Do not change users' shell profiles
# or replace the canonical names used for subprocess and plugin discovery.
include_guard(GLOBAL)
option(NEVERD_COMMAND_ALIASES "Provide short commands in bin" ON)

function(_neverd_windows_alias program shortcut)
  # A .cmd launcher needs no symlink privileges, even in an extracted ZIP.
  file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/aliases/${shortcut}.cmd"
    CONTENT "@\"%~dp0@program@.exe\" %*\n" @ONLY NEWLINE_STYLE CRLF)
endfunction()

function(neverd_build_alias program shortcut)
  if(NOT NEVERD_COMMAND_ALIASES)
    return()
  endif()
  if(WIN32)
    _neverd_windows_alias("${program}" "${shortcut}")
    add_custom_command(TARGET ${program} POST_BUILD
      COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${CMAKE_CURRENT_BINARY_DIR}/aliases/${shortcut}.cmd" "$<TARGET_FILE_DIR:${program}>"
      VERBATIM)
  elseif(UNIX)
    get_target_property(bundle ${program} MACOSX_BUNDLE)
    if(APPLE AND bundle)
      set(bin "$<TARGET_BUNDLE_DIR:${program}>/..")
      set(entry "$<TARGET_BUNDLE_DIR_NAME:${program}>/Contents/MacOS/$<TARGET_FILE_NAME:${program}>")
    else()
      set(bin "$<TARGET_FILE_DIR:${program}>")
      set(entry "$<TARGET_FILE_NAME:${program}>")
    endif()
    add_custom_command(TARGET ${program} POST_BUILD
      COMMAND "${CMAKE_COMMAND}" -E create_symlink "${entry}" "${bin}/${shortcut}"
      VERBATIM)
  endif()
endfunction()

function(neverd_install_alias program shortcut)
  if(NOT NEVERD_COMMAND_ALIASES)
    return()
  endif()
  set(dir "${CMAKE_CURRENT_BINARY_DIR}/aliases")
  if(WIN32)
    _neverd_windows_alias("${program}" "${shortcut}")
    install(PROGRAMS "${dir}/${shortcut}.cmd" DESTINATION bin)
  elseif(UNIX)
    # Stage a relative link so install, DESTDIR and CPack all use the same layout.
    file(MAKE_DIRECTORY "${dir}")
    file(CREATE_LINK "${program}" "${dir}/${shortcut}" SYMBOLIC)
    install(PROGRAMS "${dir}/${shortcut}" DESTINATION bin)
  endif()
endfunction()

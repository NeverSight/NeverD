get_filename_component(bin "${bundle}" DIRECTORY)
get_filename_component(name "${bundle}" NAME_WE)
# Older workbench builds put a sibling symlink next to the Finder application.
if(IS_SYMLINK "${bin}/${name}")
  file(READ_SYMLINK "${bin}/${name}" destination)
  if(destination STREQUAL "${name}.app/Contents/MacOS/${name}")
    file(REMOVE "${bin}/${name}")
  endif()
endif()
# Finder invalidates its cached icon when the outer directory changes.
file(TOUCH_NOCREATE "${bundle}")

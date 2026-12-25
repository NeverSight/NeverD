# Shared by copy_sigs, desktop installs and the standalone macOS packager.
# Install only runtime data and provenance, not the submodule's checkout,
# generators, reports or test corpus. Feature packs reference sibling files.
# macOS release bundles omit this tree unless signature_bundle_macos is set;
# the signed app then finds a downloaded copy in Application Support.
cmake_minimum_required(VERSION 3.24)
if(NOT DEFINED signature_source)
  set(signature_source "${CMAKE_CURRENT_LIST_DIR}/../signatures")
endif()
if(DEFINED signature_bundle AND NOT signature_bundle_macos)
  message(STATUS "Skipping bundled signatures in ${signature_bundle}")
  return()
endif()
if(NOT EXISTS "${signature_source}/features/rules" OR
   NOT EXISTS "${signature_source}/README.md")
  if(signature_optional)
    message(STATUS "No bundled signatures: git submodule update --init signatures")
    return()
  endif()
  message(FATAL_ERROR "Missing signature packs: git submodule update --init signatures")
endif()

if(DEFINED signature_bundle)
  set(signature_destination "${signature_bundle}/Contents/Resources/signature")
elseif(NOT DEFINED signature_destination)
  set(signature_destination "${CMAKE_INSTALL_PREFIX}/bin/signature")
endif()
file(INSTALL DESTINATION "${signature_destination}" TYPE DIRECTORY MESSAGE_LAZY
  FILES "${signature_source}/elf" "${signature_source}/macho"
        "${signature_source}/pe" "${signature_source}/features"
        "${signature_source}/linux-kernel"
  PATTERN ".git*" EXCLUDE PATTERN "__pycache__" EXCLUDE)
file(INSTALL DESTINATION "${signature_destination}" TYPE FILE MESSAGE_LAZY
  FILES "${signature_source}/README.md")
if(DEFINED signature_bundle)
  # codesign treats regular files in MacOS as executable code.
  file(CREATE_LINK "../Resources/signature"
    "$ENV{DESTDIR}${signature_bundle}/Contents/MacOS/signature" SYMBOLIC)
endif()

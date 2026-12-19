# CMake names a build bundle after its executable. Install the same executable
# and resources under the product name before Qt deploys and signs the bundle.
include("${CMAKE_CURRENT_LIST_DIR}/NeverDCommandAliases.cmake")
function(neverd_install_mac_product target product shortcut)
  set(contents "${product}.app/Contents")
  install(DIRECTORY "$<TARGET_BUNDLE_DIR:${target}>/" DESTINATION "${product}.app"
    USE_SOURCE_PERMISSIONS REGEX "/MacOS/${target}$" EXCLUDE
    REGEX "/Resources/qt[.]conf$" EXCLUDE REGEX "/MacOS/(neverd-worker|licenses|signature)$" EXCLUDE)
  install(PROGRAMS "$<TARGET_FILE:${target}>" DESTINATION "${contents}/MacOS" RENAME "${product}")
  if(NEVERD_COMMAND_ALIASES)
    set(script "${CMAKE_CURRENT_BINARY_DIR}/aliases/install/${shortcut}")
    neverd_mac_launcher("${script}" "../${contents}/MacOS/${product}")
    install(PROGRAMS "${script}" DESTINATION bin)
  endif()
  # Use the installed bundle's private Qt runtime, independently of the build kit.
  install(FILES "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../tools/neverd-gui/resources/macos-qt.conf"
    DESTINATION "${contents}/Resources" RENAME qt.conf)
  install(CODE "
    set(plist \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${contents}/Info.plist\")
    file(CHMOD \"\${plist}\" PERMISSIONS OWNER_READ OWNER_WRITE GROUP_READ WORLD_READ)
    execute_process(COMMAND /usr/bin/plutil -replace CFBundleExecutable -string \"${product}\" \"\${plist}\" COMMAND_ERROR_IS_FATAL ANY)
    execute_process(COMMAND /usr/bin/plutil -replace CFBundleName -string \"${product}\" \"\${plist}\" COMMAND_ERROR_IS_FATAL ANY)
  ")
endfunction()

# Each batch contains several independently bounded guests. Give the whole
# test time to finish while preserving each guest limit.
foreach(_neverd_driver_test IN LISTS NeverDNativeDriverTests_TESTS)
  string(FIND "${_neverd_driver_test}" "  # GetParam() = "
    _neverd_driver_annotation)
  if(_neverd_driver_annotation EQUAL -1)
    set(_neverd_driver_identity "${_neverd_driver_test}")
  else()
    string(SUBSTRING "${_neverd_driver_test}" 0
      ${_neverd_driver_annotation} _neverd_driver_identity)
  endif()
  foreach(_neverd_driver_variant
      LegacyPreferred LegacyRebased CheckedPreferred CheckedRebased)
    if(_neverd_driver_identity STREQUAL
        "Backends/KernelFileObjectExecution.OriginalBufferedNativeFileTransfers/whp${_neverd_driver_variant}")
      # Eighteen guests, each with the unchanged five-second driver bound.
      set_tests_properties("${_neverd_driver_test}" PROPERTIES TIMEOUT 120)
    elseif(_neverd_driver_identity STREQUAL
        "Backends/KernelIntegerFormattingExecution.OriginalImportsAndLookupPreserveAllValueBits/whp${_neverd_driver_variant}")
      # Four guests, each with the fixture's unchanged thirty-second bound.
      set_tests_properties("${_neverd_driver_test}" PROPERTIES TIMEOUT 150)
    elseif(_neverd_driver_identity STREQUAL
        "Backends/KernelIntegerFormattingExecution.GenuineWdkCallsPreserveAllValueBits/kvm${_neverd_driver_variant}")
      # Two WDK builds each run four guests with a 30-second limit. Allow
      # another 30 seconds for setup and teardown, as for the WHP batches.
      set_tests_properties("${_neverd_driver_test}" PROPERTIES TIMEOUT 270)
    endif()
  endforeach()
endforeach()
unset(_neverd_driver_test)
unset(_neverd_driver_annotation)
unset(_neverd_driver_identity)
unset(_neverd_driver_variant)

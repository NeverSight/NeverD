if(NOT NEVERD_TEST_CLANG_EXECUTABLE OR NOT NEVERD_PROCESS_LLD)
  message(STATUS "Android native fixtures unavailable: Clang and ld.lld required")
  return()
endif()
set(_android_fixture_dir "${CMAKE_CURRENT_BINARY_DIR}/android-fixtures")
file(MAKE_DIRECTORY "${_android_fixture_dir}")
set(_android_object "${_android_fixture_dir}/native.o")
add_custom_command(OUTPUT "${_android_object}"
  COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" --target=aarch64-linux-android28
    -std=c11 -ffreestanding -fno-builtin -fPIC -fstack-protector-all
    -fno-vectorize -fno-slp-vectorize -fno-unwind-tables
    -fno-asynchronous-unwind-tables -O1 -c
    "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/android_native.c" -o "${_android_object}"
  DEPENDS fixtures/android_native.c VERBATIM)
set(_android_output_object "${_android_fixture_dir}/output.o")
add_custom_command(OUTPUT "${_android_output_object}"
  COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" --target=aarch64-linux-android28
    -std=c11 -ffreestanding -fno-builtin -fPIC -fstack-protector-all
    -fno-vectorize -fno-slp-vectorize -fno-unwind-tables
    -fno-asynchronous-unwind-tables -O1 -c
    "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/android_output.c" -o "${_android_output_object}"
  DEPENDS fixtures/android_output.c fixtures/LinuxOutputCases.def VERBATIM)
set(_android_outputs)
foreach(_packing none android relr)
  set(_android_file "${_android_fixture_dir}/${_packing}.so")
  add_custom_command(OUTPUT "${_android_file}"
    COMMAND "${NEVERD_PROCESS_LLD}" -shared -z max-page-size=4096
      --build-id=none --hash-style=gnu "--pack-dyn-relocs=${_packing}"
      "${_android_object}" "${_android_output_object}" -o "${_android_file}"
    DEPENDS "${_android_object}" "${_android_output_object}" VERBATIM)
  list(APPEND _android_outputs "${_android_file}")
endforeach()
foreach(_optimization O0 O2)
  set(_once_object "${_android_fixture_dir}/once-${_optimization}.o")
  add_custom_command(OUTPUT "${_once_object}"
    COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" --target=aarch64-linux-android28
      -std=c11 -ffreestanding -fno-builtin -fPIC -fstack-protector-all
      -fno-vectorize -fno-slp-vectorize -fno-unwind-tables
      -fno-asynchronous-unwind-tables "-${_optimization}" -c
      "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/android_once.c" -o "${_once_object}"
    DEPENDS fixtures/android_once.c VERBATIM)
  foreach(_packing none android relr)
    set(_once_file "${_android_fixture_dir}/once-${_optimization}-${_packing}.so")
    add_custom_command(OUTPUT "${_once_file}"
      COMMAND "${NEVERD_PROCESS_LLD}" -shared -z max-page-size=4096
        --build-id=none --hash-style=gnu "--pack-dyn-relocs=${_packing}"
        "${_once_object}" -o "${_once_file}"
      DEPENDS "${_once_object}" VERBATIM)
    list(APPEND _android_outputs "${_once_file}")
  endforeach()
endforeach()
foreach(_optimization O0 O2)
  set(_token_object "${_android_fixture_dir}/token-${_optimization}.o")
  add_custom_command(OUTPUT "${_token_object}"
    COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" --target=aarch64-linux-android28
      -std=c11 -ffreestanding -fno-builtin -fPIC -fstack-protector-all
      -fno-vectorize -fno-slp-vectorize -fno-unwind-tables
      -fno-asynchronous-unwind-tables "-${_optimization}" -c
      "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/android_token.c" -o "${_token_object}"
    DEPENDS fixtures/android_token.c VERBATIM)
  foreach(_packing none android relr)
    set(_token_file "${_android_fixture_dir}/token-${_optimization}-${_packing}.so")
    add_custom_command(OUTPUT "${_token_file}"
      COMMAND "${NEVERD_PROCESS_LLD}" -shared -z max-page-size=4096
        --build-id=none --hash-style=gnu "--pack-dyn-relocs=${_packing}"
        "${_token_object}" -o "${_token_file}"
      DEPENDS "${_token_object}" VERBATIM)
    list(APPEND _android_outputs "${_token_file}")
  endforeach()
endforeach()
foreach(_optimization O0 O2)
  set(_android_mutex_object "${_android_fixture_dir}/mutex-${_optimization}.o")
  add_custom_command(OUTPUT "${_android_mutex_object}"
    COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" --target=aarch64-linux-android28
      -std=c11 -ffreestanding -fno-builtin -fPIC -fstack-protector-all
      -fno-vectorize -fno-slp-vectorize -fno-unwind-tables
      -fno-asynchronous-unwind-tables "-${_optimization}" -c
      "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/android_mutex.c"
      -o "${_android_mutex_object}"
    DEPENDS fixtures/android_mutex.c VERBATIM)
  foreach(_packing none android relr)
    set(_android_mutex_file "${_android_fixture_dir}/mutex-${_optimization}-${_packing}.so")
    add_custom_command(OUTPUT "${_android_mutex_file}"
      COMMAND "${NEVERD_PROCESS_LLD}" -shared -z max-page-size=4096
        --build-id=none --hash-style=gnu "--pack-dyn-relocs=${_packing}"
        "${_android_mutex_object}" -o "${_android_mutex_file}"
      DEPENDS "${_android_mutex_object}" VERBATIM)
    list(APPEND _android_outputs "${_android_mutex_file}")
  endforeach()
endforeach()
foreach(_optimization O0 O2)
  set(_android_syscall_object "${_android_fixture_dir}/syscall-${_optimization}.o")
  add_custom_command(OUTPUT "${_android_syscall_object}"
    COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" --target=aarch64-linux-android28
      -std=c11 -ffreestanding -fno-builtin -fPIC -fstack-protector-all
      -fno-vectorize -fno-slp-vectorize -fno-unwind-tables
      -fno-asynchronous-unwind-tables "-${_optimization}" -c
      "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/android_syscall.c"
      -o "${_android_syscall_object}"
    DEPENDS fixtures/android_syscall.c VERBATIM)
  foreach(_packing none android relr)
    set(_android_syscall_file "${_android_fixture_dir}/syscall-${_optimization}-${_packing}.so")
    add_custom_command(OUTPUT "${_android_syscall_file}"
      COMMAND "${NEVERD_PROCESS_LLD}" -shared -z max-page-size=4096
        --build-id=none --hash-style=gnu "--pack-dyn-relocs=${_packing}"
        "${_android_syscall_object}" -o "${_android_syscall_file}"
      DEPENDS "${_android_syscall_object}" VERBATIM)
    list(APPEND _android_outputs "${_android_syscall_file}")
  endforeach()
endforeach()
function(neverd_android_service_fixture _file_source _file_kind _optimization _target)
  set(_page_flags -z max-page-size=4096)
  if(_file_source MATCHES "^linux_(files|pages|remap|system|rseq|task|xattrs|positioned|truncate)[.]c$" AND _target STREQUAL "aarch64")
    set(_page_flags -z max-page-size=65536 -z common-page-size=65536)
  endif()
  set(_service_object "${_android_fixture_dir}/${_file_kind}-${_optimization}.o")
  set(_service_dependencies "fixtures/${_file_source}")
  if(_file_source STREQUAL "android_errors_dynamic.c")
    list(APPEND _service_dependencies fixtures/android_errors.c)
  elseif(_file_source STREQUAL "android_futex.c")
    list(APPEND _service_dependencies fixtures/linux_futex.h fixtures/linux_syscall.h)
  elseif(_file_source MATCHES "^linux_(pages|remap|range|statx|system|rseq|task|xattrs|positioned|truncate)[.]c$")
    list(APPEND _service_dependencies fixtures/linux_syscall.h)
  endif()
  add_custom_command(OUTPUT "${_service_object}"
    COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" --target=${_target}-linux-android28
      -std=c11 -ffreestanding -fno-builtin -fPIC -fstack-protector-all
      -fno-vectorize -fno-slp-vectorize -fno-unwind-tables
      -fno-asynchronous-unwind-tables "-${_optimization}" -c
      "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/${_file_source}" -o "${_service_object}"
    DEPENDS ${_service_dependencies} VERBATIM)
  foreach(_packing none android relr)
    set(_service_file "${_android_fixture_dir}/${_file_kind}-${_optimization}-${_packing}.so")
    add_custom_command(OUTPUT "${_service_file}"
      COMMAND "${NEVERD_PROCESS_LLD}" -shared ${_page_flags}
        --build-id=none --hash-style=gnu "--pack-dyn-relocs=${_packing}"
        "${_service_object}" -o "${_service_file}"
      DEPENDS "${_service_object}" VERBATIM)
    list(APPEND _android_outputs "${_service_file}")
  endforeach()
  set(_android_outputs "${_android_outputs}" PARENT_SCOPE)
endfunction()
foreach(_optimization O0 O2)
  foreach(_file_source android_time.c linux_files.c android_search.c android_copy.c android_length.c
      android_signals.c android_snapshots.c android_allocation.c android_log.c linux_residency.c
      android_sleep.c linux_devices.c android_proc.c android_jni.c android_message_queue.c android_string_getbytes.c android_scan_text.c android_binder.c
      android_semaphore.c android_random.c android_network.c android_auxv.c android_environment.c
      android_errors.c android_errors_dynamic.c
      android_calendar.c android_dladdr.c android_fdset.c android_readiness.c android_receive.c android_stream_waits.c android_poll.c android_abi.c android_futex.c
      android_vectors.c android_identity.c linux_pages.c linux_remap.c linux_range.c linux_statx.c linux_system.c linux_rseq.c linux_task.c linux_xattrs.c linux_positioned.c linux_truncate.c)
    get_filename_component(_file_kind "${_file_source}" NAME_WE)
    string(REGEX REPLACE "^(android|linux)_" "" _file_kind "${_file_kind}")
    neverd_android_service_fixture("${_file_source}" "${_file_kind}" "${_optimization}" aarch64)
  endforeach()
  foreach(_kind poll abi futex vectors identity time binder)
    neverd_android_service_fixture("android_${_kind}.c" "${_kind}-X64" "${_optimization}" x86_64)
  endforeach()
  neverd_android_service_fixture("linux_devices.c" "devices-X64" "${_optimization}" x86_64)
  neverd_android_service_fixture("linux_pages.c" "pages-X64" "${_optimization}" x86_64)
  neverd_android_service_fixture("linux_remap.c" "remap-X64" "${_optimization}" x86_64)
  neverd_android_service_fixture("linux_range.c" "range-X64" "${_optimization}" x86_64)
  neverd_android_service_fixture("linux_statx.c" "statx-X64" "${_optimization}" x86_64)
  neverd_android_service_fixture("linux_system.c" "system-X64" "${_optimization}" x86_64)
  neverd_android_service_fixture("linux_rseq.c" "rseq-X64" "${_optimization}" x86_64)
  neverd_android_service_fixture("linux_task.c" "task-X64" "${_optimization}" x86_64)
  neverd_android_service_fixture("linux_xattrs.c" "xattrs-X64" "${_optimization}" x86_64)
  neverd_android_service_fixture("linux_positioned.c" "positioned-X64" "${_optimization}" x86_64)
  neverd_android_service_fixture("linux_files.c" "files-X64" "${_optimization}" x86_64)
  neverd_android_service_fixture("linux_truncate.c" "truncate-X64" "${_optimization}" x86_64)
endforeach()
foreach(_optimization O0 O2)
  foreach(_string_kind format scan)
    set(_string_object "${_android_fixture_dir}/${_string_kind}-${_optimization}.o")
    add_custom_command(OUTPUT "${_string_object}"
      COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" --target=aarch64-linux-android28
        -std=c11 -ffreestanding -fno-builtin -fPIC -fstack-protector-all
        -fno-vectorize -fno-slp-vectorize -fno-unwind-tables
        -fno-asynchronous-unwind-tables "-${_optimization}" -c
        "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/android_${_string_kind}.c" -o "${_string_object}"
      DEPENDS fixtures/android_${_string_kind}.c VERBATIM)
    foreach(_packing none android relr)
      set(_string_file "${_android_fixture_dir}/${_string_kind}-${_optimization}-${_packing}.so")
      add_custom_command(OUTPUT "${_string_file}"
        COMMAND "${NEVERD_PROCESS_LLD}" -shared -z max-page-size=4096
          --build-id=none --hash-style=gnu "--pack-dyn-relocs=${_packing}"
          "${_string_object}" -o "${_string_file}"
        DEPENDS "${_string_object}" VERBATIM)
      list(APPEND _android_outputs "${_string_file}")
    endforeach()
  endforeach()
endforeach()
foreach(_optimization O0 O2)
  set(_attribute_object "${_android_fixture_dir}/thread-attributes-${_optimization}.o")
  add_custom_command(OUTPUT "${_attribute_object}"
    COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" --target=aarch64-linux-android28
      -std=c11 -ffreestanding -fno-builtin -fPIC -fstack-protector-all
      -fno-vectorize -fno-slp-vectorize -fno-unwind-tables
      -fno-asynchronous-unwind-tables "-${_optimization}" -c
      "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/android_thread_attributes.c" -o "${_attribute_object}"
    DEPENDS fixtures/android_thread_attributes.c VERBATIM)
  foreach(_packing none android relr)
    set(_attribute_file "${_android_fixture_dir}/thread-attributes-${_optimization}-${_packing}.so")
    add_custom_command(OUTPUT "${_attribute_file}"
      COMMAND "${NEVERD_PROCESS_LLD}" -shared -z max-page-size=4096
        --build-id=none --hash-style=gnu "--pack-dyn-relocs=${_packing}"
        "${_attribute_object}" -o "${_attribute_file}"
      DEPENDS "${_attribute_object}" VERBATIM)
    list(APPEND _android_outputs "${_attribute_file}")
  endforeach()
endforeach()
foreach(_optimization O0 O2)
  set(_threads_object "${_android_fixture_dir}/threads-${_optimization}.o")
  add_custom_command(OUTPUT "${_threads_object}"
    COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" --target=aarch64-linux-android28
      -std=c11 -ffreestanding -fno-builtin -fPIC -fstack-protector-all
      -fno-vectorize -fno-slp-vectorize -fno-unwind-tables
      -fno-asynchronous-unwind-tables "-${_optimization}" -c
      "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/android_threads.c" -o "${_threads_object}"
    DEPENDS fixtures/android_threads.c VERBATIM)
  foreach(_packing none android relr)
    set(_threads_file "${_android_fixture_dir}/threads-${_optimization}-${_packing}.so")
    add_custom_command(OUTPUT "${_threads_file}"
      COMMAND "${NEVERD_PROCESS_LLD}" -shared -z max-page-size=4096
        --build-id=none --hash-style=gnu "--pack-dyn-relocs=${_packing}"
        "${_threads_object}" -o "${_threads_file}"
      DEPENDS "${_threads_object}" VERBATIM)
    list(APPEND _android_outputs "${_threads_file}")
  endforeach()
endforeach()
foreach(_optimization O0 O2)
  set(_finalizers_object "${_android_fixture_dir}/finalizers-${_optimization}.o")
  add_custom_command(OUTPUT "${_finalizers_object}"
    COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" --target=aarch64-linux-android28
      -std=c11 -ffreestanding -fno-builtin -fPIC -fstack-protector-all
      -fno-vectorize -fno-slp-vectorize -fno-unwind-tables
      -fno-asynchronous-unwind-tables "-${_optimization}" -c
      "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/android_finalizers.c" -o "${_finalizers_object}"
    DEPENDS fixtures/android_finalizers.c VERBATIM)
  foreach(_packing none android relr)
    set(_finalizers_file "${_android_fixture_dir}/finalizers-${_optimization}-${_packing}.so")
    add_custom_command(OUTPUT "${_finalizers_file}"
      COMMAND "${NEVERD_PROCESS_LLD}" -shared -z max-page-size=4096
        --build-id=none --hash-style=gnu "--pack-dyn-relocs=${_packing}"
        "${_finalizers_object}" -o "${_finalizers_file}"
      DEPENDS "${_finalizers_object}" VERBATIM)
    list(APPEND _android_outputs "${_finalizers_file}")
  endforeach()
endforeach()
foreach(_optimization O0 O2)
  set(_properties_object "${_android_fixture_dir}/properties-${_optimization}.o")
  add_custom_command(OUTPUT "${_properties_object}"
    COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" --target=aarch64-linux-android28
      -std=c11 -ffreestanding -fno-builtin -fPIC -fstack-protector-all
      -fno-vectorize -fno-slp-vectorize -fno-unwind-tables
      -fno-asynchronous-unwind-tables "-${_optimization}" -c
      "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/android_properties.c"
      -o "${_properties_object}"
    DEPENDS fixtures/android_properties.c VERBATIM)
  foreach(_packing none android relr)
    set(_properties_file "${_android_fixture_dir}/properties-${_optimization}-${_packing}.so")
    add_custom_command(OUTPUT "${_properties_file}"
      COMMAND "${NEVERD_PROCESS_LLD}" -shared -z max-page-size=4096
        --build-id=none --hash-style=gnu "--pack-dyn-relocs=${_packing}"
        "${_properties_object}" -o "${_properties_file}"
      DEPENDS "${_properties_object}" VERBATIM)
    list(APPEND _android_outputs "${_properties_file}")
  endforeach()
endforeach()
foreach(_optimization O0 O2)
  set(_stdio_object "${_android_fixture_dir}/stdio-${_optimization}.o")
  add_custom_command(OUTPUT "${_stdio_object}"
    COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" --target=aarch64-linux-android28
      -std=c11 -ffreestanding -fno-builtin -fPIC -fstack-protector-all
      -fno-vectorize -fno-slp-vectorize -fno-unwind-tables
      -fno-asynchronous-unwind-tables "-${_optimization}" -c
      "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/android_stdio.c"
      -o "${_stdio_object}"
    DEPENDS fixtures/android_stdio.c VERBATIM)
  foreach(_packing none android relr)
    set(_stdio_file "${_android_fixture_dir}/stdio-${_optimization}-${_packing}.so")
    add_custom_command(OUTPUT "${_stdio_file}"
      COMMAND "${NEVERD_PROCESS_LLD}" -shared -z max-page-size=4096
        --build-id=none --hash-style=gnu "--pack-dyn-relocs=${_packing}"
        "${_stdio_object}" -o "${_stdio_file}"
      DEPENDS "${_stdio_object}" VERBATIM)
    list(APPEND _android_outputs "${_stdio_file}")
  endforeach()
endforeach()
find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  set(_dex_outputs "${_android_fixture_dir}/registration.dex"
    "${_android_fixture_dir}/native-calls.dex"
    "${_android_fixture_dir}/java-resume.dex"
    "${_android_fixture_dir}/java-binder.dex"
    "${_android_fixture_dir}/java-binder-dispatch.dex")
  foreach(_case 17-0 2048-0 2048-1 2049-1 4096-0 4097-0)
    list(APPEND _dex_outputs "${_android_fixture_dir}/classes-${_case}.dex")
  endforeach()
  add_custom_command(OUTPUT ${_dex_outputs}
    COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/android_dex_classpath.py"
      "${_android_fixture_dir}"
    DEPENDS fixtures/android_dex_classpath.py fixtures/android_jni_registration_dex.py
      fixtures/android_jni_native_dex.py fixtures/android_jni_resume_dex.py
      "${CMAKE_SOURCE_DIR}/scripts/benchmark_mobile_inventory.py"
    VERBATIM)
  list(APPEND _android_outputs ${_dex_outputs})
  target_compile_definitions(NeverDAndroidNativeTests PRIVATE
    NEVERD_ANDROID_DEX_FIXTURE_DIR="${_android_fixture_dir}")
endif()
add_custom_target(NeverDAndroidFixtures DEPENDS ${_android_outputs})
add_dependencies(NeverDAndroidNativeTests NeverDAndroidFixtures)
target_compile_definitions(NeverDAndroidNativeTests PRIVATE
  NEVERD_ANDROID_FIXTURE_DIR="${_android_fixture_dir}")
if(TARGET NeverDProcessPublicTests)
  add_dependencies(NeverDProcessPublicTests NeverDAndroidFixtures)
  target_compile_definitions(NeverDProcessPublicTests PRIVATE
    NEVERD_ANDROID_FIXTURE_DIR="${_android_fixture_dir}")
endif()

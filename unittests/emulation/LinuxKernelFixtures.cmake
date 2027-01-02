if(NOT NEVERD_TEST_CLANG_EXECUTABLE OR NOT NEVERD_PROCESS_LLD)
  message(STATUS "Linux kernel execution fixtures require Clang and ld.lld")
  return()
endif()
set(_kernel_dir "${CMAKE_CURRENT_BINARY_DIR}/kernel-fixtures")
file(MAKE_DIRECTORY "${_kernel_dir}")
set(_kernel_outputs)
foreach(_arch X64 AArch64)
  if(_arch STREQUAL "X64")
    set(_target x86_64-unknown-linux-gnu)
    set(_model -mcmodel=kernel -mno-red-zone -mstack-alignment=8)
    set(_base 0xffffffff81000000)
  else()
    set(_target aarch64-unknown-linux-gnu)
    set(_model)
    set(_base 0xffffffc080000000)
  endif()
  set(_flags "--target=${_target}" -std=c11 -ffreestanding -fno-builtin
    -fno-stack-protector -fno-pic -fno-pie -fno-asynchronous-unwind-tables
    -fno-unwind-tables -fno-vectorize -fno-slp-vectorize ${_model})
  set(_shared_flags_${_arch} ${_flags})
  set(_linked_base_${_arch} ${_base})
  if(_arch STREQUAL "X64")
    foreach(_helper thunks static_call)
      set(_fixture "${_kernel_dir}/X64-${_helper}.ko")
      add_custom_command(OUTPUT "${_fixture}"
        COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" "--target=${_target}" -c
          "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/linux_kernel_${_helper}.S" -o "${_fixture}"
        DEPENDS "fixtures/linux_kernel_${_helper}.S" VERBATIM)
      list(APPEND _kernel_outputs "${_fixture}")
    endforeach()
    foreach(_form IMM LOAD DATA FAR)
      set(_fixture "${_kernel_dir}/X64-address-${_form}.ko")
      add_custom_command(OUTPUT "${_fixture}"
        COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" "--target=${_target}" -c
          "-DFORM_${_form}" "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/linux_kernel_address.S" -o "${_fixture}"
        DEPENDS fixtures/linux_kernel_address.S VERBATIM)
      list(APPEND _kernel_outputs "${_fixture}")
    endforeach()
  endif()
  set(_debug_module "${_kernel_dir}/${_arch}-dwarf.ko")
  add_custom_command(OUTPUT "${_debug_module}"
    COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" ${_flags} -O2 -gdwarf-4 -c
      "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/linux_kernel_module.c" -o "${_debug_module}"
    DEPENDS fixtures/linux_kernel_module.c VERBATIM)
  list(APPEND _kernel_outputs "${_debug_module}")
  foreach(_opt O0 O2)
    set(_output "${_kernel_dir}/${_arch}-${_opt}.ko")
    add_custom_command(OUTPUT "${_output}"
      COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" ${_flags} "-${_opt}" -c
        "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/linux_kernel_module.c" -o "${_output}"
      DEPENDS fixtures/linux_kernel_module.c VERBATIM)
    list(APPEND _kernel_outputs "${_output}")
    foreach(_helper binattr bitmap cache calendar character pci_config clocks resets runtime_pm completion cpuid data delay delayed_work device device_names dmi driver_files drivers firmware fwbuf fwasync genl gpio regulators supplies heapclass i2c ida imports irq irq_action irq_domain list memory modrequest module_params mutex netdevice netns netns_user notifier numbers of pernet platform port procnet protocol region regmap rhashtable rcu rwlock rwsem scan seq skb skb_alloc skb_queue smbus softirq spinlock strings sysfs textsearch thread time timers tokens trace uart urb usb_control user_buffer vmalloc wait wait_event x86_cpu)
      set(_fixture "${_kernel_dir}/${_arch}-${_helper}-${_opt}.ko")
      add_custom_command(OUTPUT "${_fixture}"
        COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" ${_flags} "-${_opt}" -c
          "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/linux_kernel_${_helper}.c" -o "${_fixture}"
        DEPENDS "fixtures/linux_kernel_${_helper}.c" VERBATIM)
      list(APPEND _kernel_outputs "${_fixture}")
    endforeach()
  endforeach()
  foreach(_reason CODE OFFSET)
    set(_fixture "${_kernel_dir}/${_arch}-imports-${_reason}.ko")
    add_custom_command(OUTPUT "${_fixture}"
      COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" ${_flags} -O2 -c "-DRELATIVE_${_reason}"
        "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/linux_kernel_imports.c" -o "${_fixture}"
      DEPENDS fixtures/linux_kernel_imports.c VERBATIM)
    list(APPEND _kernel_outputs "${_fixture}")
  endforeach()
  set(_parameters "${_kernel_dir}/${_arch}-parse.ko")
  add_custom_command(OUTPUT "${_parameters}"
    COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" ${_flags} -O2 -c
      "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/linux_kernel_parameters.c" -o "${_parameters}"
    DEPENDS fixtures/linux_kernel_parameters.c VERBATIM)
  list(APPEND _kernel_outputs "${_parameters}")
  foreach(_kind consumer mismatch bridge leaf)
    set(_output "${_kernel_dir}/${_arch}-${_kind}.ko")
    set(_version)
    if(_kind STREQUAL "mismatch")
      set(_version -DMISMATCH)
    elseif(_kind STREQUAL "bridge")
      set(_version -DBRIDGE)
    elseif(_kind STREQUAL "leaf")
      set(_version -DLEAF)
    endif()
    add_custom_command(OUTPUT "${_output}"
      COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" ${_flags} -O2 ${_version} -c
        "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/linux_kernel_consumer.c" -o "${_output}"
      DEPENDS fixtures/linux_kernel_consumer.c VERBATIM)
    list(APPEND _kernel_outputs "${_output}")
  endforeach()
  set(_output "${_kernel_dir}/${_arch}-linked")
  add_custom_command(OUTPUT "${_output}.elf" "${_output}.o"
    COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" ${_flags} -O2 -c
      "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/linux_kernel_linked.c" -o "${_output}.o"
    COMMAND "${NEVERD_PROCESS_LLD}" -static -z max-page-size=4096
      --build-id=none "--defsym=kernel_base=${_base}"
      -T "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/linux_kernel_linked.ld"
      "${_output}.o" -o "${_output}.elf"
    DEPENDS fixtures/linux_kernel_linked.c fixtures/linux_kernel_linked.ld
    VERBATIM)
  list(APPEND _kernel_outputs "${_output}.elf")
endforeach()
foreach(_arch X64 I386)
  if(_arch STREQUAL "X64")
    set(_target x86_64-unknown-linux-gnu)
    set(_base 0xffffffff81000000)
  else()
    set(_target i386-unknown-linux-gnu)
    set(_base 0xc1000000)
  endif()
  set(_output "${_kernel_dir}/${_arch}-return")
  add_custom_command(OUTPUT "${_output}.elf" "${_output}.o"
    COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" "--target=${_target}" -c
      "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/linux_kernel_return.S" -o "${_output}.o"
    COMMAND "${NEVERD_PROCESS_LLD}" -static -z max-page-size=4096
      --build-id=none "--defsym=kernel_base=${_base}"
      -T "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/linux_kernel_linked.ld"
      "${_output}.o" -o "${_output}.elf"
    DEPENDS fixtures/linux_kernel_return.S fixtures/linux_kernel_linked.ld
    VERBATIM)
  list(APPEND _kernel_outputs "${_output}.elf")
endforeach()
set(_flags_i386 --target=i386-unknown-linux-gnu
  -std=c11 -ffreestanding -fno-builtin -fno-stack-protector -fno-pic
  -fno-pie -fno-asynchronous-unwind-tables -fno-unwind-tables
  -msoft-float -mregparm=3 -mstack-alignment=4)
foreach(_opt O0 O2)
  set(_output "${_kernel_dir}/I386-linked-${_opt}")
  add_custom_command(OUTPUT "${_output}.elf" "${_output}.o"
    COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" ${_flags_i386} -${_opt} -c
      "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/linux_kernel_linked.c" -o "${_output}.o"
    COMMAND "${NEVERD_PROCESS_LLD}" -static -z max-page-size=4096
      --build-id=none --defsym=kernel_base=0xc1000000
      -T "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/linux_kernel_linked.ld"
      "${_output}.o" -o "${_output}.elf"
    DEPENDS fixtures/linux_kernel_linked.c fixtures/linux_kernel_linked.ld
    VERBATIM)
  list(APPEND _kernel_outputs "${_output}.elf")
endforeach()
foreach(_kind consumer mismatch services-O0 services-O2 heap-O0 heap-O2
    page-3g page-1g page-load page-pointer
    completion-O0 completion-O2 rcu-O0 rcu-O2 wait-O0 wait-O2 wait_event-O0 wait_event-O2 skb-O0 skb-O2 skb_alloc-O0 skb_alloc-O2 skb_queue-O0 skb_queue-O2 mutex-O0 mutex-O2 seq-O0 seq-O2 urb-O0 urb-O2
    bitmap-O0 bitmap-O2 cache-O0 cache-O2 pci_config-O0 pci_config-O2 calendar-O0 calendar-O2 character-O0 character-O2 driver_files-O0 driver_files-O2 drivers-O0 drivers-O2 dmi-O0 dmi-O2 firmware-O0 firmware-O2 fwbuf-O0 fwbuf-O2 fwasync-O0 fwasync-O2 list-O0 list-O2 memory-O0 memory-O2
    module_params-O0 module_params-O2 notifier-O0 notifier-O2 numbers-O0 numbers-O2 of-O0 of-O2 platform-O0 platform-O2 port-O0 port-O2 cpuid-O0 cpuid-O2 genl-O0 genl-O2 gpio-O0 gpio-O2 clocks-O0 clocks-O2 resets-O0 resets-O2 runtime_pm-O0 runtime_pm-O2 regulators-O0 regulators-O2 supplies-O0 supplies-O2 i2c-O0 i2c-O2 ida-O0 ida-O2 irq-O0 irq-O2 irq_action-O0 irq_action-O2 irq_domain-O0 irq_domain-O2 region-O0 region-O2 regmap-O0 regmap-O2 smbus-O0 smbus-O2 scan-O0 scan-O2 softirq-O0 softirq-O2 spinlock-O0 spinlock-O2 strings-O0 strings-O2
    delay-O0 delay-O2 delayed_work-O0 delayed_work-O2 device-O0 device-O2 device_names-O0 device_names-O2 textsearch-O0 textsearch-O2 thread-O0 thread-O2 time-O0 time-O2 timers-O0 timers-O2 tokens-O0 tokens-O2 trace-O0 trace-O2 uart-O0 uart-O2 usb_control-O0 usb_control-O2 user_buffer-O0 user_buffer-O2 modrequest-O0 modrequest-O2 rwlock-O0 rwlock-O2 rwsem-O0 rwsem-O2 vmalloc-O0 vmalloc-O2 x86_cpu-O0 x86_cpu-O2)
  set(_output "${_kernel_dir}/I386-${_kind}.ko")
  set(_src fixtures/linux_kernel_consumer.c)
  set(_options -O2)
  if(_kind STREQUAL "mismatch")
    list(APPEND _options -DMISMATCH)
  elseif(_kind MATCHES "^page-")
    set(_src fixtures/linux_kernel_i386_page.c)
    if(_kind STREQUAL "page-1g")
      list(APPEND _options -DPAGE_OFFSET=0x40000000U)
    elseif(_kind STREQUAL "page-load")
      list(APPEND _options -DPAGE_LOAD)
    elseif(_kind STREQUAL "page-pointer")
      list(APPEND _options -DPAGE_POINTER)
    endif()
  elseif(_kind MATCHES "^heap-(O[02])$")
    set(_src fixtures/linux_kernel_i386_heap.c)
    set(_options "-${CMAKE_MATCH_1}")
  elseif(_kind MATCHES "^(bitmap|cache|pci_config|calendar|character|clocks|resets|runtime_pm|completion|wait|wait_event|rcu|cpuid|delay|delayed_work|device|device_names|driver_files|drivers|dmi|firmware|fwbuf|fwasync|genl|gpio|regulators|supplies|i2c|ida|irq|irq_action|irq_domain|list|memory|module_params|mutex|notifier|numbers|of|platform|port|region|regmap|rwlock|rwsem|scan|seq|skb|skb_alloc|skb_queue|smbus|softirq|spinlock|strings|textsearch|thread|time|timers|tokens|trace|uart|urb|usb_control|user_buffer|modrequest|vmalloc|x86_cpu)-(O[02])$")
    set(_src "fixtures/linux_kernel_${CMAKE_MATCH_1}.c")
    set(_options "-${CMAKE_MATCH_2}")
  elseif(_kind MATCHES "^services-(O[02])$")
    set(_src fixtures/linux_kernel_i386.c)
    set(_options "-${CMAKE_MATCH_1}" -pg -mfentry)
  endif()
  add_custom_command(OUTPUT "${_output}"
    COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" ${_flags_i386} ${_options} -c
      "${CMAKE_CURRENT_SOURCE_DIR}/${_src}" -o "${_output}"
    DEPENDS "${_src}" VERBATIM)
  list(APPEND _kernel_outputs "${_output}")
endforeach()
set(_shared_flags_I386 ${_flags_i386})
set(_linked_base_I386 0xc1000000)
foreach(_arch X64 AArch64 I386)
  set(_pcpu "${_kernel_dir}/${_arch}-percpu")
  set(_src "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/linux_kernel_percpu.c")
  if(_arch STREQUAL "X64")
    set(_pcpu_base 0)
  else()
    set(_pcpu_base "kernel_base+0x1000")
  endif()
  add_custom_command(OUTPUT "${_pcpu}.elf" "${_pcpu}.o" "${_pcpu}.ko" "${_pcpu}-user.ko"
    COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" ${_shared_flags_${_arch}} -O2 -DPROVIDER
      -c "${_src}" -o "${_pcpu}.o"
    COMMAND "${NEVERD_PROCESS_LLD}" -static -z max-page-size=4096
      --build-id=none "--defsym=kernel_base=${_linked_base_${_arch}}" "--defsym=per_cpu_base=${_pcpu_base}"
      -T "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/linux_kernel_percpu.ld"
      "${_pcpu}.o" -o "${_pcpu}.elf"
    COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" ${_shared_flags_${_arch}} -O2
      -c "${_src}" -o "${_pcpu}.ko"
    COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" ${_shared_flags_${_arch}} -O2 -c
      "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/linux_kernel_percpu_user.c" -o "${_pcpu}-user.ko"
    DEPENDS fixtures/linux_kernel_percpu.c fixtures/linux_kernel_percpu.ld
      fixtures/linux_kernel_percpu_user.c
    VERBATIM)
  list(APPEND _kernel_outputs "${_pcpu}.elf" "${_pcpu}.ko" "${_pcpu}-user.ko")
  foreach(_kind bus heap)
    set(_linked "${_kernel_dir}/${_arch}-linked-${_kind}")
    set(_source "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/linux_kernel_linked_${_kind}.c")
    add_custom_command(OUTPUT "${_linked}.elf" "${_linked}.o"
      COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" ${_shared_flags_${_arch}} -O2 -DPROVIDER
        -c "${_source}" -o "${_linked}.o"
      COMMAND "${NEVERD_PROCESS_LLD}" -static -z max-page-size=4096
        --build-id=none "--defsym=kernel_base=${_linked_base_${_arch}}"
        -T "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/linux_kernel_linked.ld"
        "${_linked}.o" -o "${_linked}.elf"
      DEPENDS "${_source}" fixtures/linux_kernel_linked.ld VERBATIM)
    list(APPEND _kernel_outputs "${_linked}.elf")
    set(_variants valid mismatch address)
    if(_kind STREQUAL "heap")
      list(APPEND _variants client)
    endif()
    foreach(_variant IN LISTS _variants)
      set(_output "${_linked}-${_variant}.ko")
      set(_options -O2)
      if(_variant STREQUAL "mismatch")
        list(APPEND _options -DMISMATCH)
      elseif(_variant STREQUAL "address")
        list(APPEND _options -DSTORE_ADDRESS)
      elseif(_variant STREQUAL "client")
        list(APPEND _options -DCLIENT)
      endif()
      add_custom_command(OUTPUT "${_output}"
        COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" ${_shared_flags_${_arch}} ${_options}
          -c "${_source}" -o "${_output}"
        DEPENDS "${_source}" VERBATIM)
      list(APPEND _kernel_outputs "${_output}")
    endforeach()
  endforeach()
  set(_warning_variants warnings)
  if(_arch STREQUAL "X64")
    list(APPEND _warning_variants warnings-once)
  endif()
  foreach(_variant IN LISTS _warning_variants)
    set(_warning_flags)
    if(_variant STREQUAL "warnings-once")
      set(_warning_flags -DWITH_FORMAT)
    endif()
    set(_output "${_kernel_dir}/${_arch}-${_variant}.ko")
    add_custom_command(OUTPUT "${_output}"
      COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" ${_shared_flags_${_arch}} ${_warning_flags} -c
        "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/linux_kernel_warnings.S" -o "${_output}"
      DEPENDS fixtures/linux_kernel_warnings.S VERBATIM)
    list(APPEND _kernel_outputs "${_output}")
  endforeach()

  foreach(_role 1 2 3)
    set(_output "${_kernel_dir}/${_arch}-lifecycle-${_role}.ko")
    add_custom_command(OUTPUT "${_output}"
      COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" ${_shared_flags_${_arch}} -O2 "-DROLE=${_role}" -c
        "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/linux_kernel_lifecycle.c" -o "${_output}"
      DEPENDS fixtures/linux_kernel_lifecycle.c VERBATIM)
    list(APPEND _kernel_outputs "${_output}")
  endforeach()

  foreach(_kind provider user)
    set(_output "${_kernel_dir}/${_arch}-shared-${_kind}.ko")
    set(_options -O2)
    set(_object "${_output}")
    if(_kind STREQUAL "provider")
      list(APPEND _options -DPROVIDER)
      if(NOT _arch STREQUAL "I386")
        set(_object "${_output}.o")
        set(_symbols --defsym=__crc_shared_update=0x13579bdf)
        if(_arch STREQUAL "AArch64")
          list(APPEND _symbols --defsym=small_field=0xfedc)
        endif()
        add_custom_command(OUTPUT "${_output}"
          COMMAND "${NEVERD_PROCESS_LLD}" -r ${_symbols} "${_object}" -o "${_output}"
          DEPENDS "${_object}" VERBATIM)
      endif()
    endif()
    add_custom_command(OUTPUT "${_object}"
      COMMAND "${NEVERD_TEST_CLANG_EXECUTABLE}" ${_shared_flags_${_arch}} ${_options} -c
        "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/linux_kernel_shared.c" -o "${_object}"
      DEPENDS fixtures/linux_kernel_shared.c VERBATIM)
    list(APPEND _kernel_outputs "${_output}")
  endforeach()
endforeach()
add_custom_target(NeverDLinuxKernelFixtures DEPENDS ${_kernel_outputs})
add_dependencies(NeverDLinuxKernelExecutionTests NeverDLinuxKernelFixtures)
target_compile_definitions(NeverDLinuxKernelExecutionTests PRIVATE
  NEVERD_KERNEL_FIXTURE_DIR="${_kernel_dir}")
if(TARGET NeverDExecutionCAPITests)
  add_dependencies(NeverDExecutionCAPITests NeverDLinuxKernelFixtures)
  target_compile_definitions(NeverDExecutionCAPITests PRIVATE
    NEVERD_KERNEL_FIXTURE_DIR="${_kernel_dir}")
endif()

# The x64 ELF source fixtures use glibc's declarations. The Linux UAPI
# supplies the socket and close_range declarations included by these headers.
cmake_minimum_required(VERSION 3.20)

set(archives "${SYSROOT}/archives")
file(MAKE_DIRECTORY "${archives}")

function(extract_headers package snapshot sha256)
  set(path "${archives}/${package}.deb")
  file(DOWNLOAD "https://snapshot.debian.org/file/${snapshot}" "${path}"
    EXPECTED_HASH "SHA256=${sha256}" TLS_VERIFY ON)
  file(ARCHIVE_EXTRACT INPUT "${path}" DESTINATION "${archives}"
    PATTERNS "data.tar.xz")
  file(ARCHIVE_EXTRACT INPUT "${archives}/data.tar.xz" DESTINATION "${SYSROOT}"
    PATTERNS ${ARGN})
  file(REMOVE "${archives}/data.tar.xz")
endfunction()

# Debian bookworm amd64, libc6-dev 2.36-9+deb12u14 and linux-libc-dev 6.1.190-1.
extract_headers(glibc d609b4707ac7cb95b042958e54fec4d78596ecfc
  0218fc2befcd784c1b0c6292c0a137ce89fad054efaa579ad083bee0f2c01aae
  "./usr/include/*")
extract_headers(uapi 6b6108afbcf7c48957b0835ba18e0134dc29d69b
  a88a129991cbb7db1715bed232c9808b91ac0fb7149660558b9df0d074348f05
  "./usr/include/asm-generic/*" "./usr/include/x86_64-linux-gnu/asm/*"
  "./usr/include/linux/close_range.h" "./usr/include/linux/posix_types.h"
  "./usr/include/linux/stddef.h")
file(TOUCH "${SYSROOT}/headers.stamp")

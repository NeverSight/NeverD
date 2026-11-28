//===-- macos-file-pages.h - Inspect a file's resident pages on macOS -----===//
//
// SPDX-License-Identifier: AGPL-3.0-only
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BENCH_MACOS_FILE_PAGES_H
#define NEVERD_BENCH_MACOS_FILE_PAGES_H

#include <errno.h>
#include <sys/mman.h>
#include <unistd.h>

// mincore inspects the file's VM object without faulting in its contents.
static int file_page_residency(int fd, size_t size, unsigned char *pages) {
  void *address = mmap(NULL, size, PROT_NONE, MAP_SHARED, fd, 0);
  if (address == MAP_FAILED)
    return -1;
  int result = mincore(address, size, (char *)pages);
  int error = errno;
  if (munmap(address, size) != 0 && result == 0)
    return -1;
  if (result != 0) {
    errno = error;
    return -1;
  }
  size_t page_size = (size_t)getpagesize();
  size_t count = 1 + (size - 1) / page_size;
  for (size_t i = 0; i < count; ++i)
    pages[i] = (pages[i] & MINCORE_INCORE) != 0;
  return 0;
}

#endif // NEVERD_BENCH_MACOS_FILE_PAGES_H

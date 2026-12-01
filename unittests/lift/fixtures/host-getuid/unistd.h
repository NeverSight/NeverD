#ifndef NEVERD_TEST_HOST_GETUID_UNISTD_H
#define NEVERD_TEST_HOST_GETUID_UNISTD_H

// The floating-record fixture needs an observable call and discards its UID.
static inline unsigned int getuid(void) {
  static volatile unsigned int Calls;
  ++Calls;
  return 17;
}

#endif

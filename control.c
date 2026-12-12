#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

extern int TEST_OPEN(const char *, int, ...);
extern int TEST_FCNTL(int, int, ...);

#define CHECK(x) do { if (!(x)) { perror(#x); return __LINE__; } } while (0)

int main(void) {
  char root[] = "/tmp/neverd-darwin-varargs-XXXXXX";
  char name[PATH_MAX], observed[PATH_MAX], actual[PATH_MAX];
  struct stat info;
  CHECK(mkdtemp(root));
  CHECK(snprintf(name, sizeof(name), "%s/test", root) < sizeof(name));
  errno = 0;
  CHECK(TEST_OPEN(name, O_RDONLY) == -1 && errno == ENOENT);
  umask(0);
  int fd = TEST_OPEN(name, O_CREAT | O_EXCL | O_RDWR, 0640);
  CHECK(fd >= 0);
  CHECK(fstat(fd, &info) == 0 && (info.st_mode & 0777) == 0640);
  CHECK(TEST_FCNTL(fd, F_GETFD) == 0);
  CHECK(TEST_FCNTL(fd, F_SETFD, FD_CLOEXEC) == 0);
  CHECK((TEST_FCNTL(fd, F_GETFD) & FD_CLOEXEC) != 0);
  CHECK(TEST_FCNTL(fd, F_GETPATH, observed) == 0);
  CHECK(realpath(name, actual) && strcmp(observed, actual) == 0);
  CHECK(close(fd) == 0);
  fd = TEST_OPEN(name, O_RDONLY);
  CHECK(fd >= 0 && (TEST_FCNTL(fd, F_GETFL) & O_ACCMODE) == O_RDONLY);
  CHECK(close(fd) == 0 && unlink(name) == 0 && rmdir(root) == 0);
  puts("open omitted, ENOENT, mode 0640; fcntl omitted, integer, pointer");
  return 0;
}

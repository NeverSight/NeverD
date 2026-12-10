// A table of the system calls a program may swap at run time, as SQLite's
// Unix VFS keeps one. An entry starts at a C library routine the object
// calls only through the table (close, access), at one it also calls
// directly (write), or at a routine of its own; a call through an entry
// calls whatever the entry holds then. The words naming the library's
// data (stdout) or a symbol no library defines (ext_hook) stay data. The
// i386, ARM and AArch64 fixtures include this file.
extern int close(int);
extern int access(const char *, int);
extern long write(int, const void *, unsigned long);
extern void *stdout;
extern void ext_hook(void);

static int own_close(int fd) { return fd + 1; }

static struct {
  const char *name;
  void *current;
} table[] = {
    {"close", (void *)close},
    {"access", (void *)access},
    {"write", (void *)write},
    {"own", (void *)own_close},
};

void *data_refs[] = {(void *)&stdout, (void *)ext_hook};

int table_close(int fd) { return ((int (*)(int))table[0].current)(fd) + 1; }

int table_access(const char *path) {
  return ((int (*)(const char *, int))table[1].current)(path, 0) + 1;
}

long table_write(int fd) {
  long (*through)(int, const void *, unsigned long) =
      (long (*)(int, const void *, unsigned long))table[2].current;
  return through(fd, "x", 1) + write(fd, "y", 1);
}

int table_own(int fd) { return ((int (*)(int))table[3].current)(fd) + 1; }

void table_swap(int entry, void *routine) { table[entry].current = routine; }

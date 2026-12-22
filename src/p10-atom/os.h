#include <stddef.h>
void *zalloc(size_t);
char *os_read(const char *path, size_t *size);	/* the whole file with a 0 after it, or NULL */
int os_create(const char *path);
void os_write(int file, const char *, size_t);
void os_error(const char *, size_t);
void os_exit(int) __attribute__((noreturn));

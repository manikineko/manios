#ifndef MANIOS_STDIO_H
#define MANIOS_STDIO_H

#include <stdarg.h>
#include <stddef.h>
#include <sys/cdefs.h>

#define EOF (-1)
#define BUFSIZ 512
#define SEEK_SET 0 /* as in zkt_abi.h */
#define SEEK_CUR 1
#define SEEK_END 2

/* A buffered stream over a descriptor. stdin is read a buffer at a time
 * (from the console: a line at a time), stdout is flushed at every
 * newline, stderr is unbuffered. Reading from stdin flushes stdout
 * first, so prompts appear. */
typedef struct manios_file FILE;
extern FILE *stdin, *stdout, *stderr;

/* Modes "r", "w", "r+" (the kernel has no creating or truncating opens:
 * "w" opens an existing file or device for writing). */
FILE *fopen(const char *path, const char *mode);
FILE *fdopen(int fd, const char *mode);
/* The stream, now on `path` (the old file closed). NULL on failure. */
FILE *freopen(const char *path, const char *mode, FILE *f);
int fclose(FILE *f);
/* rename() and remove() are the file system's to grant (EROFS where it
 * takes no writes); remove() is unlink() for a file, rmdir() for a
 * directory. */
int rename(const char *from, const char *to);
int remove(const char *path);
int fflush(FILE *f); /* NULL: every stream */
/* Buffering: whole blocks, lines, or none. A buffer passed in is used
 * only by a stream that has none of its own (stderr). */
#define _IOFBF 0
#define _IOLBF 1
#define _IONBF 2
int setvbuf(FILE *f, char *buf, int mode, size_t size);
void setbuf(FILE *f, char *buf);
int fileno(FILE *f);
int feof(FILE *f);
int ferror(FILE *f);
void clearerr(FILE *f);

/* whence: SEEK_SET, SEEK_CUR, SEEK_END. */
int fseek(FILE *f, long offset, int whence);
long ftell(FILE *f);
#include <sys/types.h>
int fseeko(FILE *f, off_t offset, int whence); /* off_t is a long */
off_t ftello(FILE *f);
int fpurge(FILE *f);
void rewind(FILE *f);

int fgetc(FILE *f);
int getc(FILE *f);
int getchar(void);
int ungetc(int c, FILE *f); /* one character */
char *fgets(char *s, int size, FILE *f);
#ifndef MANIOS_SSIZE_T
#define MANIOS_SSIZE_T
typedef long ssize_t;
#endif
/* A whole line (or up to `delim`), however long, into *line (malloc()ed,
 * grown as needed; *size its capacity): its length, or -1 at the end. */
ssize_t getdelim(char **line, size_t *size, int delim, FILE *f);
ssize_t getline(char **line, size_t *size, FILE *f);
/* The next line as it is in f: *len bytes, not NUL-terminated, good
 * until the next read of f (BSD). NULL at the end. */
char *fgetln(FILE *f, size_t *len);
size_t fread(void *buf, size_t size, size_t count, FILE *f);

int fputc(int c, FILE *f);
int putc(int c, FILE *f);
int putchar(int c);
int fputs(const char *s, FILE *f);
int puts(const char *s);
size_t fwrite(const void *buf, size_t size, size_t count, FILE *f);

/* Conversions: d i u x X o c s p %, with flags - 0 + space #, width
 * and precision (also as *), and the length modifiers hh h l ll z t j.
 * No floating point. */
int printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int fprintf(FILE *f, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
int sprintf(char *s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
int snprintf(char *s, size_t size, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
int vprintf(const char *fmt, va_list ap);
int vfprintf(FILE *f, const char *fmt, va_list ap);
int vsprintf(char *s, const char *fmt, va_list ap);
int vsnprintf(char *s, size_t size, const char *fmt, va_list ap);
/* Into a new malloc()ed string, *s; -1 (and *s NULL) if out of memory. */
int asprintf(char **s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
int vasprintf(char **s, const char *fmt, va_list ap);

/* "prefix: message for errno" on stderr. */
void perror(const char *prefix);

/* scanf (0.33): %d %i %u %o %x %c %s %[set] %n %%, a width and * to skip,
 * h, l and ll (all as long: a long is 32 bits). No floating point: ManiOS
 * has no FPU, and %f stops the scan. Returns how many were stored, or EOF
 * when the input ended first. */
int sscanf(const char *s, const char *fmt, ...) __attribute__((format(scanf, 2, 3)));
int vsscanf(const char *s, const char *fmt, __builtin_va_list ap);
int fscanf(FILE *f, const char *fmt, ...) __attribute__((format(scanf, 2, 3)));
int vfscanf(FILE *f, const char *fmt, __builtin_va_list ap);
int scanf(const char *fmt, ...) __attribute__((format(scanf, 1, 2)));

#endif

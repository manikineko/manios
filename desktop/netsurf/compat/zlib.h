#ifndef MANIOS_NS_ZLIB_H
#define MANIOS_NS_ZLIB_H
#include <stdint.h>
#include <stddef.h>
typedef struct gzFile_s *gzFile;
typedef long z_off_t;
typedef void *(*alloc_func)(void *, unsigned int, unsigned int);
typedef void (*free_func)(void *, void *);
typedef struct z_stream_s {
	const unsigned char *next_in;
	unsigned int avail_in;
	unsigned long total_in;
	unsigned char *next_out;
	unsigned int avail_out;
	unsigned long total_out;
	const char *msg;
	void *state;
	alloc_func zalloc;
	free_func zfree;
	void *opaque;
	int data_type;
	unsigned long adler;
	unsigned long reserved;
} z_stream;
#define Z_NULL 0
#define Z_OK 0
#define Z_STREAM_END 1
#define Z_DATA_ERROR (-3)
#define Z_NO_FLUSH 0
#define Z_FINISH 4
#define MAX_WBITS 15
static inline int inflateInit2(z_stream *s, int w) { (void)s; (void)w; return Z_DATA_ERROR; }
static inline int inflate(z_stream *s, int f) { (void)s; (void)f; return Z_DATA_ERROR; }
static inline int inflateEnd(z_stream *s) { (void)s; return Z_OK; }

gzFile gzopen(const char *path, const char *mode);
char *gzgets(gzFile file, char *buf, int len);
int gzclose(gzFile file);
#endif

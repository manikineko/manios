/* scanf.c -- sscanf, fscanf and scanf (no floating point: ManiOS has no FPU). */
#include <ctype.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct src {
	int (*get)(struct src *);
	void (*unget)(struct src *, int);
	const char *s;
	FILE *f;
	long used;
};

static int str_get(struct src *r)
{
	return *r->s ? (unsigned char)*r->s++ : EOF;
}

static void str_unget(struct src *r, int c)
{
	if (c != EOF) {
		r->s--;
	}
}

static int file_get(struct src *r)
{
	return fgetc(r->f);
}

static void file_unget(struct src *r, int c)
{
	if (c != EOF) {
		ungetc(c, r->f);
	}
}

static int next(struct src *r)
{
	int c = r->get(r);
	if (c != EOF) {
		r->used++;
	}
	return c;
}

static void back(struct src *r, int c)
{
	if (c != EOF) {
		r->unget(r, c);
		r->used--;
	}
}

static int digit(int c, int base)
{
	int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'z' ? c - 'a' + 10 : c >= 'A' && c <= 'Z' ? c - 'A' + 10 : 99;
	return v < base ? v : -1;
}

static int scan(struct src *r, const char *fmt, va_list ap)
{
	int stored = 0, any_input = 0;
	for (; *fmt; fmt++) {
		if (isspace((unsigned char)*fmt)) {
			int c;
			while ((c = next(r)) != EOF && isspace(c)) {
			}
			back(r, c);
			continue;
		}
		if (*fmt != '%') {
			int c = next(r);
			if (c == EOF) {
				return stored || any_input ? stored : EOF;
			}
			any_input = 1;
			if (c != (unsigned char)*fmt) {
				back(r, c);
				return stored;
			}
			continue;
		}
		fmt++;
		if (*fmt == '%') {
			int c;
			while ((c = next(r)) != EOF && isspace(c)) {
			}
			if (c != '%') {
				back(r, c);
				return c == EOF && !stored && !any_input ? EOF : stored;
			}
			continue;
		}
		int skip = 0, width = 0, size = 0; /* size: -1 h, 0 int, 1 l/ll */
		if (*fmt == '*') {
			skip = 1;
			fmt++;
		}
		while (isdigit((unsigned char)*fmt)) {
			width = width * 10 + (*fmt++ - '0');
		}
		if (*fmt == 'h') {
			size = -1;
			fmt++;
			if (*fmt == 'h') {
				fmt++;
			}
		} else if (*fmt == 'l') {
			size = 1;
			fmt++;
			if (*fmt == 'l') {
				fmt++;
			}
		}
		char conv = *fmt;
		if (!conv) {
			break;
		}
		if (conv == 'n') {
			if (!skip) {
				*va_arg(ap, int *) = (int)r->used;
			}
			continue;
		}
		if (conv != 'c' && conv != '[') {
			int c;
			while ((c = next(r)) != EOF && isspace(c)) {
			}
			back(r, c);
		}
		int c = next(r);
		if (c == EOF) {
			return stored || any_input ? stored : EOF;
		}
		any_input = 1;
		if (conv == 'd' || conv == 'i' || conv == 'u' || conv == 'o' || conv == 'x' || conv == 'X' || conv == 'p') {
			int base = conv == 'o' ? 8 : conv == 'x' || conv == 'X' || conv == 'p' ? 16 : conv == 'i' ? 0 : 10;
			int neg = 0, count = 0, got = 0;
			unsigned long v = 0;
			if ((c == '-' || c == '+') && (!width || width > 1)) {
				neg = c == '-';
				count++;
				c = next(r);
			}
			if (c == '0' && (base == 0 || base == 16)) {
				int c2 = next(r);
				if ((c2 == 'x' || c2 == 'X') && (!width || width > 2)) {
					base = 16; /* the 0x prefix */
					count += 2;
					c = next(r);
				} else {
					back(r, c2); /* the 0 is a digit */
					if (base == 0) {
						base = 8;
					}
				}
			}
			if (base == 0) {
				base = 10;
			}
			while (c != EOF && digit(c, base) >= 0 && (!width || count < width)) {
				v = v * (unsigned)base + (unsigned long)digit(c, base);
				got = 1;
				count++;
				c = next(r);
			}
			back(r, c);
			if (!got) {
				return stored;
			}
			if (neg) {
				v = 0 - v;
			}
			if (!skip) {
				if (conv == 'd' || conv == 'i') {
					if (size == 1) {
						*va_arg(ap, long *) = (long)v;
					} else if (size == -1) {
						*va_arg(ap, short *) = (short)v;
					} else {
						*va_arg(ap, int *) = (int)v;
					}
				} else if (conv == 'p') {
					*va_arg(ap, void **) = (void *)v;
				} else if (size == 1) {
					*va_arg(ap, unsigned long *) = v;
				} else if (size == -1) {
					*va_arg(ap, unsigned short *) = (unsigned short)v;
				} else {
					*va_arg(ap, unsigned *) = (unsigned)v;
				}
				stored++;
			}
		} else if (conv == 's') {
			char *out = skip ? NULL : va_arg(ap, char *);
			int count = 0;
			while (c != EOF && !isspace(c) && (!width || count < width)) {
				if (out) {
					*out++ = (char)c;
				}
				count++;
				c = next(r);
			}
			back(r, c);
			if (out) {
				*out = '\0';
				stored++;
			}
		} else if (conv == 'c') {
			char *out = skip ? NULL : va_arg(ap, char *);
			int n = width ? width : 1;
			for (int i = 0; i < n; i++) {
				if (i) {
					c = next(r);
					if (c == EOF) {
						return stored;
					}
				}
				if (out) {
					*out++ = (char)c;
				}
			}
			if (out) {
				stored++;
			}
		} else if (conv == '[') {
			fmt++;
			int negate = *fmt == '^';
			if (negate) {
				fmt++;
			}
			const char *set = fmt;
			if (*fmt == ']') {
				fmt++;
			}
			while (*fmt && *fmt != ']') {
				fmt++;
			}
			size_t setlen = (size_t)(fmt - set);
			char *out = skip ? NULL : va_arg(ap, char *);
			int count = 0;
			for (;;) {
				int in = 0;
				for (size_t i = 0; i < setlen && c != EOF; i++) {
					if (i + 2 < setlen && set[i + 1] == '-') {
						in |= c >= (unsigned char)set[i] && c <= (unsigned char)set[i + 2];
						i += 2;
					} else {
						in |= c == (unsigned char)set[i];
					}
				}
				if (c == EOF || in == negate || (width && count >= width)) {
					break;
				}
				if (out) {
					*out++ = (char)c;
				}
				count++;
				c = next(r);
			}
			back(r, c);
			if (!count) {
				return stored;
			}
			if (out) {
				*out = '\0';
				stored++;
			}
		} else {
			back(r, c);
			return stored; /* %f and the rest: not supported */
		}
	}
	return stored;
}

int vsscanf(const char *s, const char *fmt, va_list ap)
{
	struct src r = { str_get, str_unget, s, NULL, 0 };
	return scan(&r, fmt, ap);
}

int vfscanf(FILE *f, const char *fmt, va_list ap)
{
	struct src r = { file_get, file_unget, NULL, f, 0 };
	return scan(&r, fmt, ap);
}

int sscanf(const char *s, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	int n = vsscanf(s, fmt, ap);
	va_end(ap);
	return n;
}

int fscanf(FILE *f, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	int n = vfscanf(f, fmt, ap);
	va_end(ap);
	return n;
}

int scanf(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	int n = vfscanf(stdin, fmt, ap);
	va_end(ap);
	return n;
}

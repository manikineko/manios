/* Lightweight modern CSS preprocessor for NetSurf 3.11 (libcss 0.9.2).
 * Adds practical support for:
 *   1. CSS Custom Properties (--name: value; and var(--name, fallback))
 *   2. linear-gradient() / radial-gradient() first-color-stop fallback
 *   3. CSS Color 4 space-separated rgb(R G B / A) -> rgba(R, G, B, A)
 * Pure freestanding C, integer-only, safe single-pass streaming. */

#include <ctype.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define MAX_CSS_VARS 512
#define VAR_NAME_MAX 64
#define VAR_VAL_MAX  128

struct css_var_entry {
	uint8_t name_len;
	char name[VAR_NAME_MAX];
	char val[VAR_VAL_MAX];
};

static struct css_var_entry g_vars[MAX_CSS_VARS];
static int g_var_count = 0;

void manios_css_reset_vars(void)
{
	g_var_count = 0;
}

static bool is_ident_char(unsigned char c)
{
	return isalnum(c) || c == '-' || c == '_';
}

static const char *lookup_var(const char *name, size_t nlen)
{
	if (!name || nlen < 3 || nlen >= VAR_NAME_MAX)
		return NULL;
	char c2 = name[2];
	for (int i = 0; i < g_var_count; i++) {
		if (g_vars[i].name_len == (uint8_t)nlen &&
		    g_vars[i].name[2] == c2 &&
		    memcmp(g_vars[i].name, name, nlen) == 0)
			return g_vars[i].val;
	}
	return NULL;
}

static void store_var(const char *name, size_t nlen, const char *val, size_t vlen)
{
	if (!name || nlen < 3 || nlen >= VAR_NAME_MAX || vlen == 0)
		return;
	while (vlen > 0 && isspace((unsigned char)*val)) { val++; vlen--; }
	while (vlen > 0 && isspace((unsigned char)val[vlen - 1])) vlen--;
	if (vlen == 0 || vlen >= VAR_VAL_MAX)
		return;
	/* Keep first definition so :root light/default theme is not overwritten
	 * by later dark-mode or component-scoped overrides. */
	if (lookup_var(name, nlen) != NULL)
		return;
	if (g_var_count >= MAX_CSS_VARS)
		return;
	g_vars[g_var_count].name_len = (uint8_t)nlen;
	memcpy(g_vars[g_var_count].name, name, nlen);
	g_vars[g_var_count].name[nlen] = '\0';
	memcpy(g_vars[g_var_count].val, val, vlen);
	g_vars[g_var_count].val[vlen] = '\0';
	g_var_count++;
}

static size_t find_matching_paren(const char *s, size_t len, size_t open_idx)
{
	int depth = 0;
	for (size_t i = open_idx; i < len; i++) {
		if (s[i] == '"' || s[i] == '\'') {
			char q = s[i++];
			while (i < len && s[i] != q) {
				if (s[i] == '\\' && i + 1 < len) i++;
				i++;
			}
			continue;
		}
		if (s[i] == '(') depth++;
		else if (s[i] == ')') {
			depth--;
			if (depth == 0)
				return i;
		}
	}
	return len;
}

static void collect_vars(const char *s, size_t len)
{
	size_t i = 0;
	int brace_depth = 0;
	int skip_dark_depth = -1;

	while (i < len) {
		/* Skip comments */
		if (i + 1 < len && s[i] == '/' && s[i + 1] == '*') {
			i += 2;
			while (i + 1 < len && !(s[i] == '*' && s[i + 1] == '/')) i++;
			i += 2;
			continue;
		}
		/* Skip quoted strings */
		if (s[i] == '"' || s[i] == '\'') {
			char q = s[i++];
			while (i < len && s[i] != q) {
				if (s[i] == '\\' && i + 1 < len) i++;
				i++;
			}
			if (i < len) i++;
			continue;
		}
		/* Detect @media (... prefers-color-scheme: dark ...) to skip dark override vars */
		if (s[i] == '@' && i + 6 < len && strncasecmp(s + i, "@media", 6) == 0 &&
		    skip_dark_depth < 0) {
			size_t j = i + 6;
			while (j < len && s[j] != '{' && s[j] != ';') j++;
			if (j < len && s[j] == '{') {
				size_t mlen = j - i;
				bool is_dark = false;
				for (size_t k = i; k + 4 < j; k++) {
					if (strncasecmp(s + k, "prefers-color-scheme", 20) == 0) {
						for (size_t m = k + 20; m + 4 <= j; m++) {
							if (strncasecmp(s + m, "dark", 4) == 0) {
								is_dark = true;
								break;
							}
						}
						break;
					}
				}
				(void)mlen;
				if (is_dark) {
					skip_dark_depth = brace_depth;
				}
				brace_depth++;
				i = j + 1;
				continue;
			}
		}
		if (s[i] == '{') {
			brace_depth++;
			i++;
			continue;
		}
		if (s[i] == '}') {
			if (brace_depth > 0) brace_depth--;
			if (skip_dark_depth >= 0 && brace_depth <= skip_dark_depth)
				skip_dark_depth = -1;
			i++;
			continue;
		}

		/* Match --custom-prop: value; inside non-dark blocks */
		if (skip_dark_depth < 0 && brace_depth > 0 &&
		    i + 3 < len && s[i] == '-' && s[i + 1] == '-' &&
		    is_ident_char((unsigned char)s[i + 2])) {
			bool prev_ok = (i == 0 || s[i - 1] == ';' || s[i - 1] == '{' ||
			                isspace((unsigned char)s[i - 1]));
			if (prev_ok) {
				size_t ns = i;
				size_t ne = i + 2;
				while (ne < len && is_ident_char((unsigned char)s[ne])) ne++;
				size_t p = ne;
				while (p < len && isspace((unsigned char)s[p])) p++;
				if (p < len && s[p] == ':') {
					p++;
					size_t vs = p;
					int pdepth = 0;
					while (p < len) {
						if (s[p] == '(') pdepth++;
						else if (s[p] == ')' && pdepth > 0) pdepth--;
						else if (pdepth == 0 && (s[p] == ';' || s[p] == '}'))
							break;
						p++;
					}
					store_var(s + ns, ne - ns, s + vs, p - vs);
					i = p;
					continue;
				}
			}
		}
		i++;
	}
}

struct strbuf {
	char *data;
	size_t len;
	size_t cap;
};

static bool sb_append(struct strbuf *sb, const char *p, size_t n)
{
	if (!n) return true;
	if (sb->len + n + 1 > sb->cap) {
		size_t ncap = sb->cap ? sb->cap * 2 : 4096;
		while (ncap < sb->len + n + 1) ncap *= 2;
		char *nd = realloc(sb->data, ncap);
		if (!nd) return false;
		sb->data = nd;
		sb->cap = ncap;
	}
	memcpy(sb->data + sb->len, p, n);
	sb->len += n;
	sb->data[sb->len] = '\0';
	return true;
}

static bool sb_putc(struct strbuf *sb, char ch)
{
	return sb_append(sb, &ch, 1);
}

static void expand_fragment(struct strbuf *sb, const char *s, size_t len, int depth);

static bool try_extract_gradient_color(const char *args, size_t alen, char *out, size_t out_sz)
{
	/* First expand any var() inside the gradient arguments */
	struct strbuf tmp = { 0, 0, 0 };
	expand_fragment(&tmp, args, alen, 2);
	const char *p = tmp.data ? tmp.data : args;
	size_t plen = tmp.data ? tmp.len : alen;

	size_t i = 0;
	while (i < plen) {
		/* Look for #hex */
		if (p[i] == '#' && i + 3 < plen && isxdigit((unsigned char)p[i + 1])) {
			size_t j = i + 1;
			while (j < plen && isxdigit((unsigned char)p[j])) j++;
			size_t clen = j - i;
			if ((clen == 4 || clen == 7 || clen == 9) && clen < out_sz) {
				if (clen == 9) clen = 7; /* strip 8-digit hex alpha for libcss */
				memcpy(out, p + i, clen);
				out[clen] = '\0';
				free(tmp.data);
				return true;
			}
		}
		/* Look for rgb(...) or rgba(...) */
		if ((i + 4 < plen && strncasecmp(p + i, "rgb(", 4) == 0) ||
		    (i + 5 < plen && strncasecmp(p + i, "rgba(", 5) == 0)) {
			size_t op = (p[i + 3] == '(') ? (i + 3) : (i + 4);
			size_t cl = find_matching_paren(p, plen, op);
			if (cl < plen && (cl - i + 1) < out_sz) {
				memcpy(out, p + i, cl - i + 1);
				out[cl - i + 1] = '\0';
				free(tmp.data);
				return true;
			}
		}
		i++;
	}
	free(tmp.data);
	return false;
}

static bool try_rewrite_css4_rgb(struct strbuf *sb, const char *s, size_t len, size_t start, size_t *end_out)
{
	bool is_rgba = (start + 5 <= len && strncasecmp(s + start, "rgba(", 5) == 0);
	size_t op = start + (is_rgba ? 4 : 3);
	size_t cl = find_matching_paren(s, len, op);
	if (cl >= len) return false;

	const char *inner = s + op + 1;
	size_t ilen = cl - (op + 1);
	/* Only rewrite if there are NO commas inside (space-separated CSS Color 4) */
	for (size_t k = 0; k < ilen; k++) {
		if (inner[k] == ',') return false;
	}
	/* Expand any var() inside first */
	struct strbuf tmp = { 0, 0, 0 };
	expand_fragment(&tmp, inner, ilen, 2);
	const char *p = tmp.data ? tmp.data : inner;
	size_t plen = tmp.data ? tmp.len : ilen;

	char toks[4][32];
	int ntok = 0;
	size_t k = 0;
	while (k < plen && ntok < 4) {
		while (k < plen && (isspace((unsigned char)p[k]) || p[k] == '/')) k++;
		size_t ts = k;
		while (k < plen && !isspace((unsigned char)p[k]) && p[k] != '/') k++;
		size_t tl = k - ts;
		if (tl > 0 && tl < 32) {
			memcpy(toks[ntok], p + ts, tl);
			toks[ntok][tl] = '\0';
			ntok++;
		}
	}
	free(tmp.data);

	if (ntok == 3) {
		char buf[128];
		int n = snprintf(buf, sizeof(buf), "rgb(%s,%s,%s)", toks[0], toks[1], toks[2]);
		if (n > 0) sb_append(sb, buf, (size_t)n);
		*end_out = cl + 1;
		return true;
	}
	if (ntok == 4) {
		/* Convert percentage alpha like 50% to 0.50 */
		char alpha[32];
		size_t al = strlen(toks[3]);
		if (al > 1 && toks[3][al - 1] == '%') {
			int pct = atoi(toks[3]);
			if (pct < 0) pct = 0;
			if (pct > 100) pct = 100;
			snprintf(alpha, sizeof(alpha), "%d.%02d", pct / 100, pct % 100);
		} else {
			snprintf(alpha, sizeof(alpha), "%s", toks[3]);
		}
		char buf[160];
		int n = snprintf(buf, sizeof(buf), "rgba(%s,%s,%s,%s)",
		                 toks[0], toks[1], toks[2], alpha);
		if (n > 0) sb_append(sb, buf, (size_t)n);
		*end_out = cl + 1;
		return true;
	}
	return false;
}

static void expand_fragment(struct strbuf *sb, const char *s, size_t len, int depth)
{
	size_t i = 0;
	while (i < len) {
		/* Preserve comments verbatim */
		if (i + 1 < len && s[i] == '/' && s[i + 1] == '*') {
			size_t cs = i;
			i += 2;
			while (i + 1 < len && !(s[i] == '*' && s[i + 1] == '/')) i++;
			if (i + 1 < len) i += 2;
			else i = len;
			sb_append(sb, s + cs, i - cs);
			continue;
		}
		/* Preserve quoted strings verbatim */
		if (s[i] == '"' || s[i] == '\'') {
			size_t qs = i;
			char q = s[i++];
			while (i < len && s[i] != q) {
				if (s[i] == '\\' && i + 1 < len) i++;
				i++;
			}
			if (i < len) i++;
			sb_append(sb, s + qs, i - qs);
			continue;
		}

		bool prev_ident = (i > 0 && is_ident_char((unsigned char)s[i - 1]));

		/* var(--name [, fallback]) */
		if (depth < 4 && !prev_ident && i + 4 < len &&
		    strncasecmp(s + i, "var(", 4) == 0) {
			size_t cl = find_matching_paren(s, len, i + 3);
			if (cl < len) {
				size_t p = i + 4;
				while (p < cl && isspace((unsigned char)s[p])) p++;
				size_t ns = p;
				while (p < cl && s[p] != ',' && !isspace((unsigned char)s[p])) p++;
				size_t ne = p;
				while (p < cl && isspace((unsigned char)s[p])) p++;
				const char *fb = NULL;
				size_t fblen = 0;
				if (p < cl && s[p] == ',') {
					p++;
					while (p < cl && isspace((unsigned char)s[p])) p++;
					fb = s + p;
					fblen = cl - p;
				}
				const char *val = lookup_var(s + ns, ne - ns);
				if (val && val[0]) {
					expand_fragment(sb, val, strlen(val), depth + 1);
					i = cl + 1;
					continue;
				} else if (fb && fblen > 0) {
					expand_fragment(sb, fb, fblen, depth + 1);
					i = cl + 1;
					continue;
				}
			}
		}

		/* linear-gradient(...) / radial-gradient(...) / repeating-linear-gradient(...) -> first solid color stop */
		if (depth < 4 && !prev_ident &&
		    ((i + 16 < len && strncasecmp(s + i, "linear-gradient(", 16) == 0) ||
		     (i + 16 < len && strncasecmp(s + i, "radial-gradient(", 16) == 0) ||
		     (i + 26 < len && strncasecmp(s + i, "repeating-linear-gradient(", 26) == 0))) {
			size_t op = (s[i] == 'r' && (s[i + 1] == 'e' || s[i + 1] == 'E')) ? (i + 25) : (i + 15);
			size_t cl = find_matching_paren(s, len, op);
			if (cl < len) {
				char col[96];
				if (try_extract_gradient_color(s + op + 1, cl - (op + 1), col, sizeof(col))) {
					sb_append(sb, col, strlen(col));
					i = cl + 1;
					continue;
				}
			}
		}

		/* CSS Color 4 space-separated rgb(R G B / A) */
		if (depth < 4 && !prev_ident &&
		    ((i + 4 < len && strncasecmp(s + i, "rgb(", 4) == 0) ||
		     (i + 5 < len && strncasecmp(s + i, "rgba(", 5) == 0))) {
			size_t end_pos = i;
			if (try_rewrite_css4_rgb(sb, s, len, i, &end_pos)) {
				i = end_pos;
				continue;
			}
		}

		sb_putc(sb, s[i]);
		i++;
	}
}

char *manios_css_preprocess(const char *src, size_t len, size_t *out_len)
{
	if (!src || len == 0 || !out_len)
		return NULL;

	/* Quick check: skip allocation entirely for classic CSS with no modern features */
	bool interesting = false;
	for (size_t i = 0; i + 3 < len; i++) {
		if ((src[i] == '-' && src[i + 1] == '-') ||
		    (src[i] == 'v' && src[i + 1] == 'a' && src[i + 2] == 'r' && src[i + 3] == '(') ||
		    (src[i] == 'g' && i + 8 < len && strncasecmp(src + i, "gradient(", 9) == 0) ||
		    (src[i] == 'r' && (strncasecmp(src + i, "rgb(", 4) == 0 || strncasecmp(src + i, "rgba(", 5) == 0))) {
			interesting = true;
			break;
		}
	}
	if (!interesting)
		return NULL;

	collect_vars(src, len);

	struct strbuf sb;
	sb.cap = len + (len / 4) + 256;
	sb.data = malloc(sb.cap);
	if (!sb.data)
		return NULL;
	sb.len = 0;
	sb.data[0] = '\0';

	expand_fragment(&sb, src, len, 0);
	*out_len = sb.len;
	return sb.data;
}

/* Freestanding JavaScript + DOM engine for BabraiBrowser (integer-only).
 * Supports:
 *   - var/let/const, assignments (=, +=, -=, ++, --)
 *   - int, string, bool, null, arrays ([...], [i], .length, .push, .join),
 *     DOM element handles, user functions with params & return values
 *   - string methods: .length, .toUpperCase(), .toLowerCase(), .includes(), .indexOf(), .trim()
 *   - arithmetic (+,-,*,/,%), string concat, comparisons (==,===,!=,!==,<,<=,>,>=),
 *     logical (&&, ||, !), ternary (? :), if/else, while, for
 *   - DOM & Web APIs:
 *     document.getElementById(id), document.querySelector(sel), document.title,
 *     document.createElement(tag), parent.appendChild(child),
 *     el.textContent / el.innerText / el.innerHTML / el.value,
 *     el.style.color / backgroundColor / borderColor / display,
 *     el.addEventListener("click", fn),
 *     localStorage.setItem / getItem / removeItem / clear,
 *     fetch(url) / fetch(url).text(),
 *     console.log(...), alert(...), parseInt(...), String(...), Math.abs/min/max
 */
#ifndef BABRAI_JS_DOM_H
#define BABRAI_JS_DOM_H

#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Host callbacks provided by browser.c */
struct js_host {
	void *ctx;
	bool (*get_text)(void *ctx, const char *id, char *out, size_t cap);
	void (*set_text)(void *ctx, const char *id, const char *text);
	bool (*get_value)(void *ctx, const char *id, char *out, size_t cap);
	void (*set_value)(void *ctx, const char *id, const char *val);
	void (*set_style)(void *ctx, const char *id, const char *prop, const char *val);
	void (*add_click)(void *ctx, const char *id, const char *fn_name);
	void (*set_title)(void *ctx, const char *title);
	void (*on_log)(void *ctx, const char *msg);
	bool (*create_elem)(void *ctx, const char *tag, char *id_out, size_t cap);
	void (*append_child)(void *ctx, const char *parent_id, const char *child_id);
	bool (*storage_get)(void *ctx, const char *k, char *out, size_t cap);
	void (*storage_set)(void *ctx, const char *k, const char *v);
	void (*storage_del)(void *ctx, const char *k);
	void (*storage_clr)(void *ctx);
	bool (*http_fetch)(void *ctx, const char *url, char *out, size_t cap);
};

enum js_type {
	JS_NULL = 0,
	JS_INT,
	JS_BOOL,
	JS_STR,
	JS_ELEM,
	JS_ARR,
	JS_DATE
};

struct js_val {
	enum js_type type;
	int64_t i; /* int value, bool value, epoch ms for JS_DATE, or array pool index */
	char s[160];
};

#define JS_MAX_VARS   64
#define JS_MAX_FUNCS  32
#define JS_MAX_ARRS   16
#define JS_ARR_CAP    16
#define JS_MAX_STEPS  25000

struct js_var {
	char name[32];
	struct js_val val;
};

struct js_func {
	char name[32];
	char params[4][24];
	int nparams;
	const char *body;
	size_t body_len;
};

struct js_arr {
	struct js_val items[JS_ARR_CAP];
	int len;
};

struct js_vm {
	struct js_host host;
	struct js_var vars[JS_MAX_VARS];
	int nvars;
	struct js_func funcs[JS_MAX_FUNCS];
	int nfuncs;
	struct js_arr arrs[JS_MAX_ARRS];
	int narrs;
	int steps;
	bool returned;
	struct js_val ret_val;
	struct js_val last_val;
	bool has_last;
};

static struct js_val js_null(void)
{
	struct js_val v;
	memset(&v, 0, sizeof(v));
	v.type = JS_NULL;
	return v;
}

static struct js_val js_int(int64_t n)
{
	struct js_val v;
	memset(&v, 0, sizeof(v));
	v.type = JS_INT;
	v.i = n;
	return v;
}

static struct js_val js_date(int64_t ms)
{
	struct js_val v;
	memset(&v, 0, sizeof(v));
	v.type = JS_DATE;
	v.i = ms;
	return v;
}

/* Howard Hinnant's exact integer civil calendar conversions (days since 1970-01-01) */
static int64_t js_days_from_civil(int64_t y, int64_t m, int64_t d)
{
	y -= (m <= 2) ? 1 : 0;
	int64_t era = (y >= 0 ? y : y - 399) / 400;
	int64_t yoe = y - era * 400;
	int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
	int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + doe - 719468;
}

static void js_civil_from_days(int64_t z, int *out_y, int *out_m, int *out_d)
{
	z += 719468;
	int64_t era = (z >= 0 ? z : z - 146096) / 146097;
	int64_t doe = z - era * 146097;
	int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	int64_t y = yoe + era * 400;
	int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	int64_t mp = (5 * doy + 2) / 153;
	int64_t d = doy - (153 * mp + 2) / 5 + 1;
	int64_t m = mp + (mp < 10 ? 3 : -9);
	y += (m <= 2) ? 1 : 0;
	if (out_y) *out_y = (int)y;
	if (out_m) *out_m = (int)m;
	if (out_d) *out_d = (int)d;
}

static struct js_val js_bool(bool b)
{
	struct js_val v;
	memset(&v, 0, sizeof(v));
	v.type = JS_BOOL;
	v.i = b ? 1 : 0;
	return v;
}

static struct js_val js_str(const char *s)
{
	struct js_val v;
	memset(&v, 0, sizeof(v));
	v.type = JS_STR;
	if (s) snprintf(v.s, sizeof(v.s), "%s", s);
	return v;
}

static struct js_val js_elem(const char *id)
{
	struct js_val v;
	memset(&v, 0, sizeof(v));
	v.type = JS_ELEM;
	if (id) snprintf(v.s, sizeof(v.s), "%s", id);
	return v;
}

static struct js_val js_arr_new(struct js_vm *vm)
{
	struct js_val v;
	memset(&v, 0, sizeof(v));
	if (vm->narrs >= JS_MAX_ARRS) return js_null();
	int idx = vm->narrs++;
	vm->arrs[idx].len = 0;
	v.type = JS_ARR;
	v.i = idx;
	return v;
}

static bool js_truthy(struct js_val v)
{
	if (v.type == JS_NULL) return false;
	if (v.type == JS_INT || v.type == JS_BOOL || v.type == JS_DATE) return v.i != 0;
	if (v.type == JS_STR) return v.s[0] != 0;
	return true;
}

static void js_i64_to_str(int64_t val, char *out, size_t cap)
{
	if (cap < 2) { if (cap == 1) out[0] = 0; return; }
	char tmp[32];
	int n = 0;
	bool neg = (val < 0);
	uint64_t u = neg ? (uint64_t)(-(val + 1)) + 1u : (uint64_t)val;
	do { tmp[n++] = (char)('0' + (u % 10u)); u /= 10u; } while (u > 0 && n < 30);
	size_t o = 0;
	if (neg && o + 1 < cap) out[o++] = '-';
	while (n > 0 && o + 1 < cap) out[o++] = tmp[--n];
	out[o] = 0;
}

static void js_to_str(struct js_vm *vm, struct js_val v, char *out, size_t cap)
{
	if (v.type == JS_STR) snprintf(out, cap, "%s", v.s);
	else if (v.type == JS_INT || v.type == JS_DATE) js_i64_to_str(v.i, out, cap);
	else if (v.type == JS_BOOL) snprintf(out, cap, "%s", v.i ? "true" : "false");
	else if (v.type == JS_ELEM) snprintf(out, cap, "<#%s>", v.s);
	else if (v.type == JS_ARR && vm && v.i >= 0 && v.i < vm->narrs) {
		struct js_arr *a = &vm->arrs[v.i];
		out[0] = '['; out[1] = 0;
		size_t o = 1;
		for (int i = 0; i < a->len && o + 4 < cap; i++) {
			char it[48];
			js_to_str(vm, a->items[i], it, sizeof(it));
			int n = snprintf(out + o, cap - o, "%s%s", i ? ", " : "", it);
			if (n > 0) o += (size_t)n;
		}
		if (o + 1 < cap) { out[o++] = ']'; out[o] = 0; }
	} else {
		snprintf(out, cap, "null");
	}
}

static int64_t js_to_int(struct js_val v)
{
	if (v.type == JS_INT || v.type == JS_BOOL || v.type == JS_DATE) return v.i;
	if (v.type == JS_STR) return (int64_t)strtol(v.s, NULL, 10);
	return 0;
}

static struct js_var *js_find_var(struct js_vm *vm, const char *name)
{
	for (int i = vm->nvars - 1; i >= 0; i--) {
		if (strcmp(vm->vars[i].name, name) == 0) return &vm->vars[i];
	}
	return NULL;
}

static void js_set_var(struct js_vm *vm, const char *name, struct js_val val)
{
	struct js_var *v = js_find_var(vm, name);
	if (v) { v->val = val; return; }
	if (vm->nvars < JS_MAX_VARS) {
		v = &vm->vars[vm->nvars++];
		snprintf(v->name, sizeof(v->name), "%s", name);
		v->val = val;
	}
}

static struct js_func *js_find_func(struct js_vm *vm, const char *name)
{
	for (int i = vm->nfuncs - 1; i >= 0; i--) {
		if (strcmp(vm->funcs[i].name, name) == 0) return &vm->funcs[i];
	}
	return NULL;
}

/* --- Parser state --- */
struct js_p {
	struct js_vm *vm;
	const char *s;
	const char *end;
};

static void js_skip(struct js_p *p)
{
	while (p->s < p->end) {
		char c = *p->s;
		if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { p->s++; continue; }
		if (c == '/' && p->s + 1 < p->end && p->s[1] == '/') {
			p->s += 2;
			while (p->s < p->end && *p->s != '\n') p->s++;
			continue;
		}
		if (c == '/' && p->s + 1 < p->end && p->s[1] == '*') {
			p->s += 2;
			while (p->s + 1 < p->end && !(p->s[0] == '*' && p->s[1] == '/')) p->s++;
			if (p->s + 1 < p->end) p->s += 2;
			else p->s = p->end;
			continue;
		}
		break;
	}
}

static bool js_is_id0(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$';
}

static bool js_is_id(char c)
{
	return js_is_id0(c) || (c >= '0' && c <= '9');
}

static bool js_peek_kw(struct js_p *p, const char *kw)
{
	js_skip(p);
	size_t n = strlen(kw);
	if (p->s + n > p->end || memcmp(p->s, kw, n) != 0) return false;
	if (p->s + n < p->end && js_is_id(p->s[n])) return false;
	return true;
}

static bool js_eat_kw(struct js_p *p, const char *kw)
{
	if (!js_peek_kw(p, kw)) return false;
	p->s += strlen(kw);
	return true;
}

static bool js_eat(struct js_p *p, char c)
{
	js_skip(p);
	if (p->s < p->end && *p->s == c) { p->s++; return true; }
	return false;
}

static bool js_eat2(struct js_p *p, char a, char b)
{
	js_skip(p);
	if (p->s + 1 < p->end && p->s[0] == a && p->s[1] == b) { p->s += 2; return true; }
	return false;
}

static bool js_read_id(struct js_p *p, char *out, size_t cap)
{
	js_skip(p);
	if (p->s >= p->end || !js_is_id0(*p->s)) return false;
	size_t n = 0;
	while (p->s < p->end && js_is_id(*p->s)) {
		if (n + 1 < cap) out[n++] = *p->s;
		p->s++;
	}
	out[n] = 0;
	return n > 0;
}

static struct js_val js_expr(struct js_p *p);
static void js_stmt(struct js_p *p, bool exec);

static void js_call_user(struct js_vm *vm, struct js_func *fn, struct js_val *args, int nargs, struct js_val *out)
{
	int saved_nvars = vm->nvars;
	for (int i = 0; i < fn->nparams; i++) {
		struct js_val av = (i < nargs) ? args[i] : js_null();
		if (vm->nvars < JS_MAX_VARS) {
			struct js_var *v = &vm->vars[vm->nvars++];
			snprintf(v->name, sizeof(v->name), "%s", fn->params[i]);
			v->val = av;
		}
	}
	bool prev_ret = vm->returned;
	struct js_val prev_rv = vm->ret_val;
	vm->returned = false;
	vm->ret_val = js_null();

	struct js_p sub = { vm, fn->body, fn->body + fn->body_len };
	while (sub.s < sub.end && !vm->returned && vm->steps < JS_MAX_STEPS) {
		js_skip(&sub);
		if (sub.s >= sub.end) break;
		js_stmt(&sub, true);
	}
	*out = vm->ret_val;
	vm->returned = prev_ret;
	vm->ret_val = prev_rv;
	vm->nvars = saved_nvars;
}

static struct js_val js_primary(struct js_p *p)
{
	struct js_val ev = js_null();
	js_skip(p);
	if (p->s >= p->end) return js_null();

	if (*p->s == '(') {
		p->s++;
		ev = js_expr(p);
		js_eat(p, ')');
		goto postfix_chain;
	}
	if (*p->s == '[') {
		p->s++;
		ev = js_arr_new(p->vm);
		js_skip(p);
		if (!js_eat(p, ']')) {
			while (p->s < p->end && ++p->vm->steps < JS_MAX_STEPS) {
				const char *bef = p->s;
				struct js_val it = js_expr(p);
				if (ev.type == JS_ARR && ev.i >= 0 && ev.i < p->vm->narrs) {
					struct js_arr *a = &p->vm->arrs[ev.i];
					if (a->len < JS_ARR_CAP) a->items[a->len++] = it;
				}
				if (js_eat(p, ']')) break;
				if (!js_eat(p, ',')) {
					if (p->s == bef) p->s++;
					else { js_eat(p, ']'); break; }
				}
			}
		}
		goto postfix_chain;
	}
	if (*p->s == '"' || *p->s == '\'' || *p->s == '`') {
		char q = *p->s++;
		char buf[160];
		size_t n = 0;
		while (p->s < p->end && *p->s != q) {
			char c = *p->s++;
			if (c == '\\' && p->s < p->end) {
				char e = *p->s++;
				if (e == 'n') c = '\n';
				else if (e == 't') c = '\t';
				else c = e;
			}
			if (n + 1 < sizeof(buf)) buf[n++] = c;
		}
		if (p->s < p->end && *p->s == q) p->s++;
		buf[n] = 0;
		ev = js_str(buf);
		goto postfix_chain;
	}
	if (*p->s >= '0' && *p->s <= '9') {
		int64_t n = 0;
		while (p->s < p->end && *p->s >= '0' && *p->s <= '9') {
			n = n * 10 + (*p->s - '0');
			p->s++;
		}
		return js_int(n);
	}
	if (js_eat_kw(p, "true")) return js_bool(true);
	if (js_eat_kw(p, "false")) return js_bool(false);
	if (js_eat_kw(p, "null") || js_eat_kw(p, "undefined")) return js_null();
	if (js_eat_kw(p, "new")) {
		char cls[32];
		js_read_id(p, cls, sizeof(cls));
		struct js_val args[6];
		int nargs = 0;
		if (js_eat(p, '(')) {
			js_skip(p);
			if (!js_eat(p, ')')) {
				while (p->s < p->end && ++p->vm->steps < JS_MAX_STEPS) {
					const char *bef = p->s;
					struct js_val av = js_expr(p);
					if (nargs < 6) args[nargs++] = av;
					if (js_eat(p, ')')) break;
					if (!js_eat(p, ',')) {
						if (p->s == bef) p->s++;
						else { js_eat(p, ')'); break; }
					}
				}
			}
		}
		if (strcmp(cls, "Date") == 0) {
			if (nargs == 0) {
				time_t now = time(NULL);
				ev = js_date((int64_t)(now > 0 ? now : 0) * 1000LL);
			} else if (nargs == 1) {
				ev = js_date(js_to_int(args[0]));
			} else {
				int64_t y = js_to_int(args[0]);
				int64_t m = js_to_int(args[1]) + 1; /* JS month is 0-based */
				int64_t d = nargs >= 3 ? js_to_int(args[2]) : 1;
				int64_t hh = nargs >= 4 ? js_to_int(args[3]) : 0;
				int64_t mm = nargs >= 5 ? js_to_int(args[4]) : 0;
				int64_t ss = nargs >= 6 ? js_to_int(args[5]) : 0;
				while (m > 12) { m -= 12; y++; }
				while (m < 1) { m += 12; y--; }
				int64_t secs = js_days_from_civil(y, m, d) * 86400LL + hh * 3600LL + mm * 60LL + ss;
				ev = js_date(secs * 1000LL);
			}
			goto postfix_chain;
		}
		return js_null();
	}

	char id[32];
	if (!js_read_id(p, id, sizeof(id))) return js_null();

	/* Builtin: document */
	if (strcmp(id, "document") == 0) {
		if (js_eat(p, '.')) {
			char prop[32];
			js_read_id(p, prop, sizeof(prop));
			if ((strcmp(prop, "getElementById") == 0 || strcmp(prop, "querySelector") == 0) &&
			    js_eat(p, '(')) {
				struct js_val arg = js_expr(p);
				js_eat(p, ')');
				char eid[64];
				js_to_str(p->vm, arg, eid, sizeof(eid));
				const char *ep = (eid[0] == '#' || eid[0] == '.') ? (eid + 1) : eid;
				ev = js_elem(ep);
				goto postfix_chain;
			}
			if (strcmp(prop, "createElement") == 0 && js_eat(p, '(')) {
				struct js_val arg = js_expr(p);
				js_eat(p, ')');
				char tag[24], new_id[32];
				new_id[0] = 0;
				js_to_str(p->vm, arg, tag, sizeof(tag));
				if (p->vm->host.create_elem &&
				    p->vm->host.create_elem(p->vm->host.ctx, tag, new_id, sizeof(new_id))) {
					ev = js_elem(new_id);
					goto postfix_chain;
				}
				return js_null();
			}
			if (strcmp(prop, "title") == 0) {
				if (js_eat(p, '=')) {
					struct js_val rv = js_expr(p);
					char tb[96];
					js_to_str(p->vm, rv, tb, sizeof(tb));
					if (p->vm->host.set_title) p->vm->host.set_title(p->vm->host.ctx, tb);
					return rv;
				}
				return js_str("");
			}
		}
		return js_null();
	}

	/* Builtin: localStorage */
	if (strcmp(id, "localStorage") == 0 && js_eat(p, '.')) {
		char m[32];
		js_read_id(p, m, sizeof(m));
		if (js_eat(p, '(')) {
			struct js_val a = js_null(), b = js_null();
			if (!js_eat(p, ')')) {
				a = js_expr(p);
				if (js_eat(p, ',')) b = js_expr(p);
				js_eat(p, ')');
			}
			char ks[48], vs[160];
			js_to_str(p->vm, a, ks, sizeof(ks));
			js_to_str(p->vm, b, vs, sizeof(vs));
			if (strcmp(m, "setItem") == 0 && p->vm->host.storage_set) {
				p->vm->host.storage_set(p->vm->host.ctx, ks, vs);
				return js_null();
			}
			if (strcmp(m, "getItem") == 0 && p->vm->host.storage_get) {
				char out[160]; out[0] = 0;
				if (p->vm->host.storage_get(p->vm->host.ctx, ks, out, sizeof(out)))
					return js_str(out);
				return js_null();
			}
			if (strcmp(m, "removeItem") == 0 && p->vm->host.storage_del) {
				p->vm->host.storage_del(p->vm->host.ctx, ks);
				return js_null();
			}
			if (strcmp(m, "clear") == 0 && p->vm->host.storage_clr) {
				p->vm->host.storage_clr(p->vm->host.ctx);
				return js_null();
			}
		}
		return js_null();
	}

	/* Builtin: console */
	if (strcmp(id, "console") == 0 && js_eat(p, '.')) {
		char m[32];
		js_read_id(p, m, sizeof(m));
		if (js_eat(p, '(')) {
			char line[160];
			line[0] = 0;
			int first = 1;
			while (p->s < p->end && !js_eat(p, ')') && ++p->vm->steps < JS_MAX_STEPS) {
				const char *bef = p->s;
				if (!first) js_eat(p, ',');
				struct js_val av = js_expr(p);
				char tmp[128];
				js_to_str(p->vm, av, tmp, sizeof(tmp));
				size_t l = strlen(line);
				snprintf(line + l, sizeof(line) - l, "%s%s", first ? "" : " ", tmp);
				first = 0;
				if (p->s == bef && p->s < p->end) p->s++;
			}
			if (p->vm->host.on_log) p->vm->host.on_log(p->vm->host.ctx, line);
		}
		return js_null();
	}

	/* Builtin: Math */
	if (strcmp(id, "Math") == 0 && js_eat(p, '.')) {
		char m[32];
		js_read_id(p, m, sizeof(m));
		if (js_eat(p, '(')) {
			struct js_val a = js_expr(p);
			struct js_val b = js_eat(p, ',') ? js_expr(p) : js_int(0);
			js_eat(p, ')');
			int64_t ia = js_to_int(a), ib = js_to_int(b);
			if (strcmp(m, "abs") == 0) return js_int(ia < 0 ? -ia : ia);
			if (strcmp(m, "min") == 0) return js_int(ia < ib ? ia : ib);
			if (strcmp(m, "max") == 0) return js_int(ia > ib ? ia : ib);
			if (strcmp(m, "floor") == 0 || strcmp(m, "ceil") == 0 ||
			    strcmp(m, "round") == 0 || strcmp(m, "trunc") == 0)
				return js_int(ia);
		}
		return js_int(0);
	}

	/* Function call */
	if (js_eat(p, '(')) {
		struct js_val args[4];
		int nargs = 0;
		js_skip(p);
		if (!js_eat(p, ')')) {
			while (p->s < p->end && ++p->vm->steps < JS_MAX_STEPS) {
				const char *bef = p->s;
				struct js_val av = js_expr(p);
				if (nargs < 4) args[nargs++] = av;
				if (js_eat(p, ')')) break;
				if (!js_eat(p, ',')) {
					if (p->s == bef) p->s++;
					else { js_eat(p, ')'); break; }
				}
			}
		}
		if (strcmp(id, "parseInt") == 0) return nargs ? js_int(js_to_int(args[0])) : js_int(0);
		if (strcmp(id, "String") == 0) {
			char sb[160];
			if (nargs) js_to_str(p->vm, args[0], sb, sizeof(sb)); else sb[0] = 0;
			ev = js_str(sb);
			goto postfix_chain;
		}
		if (strcmp(id, "alert") == 0) {
			char sb[160];
			if (nargs) js_to_str(p->vm, args[0], sb, sizeof(sb)); else sb[0] = 0;
			if (p->vm->host.on_log) p->vm->host.on_log(p->vm->host.ctx, sb);
			return js_null();
		}
		if (strcmp(id, "fetch") == 0 || strcmp(id, "fetchText") == 0) {
			char url[160], body[160];
			body[0] = 0;
			if (nargs) js_to_str(p->vm, args[0], url, sizeof(url)); else url[0] = 0;
			if (url[0] && p->vm->host.http_fetch)
				p->vm->host.http_fetch(p->vm->host.ctx, url, body, sizeof(body));
			ev = js_str(body);
			goto postfix_chain;
		}
		struct js_func *fn = js_find_func(p->vm, id);
		if (fn) {
			ev = js_null();
			js_call_user(p->vm, fn, args, nargs, &ev);
			goto postfix_chain;
		}
		return js_null();
	}

	/* Postfix ++ / -- */
	if (js_eat2(p, '+', '+')) {
		struct js_var *v = js_find_var(p->vm, id);
		int32_t old = v ? js_to_int(v->val) : 0;
		js_set_var(p->vm, id, js_int(old + 1));
		return js_int(old);
	}
	if (js_eat2(p, '-', '-')) {
		struct js_var *v = js_find_var(p->vm, id);
		int32_t old = v ? js_to_int(v->val) : 0;
		js_set_var(p->vm, id, js_int(old - 1));
		return js_int(old);
	}

	/* Variable lookup */
	struct js_var *vr = js_find_var(p->vm, id);
	ev = vr ? vr->val : js_null();

	/* Check variable assignment before postfix chaining when directly followed by = / += / -= */
	if (js_eat2(p, '+', '=')) {
		struct js_val rv = js_expr(p);
		struct js_val res;
		if (ev.type == JS_STR || rv.type == JS_STR) {
			char a[160], b[160], out[160];
			js_to_str(p->vm, ev, a, sizeof(a));
			js_to_str(p->vm, rv, b, sizeof(b));
			snprintf(out, sizeof(out), "%s%s", a, b);
			res = js_str(out);
		} else {
			res = js_int(js_to_int(ev) + js_to_int(rv));
		}
		js_set_var(p->vm, id, res);
		return res;
	}
	if (js_eat2(p, '-', '=')) {
		struct js_val rv = js_expr(p);
		struct js_val res = js_int(js_to_int(ev) - js_to_int(rv));
		js_set_var(p->vm, id, res);
		return res;
	}
	js_skip(p);
	if (p->s < p->end && *p->s == '=' && (p->s + 1 >= p->end || p->s[1] != '=')) {
		p->s++;
		struct js_val rv = js_expr(p);
		js_set_var(p->vm, id, rv);
		return rv;
	}

postfix_chain:
	for (;;) {
		if (ev.type == JS_ARR && ev.i >= 0 && ev.i < p->vm->narrs && js_eat(p, '[')) {
			struct js_val idxv = js_expr(p);
			js_eat(p, ']');
			int idx = (int)js_to_int(idxv);
			struct js_arr *arr = &p->vm->arrs[ev.i];
			js_skip(p);
			if (p->s < p->end && *p->s == '=' && (p->s + 1 >= p->end || p->s[1] != '=')) {
				p->s++;
				struct js_val rv = js_expr(p);
				if (idx >= 0 && idx < JS_ARR_CAP) {
					arr->items[idx] = rv;
					if (idx >= arr->len) arr->len = idx + 1;
				}
				return rv;
			}
			ev = (idx >= 0 && idx < arr->len) ? arr->items[idx] : js_null();
			continue;
		}
		if (!js_eat(p, '.')) break;
		char prop[32];
		if (!js_read_id(p, prop, sizeof(prop))) break;

		if (ev.type == JS_ELEM) {
			if (strcmp(prop, "textContent") == 0 || strcmp(prop, "innerText") == 0 ||
			    strcmp(prop, "innerHTML") == 0) {
				if (js_eat(p, '=')) {
					struct js_val rv = js_expr(p);
					char tb[160];
					js_to_str(p->vm, rv, tb, sizeof(tb));
					if (p->vm->host.set_text) p->vm->host.set_text(p->vm->host.ctx, ev.s, tb);
					return rv;
				}
				char tb[160]; tb[0] = 0;
				if (p->vm->host.get_text) p->vm->host.get_text(p->vm->host.ctx, ev.s, tb, sizeof(tb));
				ev = js_str(tb);
				continue;
			}
			if (strcmp(prop, "value") == 0) {
				if (js_eat(p, '=')) {
					struct js_val rv = js_expr(p);
					char tb[160];
					js_to_str(p->vm, rv, tb, sizeof(tb));
					if (p->vm->host.set_value) p->vm->host.set_value(p->vm->host.ctx, ev.s, tb);
					return rv;
				}
				char tb[160]; tb[0] = 0;
				if (p->vm->host.get_value) p->vm->host.get_value(p->vm->host.ctx, ev.s, tb, sizeof(tb));
				ev = js_str(tb);
				continue;
			}
			if (strcmp(prop, "style") == 0 && js_eat(p, '.')) {
				char sprop[32];
				js_read_id(p, sprop, sizeof(sprop));
				if (js_eat(p, '=')) {
					struct js_val rv = js_expr(p);
					char tb[96];
					js_to_str(p->vm, rv, tb, sizeof(tb));
					if (p->vm->host.set_style) p->vm->host.set_style(p->vm->host.ctx, ev.s, sprop, tb);
					return rv;
				}
				ev = js_str("");
				continue;
			}
			if (strcmp(prop, "appendChild") == 0 && js_eat(p, '(')) {
				struct js_val child = js_expr(p);
				js_eat(p, ')');
				if (child.type == JS_ELEM && p->vm->host.append_child)
					p->vm->host.append_child(p->vm->host.ctx, ev.s, child.s);
				ev = child;
				continue;
			}
			if (strcmp(prop, "addEventListener") == 0 && js_eat(p, '(')) {
				struct js_val evtype = js_expr(p);
				js_eat(p, ',');
				js_skip(p);
				char fnname[32];
				fnname[0] = 0;
				js_read_id(p, fnname, sizeof(fnname));
				js_eat(p, ')');
				if (strcmp(evtype.s, "click") == 0 && fnname[0] && p->vm->host.add_click) {
					p->vm->host.add_click(p->vm->host.ctx, ev.s, fnname);
				}
				return js_null();
			}
			ev = js_null();
			continue;
		}

		if (ev.type == JS_DATE) {
			if (js_eat(p, '(')) js_eat(p, ')');
			int64_t days = ev.i / 86400000LL;
			int y = 1970, mo = 1, da = 1;
			js_civil_from_days(days, &y, &mo, &da);
			if (strcmp(prop, "getFullYear") == 0) { ev = js_int(y); continue; }
			if (strcmp(prop, "getMonth") == 0) { ev = js_int(mo - 1); continue; }
			if (strcmp(prop, "getDate") == 0) { ev = js_int(da); continue; }
			if (strcmp(prop, "getTime") == 0 || strcmp(prop, "valueOf") == 0) { ev = js_int(ev.i); continue; }
			ev = js_int(0);
			continue;
		}

		if (ev.type == JS_ARR && ev.i >= 0 && ev.i < p->vm->narrs) {
			struct js_arr *arr = &p->vm->arrs[ev.i];
			if (strcmp(prop, "length") == 0) { ev = js_int(arr->len); continue; }
			if (strcmp(prop, "push") == 0 && js_eat(p, '(')) {
				struct js_val it = js_expr(p);
				js_eat(p, ')');
				if (arr->len < JS_ARR_CAP) arr->items[arr->len++] = it;
				ev = js_int(arr->len);
				continue;
			}
			if (strcmp(prop, "join") == 0 && js_eat(p, '(')) {
				char sep[16]; sep[0] = ','; sep[1] = 0;
				if (!js_eat(p, ')')) {
					struct js_val sv = js_expr(p);
					js_to_str(p->vm, sv, sep, sizeof(sep));
					js_eat(p, ')');
				}
				char out[160]; out[0] = 0; size_t o = 0;
				for (int i = 0; i < arr->len && o + 2 < sizeof(out); i++) {
					char it[64];
					js_to_str(p->vm, arr->items[i], it, sizeof(it));
					int n = snprintf(out + o, sizeof(out) - o, "%s%s", i ? sep : "", it);
					if (n > 0) o += (size_t)n;
				}
				ev = js_str(out);
				continue;
			}
			ev = js_null();
			continue;
		}

		if (ev.type == JS_STR) {
			if (strcmp(prop, "length") == 0) { ev = js_int((int32_t)strlen(ev.s)); continue; }
			if (strcmp(prop, "text") == 0 && js_eat(p, '(')) { js_eat(p, ')'); continue; }
			if (strcmp(prop, "toUpperCase") == 0 && js_eat(p, '(')) {
				js_eat(p, ')');
				for (size_t k = 0; ev.s[k]; k++) ev.s[k] = (char)toupper((unsigned char)ev.s[k]);
				continue;
			}
			if (strcmp(prop, "toLowerCase") == 0 && js_eat(p, '(')) {
				js_eat(p, ')');
				for (size_t k = 0; ev.s[k]; k++) ev.s[k] = (char)tolower((unsigned char)ev.s[k]);
				continue;
			}
			if (strcmp(prop, "trim") == 0 && js_eat(p, '(')) {
				js_eat(p, ')');
				char *a = ev.s;
				while (*a == ' ' || *a == '\t' || *a == '\r' || *a == '\n') a++;
				size_t l = strlen(a);
				while (l > 0 && (a[l - 1] == ' ' || a[l - 1] == '\t' || a[l - 1] == '\r' || a[l - 1] == '\n')) l--;
				memmove(ev.s, a, l);
				ev.s[l] = 0;
				continue;
			}
			if ((strcmp(prop, "includes") == 0 || strcmp(prop, "indexOf") == 0) && js_eat(p, '(')) {
				struct js_val sub = js_expr(p);
				js_eat(p, ')');
				char sb[64];
				js_to_str(p->vm, sub, sb, sizeof(sb));
				char *f = strstr(ev.s, sb);
				if (strcmp(prop, "includes") == 0) ev = js_bool(f != NULL);
				else ev = js_int(f ? (int32_t)(f - ev.s) : -1);
				continue;
			}
			ev = js_null();
			continue;
		}
		break;
	}
	return ev;
}

static struct js_val js_unary(struct js_p *p)
{
	js_skip(p);
	if (js_eat(p, '!')) return js_bool(!js_truthy(js_unary(p)));
	if (js_eat(p, '-')) return js_int(-js_to_int(js_unary(p)));
	if (js_eat(p, '+')) return js_int(js_to_int(js_unary(p)));
	return js_primary(p);
}

static struct js_val js_mul(struct js_p *p)
{
	struct js_val a = js_unary(p);
	for (;;) {
		js_skip(p);
		if (js_eat(p, '*')) a = js_int(js_to_int(a) * js_to_int(js_unary(p)));
		else if (p->s < p->end && *p->s == '/' && (p->s + 1 >= p->end || (p->s[1] != '/' && p->s[1] != '*'))) {
			p->s++;
			int64_t d = js_to_int(js_unary(p));
			a = js_int(d ? js_to_int(a) / d : 0);
		} else if (js_eat(p, '%')) {
			int64_t d = js_to_int(js_unary(p));
			a = js_int(d ? js_to_int(a) % d : 0);
		} else break;
	}
	return a;
}

static struct js_val js_add(struct js_p *p)
{
	struct js_val a = js_mul(p);
	for (;;) {
		js_skip(p);
		if (p->s < p->end && *p->s == '+' && (p->s + 1 >= p->end || (p->s[1] != '+' && p->s[1] != '='))) {
			p->s++;
			struct js_val b = js_mul(p);
			if (a.type == JS_STR || b.type == JS_STR) {
				char sa[160], sb[160], out[160];
				js_to_str(p->vm, a, sa, sizeof(sa));
				js_to_str(p->vm, b, sb, sizeof(sb));
				snprintf(out, sizeof(out), "%s%s", sa, sb);
				a = js_str(out);
			} else {
				a = js_int(js_to_int(a) + js_to_int(b));
			}
		} else if (p->s < p->end && *p->s == '-' && (p->s + 1 >= p->end || (p->s[1] != '-' && p->s[1] != '='))) {
			p->s++;
			a = js_int(js_to_int(a) - js_to_int(js_mul(p)));
		} else break;
	}
	return a;
}

static struct js_val js_cmp(struct js_p *p)
{
	struct js_val a = js_add(p);
	for (;;) {
		if (js_eat2(p, '<', '=')) a = js_bool(js_to_int(a) <= js_to_int(js_add(p)));
		else if (js_eat2(p, '>', '=')) a = js_bool(js_to_int(a) >= js_to_int(js_add(p)));
		else if (js_eat(p, '<')) a = js_bool(js_to_int(a) < js_to_int(js_add(p)));
		else if (js_eat(p, '>')) a = js_bool(js_to_int(a) > js_to_int(js_add(p)));
		else break;
	}
	return a;
}

static struct js_val js_eq(struct js_p *p)
{
	struct js_val a = js_cmp(p);
	for (;;) {
		js_skip(p);
		if (p->s + 1 < p->end && p->s[0] == '=' && p->s[1] == '=') {
			p->s += (p->s + 2 < p->end && p->s[2] == '=') ? 3 : 2;
			struct js_val b = js_cmp(p);
			if (a.type == JS_STR && b.type == JS_STR) a = js_bool(strcmp(a.s, b.s) == 0);
			else a = js_bool(js_to_int(a) == js_to_int(b));
		} else if (p->s + 1 < p->end && p->s[0] == '!' && p->s[1] == '=') {
			p->s += (p->s + 2 < p->end && p->s[2] == '=') ? 3 : 2;
			struct js_val b = js_cmp(p);
			if (a.type == JS_STR && b.type == JS_STR) a = js_bool(strcmp(a.s, b.s) != 0);
			else a = js_bool(js_to_int(a) != js_to_int(b));
		} else break;
	}
	return a;
}

static struct js_val js_logic(struct js_p *p)
{
	struct js_val a = js_eq(p);
	for (;;) {
		if (js_eat2(p, '&', '&')) {
			struct js_val b = js_eq(p);
			a = js_truthy(a) ? b : js_bool(false);
		} else if (js_eat2(p, '|', '|')) {
			struct js_val b = js_eq(p);
			a = js_truthy(a) ? a : b;
		} else break;
	}
	return a;
}

static struct js_val js_expr(struct js_p *p)
{
	struct js_val a = js_logic(p);
	if (js_eat(p, '?')) {
		struct js_val t = js_expr(p);
		js_eat(p, ':');
		struct js_val f = js_expr(p);
		return js_truthy(a) ? t : f;
	}
	return a;
}

static void js_skip_block(struct js_p *p)
{
	js_skip(p);
	if (p->s < p->end && *p->s == '{') {
		int d = 1; p->s++;
		while (p->s < p->end && d > 0) {
			if (*p->s == '"' || *p->s == '\'' || *p->s == '`') {
				char q = *p->s++;
				while (p->s < p->end && *p->s != q) { if (*p->s == '\\' && p->s + 1 < p->end) p->s++; p->s++; }
				if (p->s < p->end) p->s++;
				continue;
			}
			if (*p->s == '{') d++;
			else if (*p->s == '}') d--;
			p->s++;
		}
		return;
	}
	while (p->s < p->end && *p->s != ';' && *p->s != '\n') p->s++;
	if (p->s < p->end && *p->s == ';') p->s++;
}

static void js_stmt(struct js_p *p, bool exec)
{
	if (++p->vm->steps >= JS_MAX_STEPS) return;
	js_skip(p);
	if (p->s >= p->end) return;
	if (js_eat(p, ';')) return;

	if (js_eat(p, '{')) {
		while (p->s < p->end && !js_eat(p, '}') && !p->vm->returned && p->vm->steps < JS_MAX_STEPS) {
			js_stmt(p, exec);
			js_skip(p);
		}
		return;
	}

	if (js_eat_kw(p, "function")) {
		char fname[32];
		js_read_id(p, fname, sizeof(fname));
		struct js_func fn;
		memset(&fn, 0, sizeof(fn));
		snprintf(fn.name, sizeof(fn.name), "%s", fname);
		if (js_eat(p, '(')) {
			while (p->s < p->end && !js_eat(p, ')') && ++p->vm->steps < JS_MAX_STEPS) {
				const char *bef = p->s;
				char pn[24];
				if (js_read_id(p, pn, sizeof(pn)) && fn.nparams < 4)
					snprintf(fn.params[fn.nparams++], 24, "%s", pn);
				js_eat(p, ',');
				if (p->s == bef && p->s < p->end) p->s++;
			}
		}
		js_skip(p);
		if (p->s < p->end && *p->s == '{') {
			const char *bstart = p->s + 1;
			js_skip_block(p);
			fn.body = bstart;
			fn.body_len = (p->s > bstart) ? (size_t)(p->s - bstart - 1) : 0;
			if (exec && fn.name[0] && p->vm->nfuncs < JS_MAX_FUNCS) {
				p->vm->funcs[p->vm->nfuncs++] = fn;
			}
		}
		return;
	}

	if (js_eat_kw(p, "var") || js_eat_kw(p, "let") || js_eat_kw(p, "const")) {
		char vname[32];
		if (js_read_id(p, vname, sizeof(vname))) {
			struct js_val v = js_null();
			if (js_eat(p, '=')) v = js_expr(p);
			if (exec) {
				js_set_var(p->vm, vname, v);
				p->vm->last_val = v;
				p->vm->has_last = true;
			}
		}
		js_eat(p, ';');
		return;
	}

	if (js_eat_kw(p, "return")) {
		struct js_val v = js_null();
		js_skip(p);
		if (p->s < p->end && *p->s != ';' && *p->s != '}') v = js_expr(p);
		js_eat(p, ';');
		if (exec) { p->vm->ret_val = v; p->vm->returned = true; }
		return;
	}

	if (js_eat_kw(p, "if")) {
		js_eat(p, '(');
		bool cond = exec ? js_truthy(js_expr(p)) : false;
		if (!exec) {
			int d = 1;
			while (p->s < p->end && d > 0) { if (*p->s == '(') d++; else if (*p->s == ')') d--; p->s++; }
		} else {
			js_eat(p, ')');
		}
		if (exec && cond) js_stmt(p, true);
		else js_skip_block(p);
		if (js_eat_kw(p, "else")) {
			if (exec && !cond) js_stmt(p, true);
			else js_skip_block(p);
		}
		return;
	}

	if (js_eat_kw(p, "while")) {
		js_eat(p, '(');
		const char *cpos = p->s;
		int d = 1;
		while (p->s < p->end && d > 0) { if (*p->s == '(') d++; else if (*p->s == ')') d--; p->s++; }
		const char *bpos = p->s;
		js_skip_block(p);
		const char *after = p->s;
		if (exec) {
			while (!p->vm->returned && p->vm->steps < JS_MAX_STEPS) {
				struct js_p cp = { p->vm, cpos, bpos - 1 };
				if (!js_truthy(js_expr(&cp))) break;
				struct js_p bp = { p->vm, bpos, after };
				js_stmt(&bp, true);
			}
		}
		p->s = after;
		return;
	}

	if (js_eat_kw(p, "for")) {
		js_eat(p, '(');
		if (exec) js_stmt(p, true);
		else { while (p->s < p->end && *p->s != ';') p->s++; js_eat(p, ';'); }
		const char *cpos = p->s;
		while (p->s < p->end && *p->s != ';') p->s++;
		const char *cend = p->s;
		js_eat(p, ';');
		const char *spos = p->s;
		int d = 1;
		while (p->s < p->end && d > 0) { if (*p->s == '(') d++; else if (*p->s == ')') d--; p->s++; }
		const char *send = p->s - 1;
		const char *bpos = p->s;
		js_skip_block(p);
		const char *after = p->s;
		if (exec) {
			while (!p->vm->returned && p->vm->steps < JS_MAX_STEPS) {
				if (cend > cpos) {
					struct js_p cp = { p->vm, cpos, cend };
					if (!js_truthy(js_expr(&cp))) break;
				}
				struct js_p bp = { p->vm, bpos, after };
				js_stmt(&bp, true);
				if (send > spos) {
					struct js_p sp = { p->vm, spos, send };
					js_expr(&sp);
				}
			}
		}
		p->s = after;
		return;
	}

	if (!exec) { js_skip_block(p); return; }
	const char *before = p->s;
	p->vm->last_val = js_expr(p);
	p->vm->has_last = true;
	js_eat(p, ';');
	if (p->s == before && p->s < p->end) p->s++;
}

static void js_eval(struct js_vm *vm, const char *code, size_t len)
{
	if (!vm || !code || !len) return;
	vm->steps = 0;
	vm->returned = false;
	vm->has_last = false;
	struct js_p p = { vm, code, code + len };
	while (p.s < p.end && !vm->returned && vm->steps < JS_MAX_STEPS) {
		js_skip(&p);
		if (p.s >= p.end) break;
		js_stmt(&p, true);
	}
}

#endif

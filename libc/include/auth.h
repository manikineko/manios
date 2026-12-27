/* auth.h -- passwords and the root account (ManiOS 1.0 Preview).
 *
 * ManiOS has one user. "root" is a password kept as a salted, iterated
 * SHA-256 hash in manios/etc/root.pw on the system disk; installing and
 * removing software, `passwd` and the installer ask for it, and `sudo`
 * asks once and then lets the commands that follow through for 5 minutes.
 * The kernel does not enforce this (any program can still open the disk):
 * it keeps the wrong hands off by accident and by habit, not a program
 * that means harm. With no root password set (a live CD, a fresh
 * install), nothing asks.
 *
 * Password lines are "sha256:SALT:HASH" (hex), what sshd, telnetd, ftpd
 * and the other servers read from their password files. */
#ifndef MANIOS_AUTH_H
#define MANIOS_AUTH_H

#include <stddef.h>

#define AUTH_LINE_MAX 160 /* room for a password line and its NUL */
#define AUTH_PW_MAX 128
#define AUTH_SUDO_SECONDS 300

/* "sha256:SALT:HASH" for pw into out (AUTH_LINE_MAX bytes). */
void auth_hash_password(const char *pw, char *out);
/* Whether pw is the password the line (with an optional "NAME:" first) holds. */
int auth_check_line(const char *line, const char *pw);
/* The same for the first line of file, or the line for NAME. 0 if there is no file. */
int auth_check_file(const char *file, const char *name, const char *pw);
/* Reads a line from the keyboard without echo (an ordinary line when the
 * input is not the console): 0 or -1 (end of input, ^C). */
int auth_read_secret(const char *prompt, char *buf, size_t size);

/* The root password's file ("/n/ata0p1/manios/etc/root.pw"), found on the first
 * writable disk with a manios directory; NULL when there is none. */
const char *auth_root_file(void);
int auth_have_root(void);
int auth_check_root(const char *pw);
int auth_set_root(const char *pw);
/* 1 when sudo's 5 minutes are running; 0 otherwise. auth_sudo_forget ends them. */
int auth_sudo_valid(void);
void auth_sudo_grant(void);
void auth_sudo_forget(void);
/* Lets the caller go on: 0 when no root password is set, when sudo is
 * running, or when the right password is typed (up to 3 tries); else -1.
 * `what` says what is being asked for ("install software"). */
int auth_require(const char *what);

#endif

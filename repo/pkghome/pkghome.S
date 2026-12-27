/*
 * PKGHOME.COM (1.0.2): the starter of a DOS package whose program must
 * run in its own directory. A pkg launcher starts DOS programs where
 * the shell is, so that `arj a X.ARJ FILE` works on the files there;
 * games such as GNU Chess and Eliza open their data files by bare name
 * and would not find them. tools/mkrepo.py puts this file in a package
 * whose recipe says "home": the command runs PKGHOME.COM, and the
 * launcher's `env PKGRUN=PROGRAM` names the program to start.
 *
 * It takes its own directory from the program path DOS puts after the
 * environment, selects that drive and directory, runs PKGRUN there with
 * INT 21h AX=4B00h (passing the command tail and the default FCBs on),
 * and exits with the program's exit code. 8086 code: it runs wherever
 * the package does (dosrun has had EXEC since 0.26.0).
 */
	.code16
	.section .text
	.globl _start

#define PROG	0x0A00	/* the program's name, copied from PKGRUN */
#define PATH	0x0B00	/* this file's path, then its directory */
#define PBLOCK	0x0C00	/* the EXEC parameter block */
#define STACK	0x0FF0	/* inside the 4 KiB kept below */

_start:
	movw $STACK, %sp
	movb $0, PROG
	movb $0x4A, %ah                 /* keep 4 KiB; the rest is the program's */
	movw $0x100, %bx
	int $0x21

	/* Find PKGRUN= in the environment. */
	movw 0x2C, %ax
	movw %ax, %es
	xorw %di, %di
next:	cmpb $0, %es:(%di)
	je envend
	movw $key, %si
	movw %di, %bx
compare:
	movb (%si), %al
	orb %al, %al
	jz match
	cmpb %es:(%bx), %al
	jne skip
	incw %si
	incw %bx
	jmp compare
match:	pushw %di
	movw $PROG, %di
	movw %bx, %si
1:	movb %es:(%si), %al
	movb %al, (%di)
	incw %si
	incw %di
	orb %al, %al
	jnz 1b
	popw %di
skip:	cmpb $0, %es:(%di)
	je 2f
	incw %di
	jmp skip
2:	incw %di
	jmp next

	/* After the final NUL: a count word, then this file's path. Copy it,
	 * remembering where its last backslash ends. */
envend:	addw $3, %di
	movw %di, %si
	movw $PATH, %di
	xorw %dx, %dx
1:	movb %es:(%si), %al
	movb %al, (%di)
	incw %si
	incw %di
	cmpb $0x5C, %al
	jne 2f
	movw %di, %dx
2:	orb %al, %al
	jnz 1b

	pushw %cs
	popw %es
	cmpb $0, PROG
	je fail
	orw %dx, %dx
	jz run                          /* no directory in the path */
	movw %dx, %bx
	movb $0, (%bx)                  /* "C:\DIR\" */
	decw %bx
	cmpw $PATH + 2, %bx             /* a drive's root keeps its backslash */
	je 1f
	movb $0, (%bx)                  /* "C:\DIR" */
1:	cmpb $0x3A, PATH + 1             /* "C:..." */
	jne 2f
	movb PATH, %dl                  /* select the drive */
	andb $0xDF, %dl
	subb $0x41, %dl                 /* 'A' */
	movb $0x0E, %ah
	int $0x21
2:	movw $PATH, %dx                 /* and the directory */
	movb $0x3B, %ah
	int $0x21
	jc fail

run:	movw $0, PBLOCK                 /* the program gets a copy of this environment */
	movw $0x80, PBLOCK + 2          /* our command tail */
	movw %cs, PBLOCK + 4
	movw $0x5C, PBLOCK + 6          /* and default FCBs */
	movw %cs, PBLOCK + 8
	movw $0x6C, PBLOCK + 10
	movw %cs, PBLOCK + 12
	movw $PROG, %dx
	movw $PBLOCK, %bx
	movw $0x4B00, %ax
	int $0x21
	movw %cs, %bx                   /* as after any EXEC: our segments again */
	movw %bx, %ss                   /* (MOVs leave the carry flag alone) */
	movw $STACK, %sp
	movw %bx, %ds
	movw %bx, %es
	jc fail
	movb $0x4D, %ah                 /* the program's exit code */
	int $0x21
	movb $0x4C, %ah
	int $0x21

fail:	movw $message, %dx
	movb $0x09, %ah
	int $0x21
	movw $0x4C01, %ax
	int $0x21

key:	.asciz "PKGRUN="
message:
	.ascii "PKGHOME: cannot start the program named by PKGRUN\r\n$"

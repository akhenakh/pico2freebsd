/* Tiny flat Thumb program installed as /bin/hello and loaded by execve. */
	.syntax unified
	.thumb
	.text
	.align 2
	.global _start
	.thumb_func
_start:
	movs	r0, #1
	adr	r1, msg
	movs	r2, #43
	movs	r7, #4
	svc	#0
	movs	r0, #0
	movs	r7, #1
	svc	#0
1:	b	1b
	.align 2
msg:
	.ascii "userland: hello from /bin/hello via execve\n"
msgend:

/* layout-test padding for #1673: 2048 bytes of zeros in .text, never executed; linked just before syscall.c.obj */
	.section .text
	.balign 32
	.globl layout_test_pad_1673
layout_test_pad_1673:
	.space 2048

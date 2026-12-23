/*
 * The entry of the trial's kernel file and the one place all its absent names lead to. Nothing of it is run: the file is
 * made to see that it can be laid out.
 */
	.abiversion 2
	.section "__TEXT_EXEC,__text", "ax", @progbits
	.globl	_start
	.type	_start, @function
_start:
	lis	%r2, .TOC.@highest
	ori	%r2, %r2, .TOC.@higher
	sldi	%r2, %r2, 32
	oris	%r2, %r2, .TOC.@high
	ori	%r2, %r2, .TOC.@l
	b	.
	.size	_start, . - _start

	.globl	trial_absent
	.type	trial_absent, @function
trial_absent:
	trap
	b	.
	.size	trial_absent, . - trial_absent

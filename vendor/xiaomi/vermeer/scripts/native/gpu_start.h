// SPDX-License-Identifier: GPL-2.0-only
/* Same freestanding bionic entry as the board's AOD client. */
static int run(int argc, char **argv, char **env)
{
	(void)env;
	return main(argc, argv);
}

extern void __libc_init(void *, void *, typeof(run) *, const void *);
static void __attribute__((used)) start(void *args)
{
	static void *const arrays[4];

	__libc_init(args, NULL, run, arrays);
}
__asm__(".text\n.global _start\n_start:\nmov x0, sp\nb start");

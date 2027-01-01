// SPDX-License-Identifier: GPL-2.0-only
/*
 * Included after the private, renamed OS4 adapter by scripts/clvk.py.
 * Each process uses exactly one ABI. The direct caller must remain visible
 * to opencl_mfsr.c, including for functions with stack arguments.
 */
extern unsigned int getuid(void);
extern const char *getprogname(void);
extern char *strrchr(const char *, int);

#define AID_CAMERASERVER 1047

/* Preserve x0..x7, the incoming stack and LR across every dispatch. */
#define ENTRY(index, name, fallback)                                        \
	__asm__(".text\n.p2align 2\n.global " #name "\n.type " #name ",%function\n" \
		#name ":\n bti c\n adrp x16, targets\n"                     \
		"add x16, x16, :lo12:targets\n ldr x16, [x16, #8*" #index "]\n" \
		"br x16\n.size " #name ", .-" #name "\n");
#include "entries.inc"
#undef ENTRY

/* The adapter is usable during recursive linker initialization. */
static void *targets[] __attribute__((used)) = {
#define ENTRY(index, name, fallback) [index] = (void *)camera_##name,
#include "entries.inc"
#undef ENTRY
};

static cl_int unsupported(void)
{
	return CL_INVALID_OPERATION;
}

static void *unsupported_handle(void)
{
	return NULL;
}

static cl_int no_icd(cl_uint n, void **ids, cl_uint *count)
{
	if (count)
		*count = 0;
	return CL_PLATFORM_NOT_FOUND_KHR;
}

/* Resolve only the sibling DSO of this adapter. Never search app paths. */
static void *load_clvk(void)
{
	struct dl_info info = {0};
	char path[4096];
	const char *slash;
	size_t dir;

	if (!dladdr((void *)load_clvk, &info) || !info.dli_fname || info.dli_fname[0] != '/')
		return NULL;
	slash = strrchr(info.dli_fname, '/');
	dir = slash - info.dli_fname + 1;
	if (dir > sizeof(path) - sizeof("libclvk.so"))
		return NULL;
	memcpy(path, info.dli_fname, dir);
	memcpy(path + dir, "libclvk.so", sizeof("libclvk.so"));
	return dlopen(path, RTLD_NOW);
}

__attribute__((constructor)) static void select_backend(void)
{
	const char *prog = getprogname();
	void *next[sizeof(targets) / sizeof(targets[0])];
	void *lib;
	void *(*extension)(const char *);

	/* The camera's binary programs and CHI nodes require the OS4 adapter. */
	if (getuid() == AID_CAMERASERVER || (prog && !strcmp(prog, "com.android.camera")) ||
	    !kgsl_missing())
		return;
	lib = load_clvk();
	if (!lib)
		return;
	extension = dlsym(lib, "clGetExtensionFunctionAddress");
	if (!extension)
		return;
	/* Never pass a clvk object to libCB, even for vendor-only entry points.
	 * Require every core entry before publishing the table. */
#define ENTRY(index, name, fallback)                         \
	do {                                                 \
		next[index] = dlsym(lib, #name);             \
		if (!next[index])                            \
			next[index] = (void *)(fallback);    \
		if (!next[index])                            \
			return;                              \
	} while (0);
#include "entries.inc"
#undef ENTRY
	memcpy(targets, next, sizeof(next));
}

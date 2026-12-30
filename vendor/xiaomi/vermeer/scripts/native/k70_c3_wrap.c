static int k70_starts_with_ld_preload(const char *s) {
    static const char p[] = "LD_PRELOAD=";
    for (int i = 0; i < 11; i++) {
        if (s[i] != p[i])
            return 0;
    }
    return 1;
}

static long k70_execve(const char *path, char *const argv[], char *const envp[]) {
    register long x8 __asm__("x8") = 221; /* __NR_execve */
    register long x0 __asm__("x0") = (long)path;
    register long x1 __asm__("x1") = (long)argv;
    register long x2 __asm__("x2") = (long)envp;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8) : "memory");
    return x0;
}

__attribute__((noreturn)) static void k70_exit(int code) {
    register long x8 __asm__("x8") = 94; /* __NR_exit_group */
    register long x0 __asm__("x0") = code;
    __asm__ volatile("svc #0" : : "r"(x0), "r"(x8) : "memory");
    __builtin_unreachable();
}

void k70_main(unsigned long *sp) {
    int argc = (int)sp[0];
    char **argv = (char **)(sp + 1);
    char **env_in = argv + argc + 1;
    char *envp[128];
    int n = 0;
    for (int i = 0; env_in[i] && n < 126; i++) {
        if (k70_starts_with_ld_preload(env_in[i]))
            continue;
        envp[n++] = env_in[i];
    }
    envp[n++] = "LD_PRELOAD=/vendor/vm-system/libk70_c3_shim.so";
    envp[n] = (char *)0;
    char *nargv[32];
    int a = 0;
    nargv[a++] = "/vendor/bin/hw/vendor.qti.hardware.display.composer-service";
    for (int i = 1; i < argc && a < 31; i++)
        nargv[a++] = argv[i];
    nargv[a] = (char *)0;
    k70_execve(nargv[0], nargv, envp);
    k70_exit(127);
}

__attribute__((naked)) void _start(void) {
    __asm__ volatile(
        "mov x0, sp\n"
        "bl k70_main\n"
    );
}

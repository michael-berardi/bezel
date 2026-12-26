/* Test only: Wine's launcher at a fixed address. qemu-i386 loads Debian's, which has none, at 0x400000,
   where setup programs have to be. It does what Debian's does: load ntdll.so and hand over. */
extern void *dlopen(const char *, int);
extern void *dlsym(void *, const char *);
extern char *dlerror(void);
extern int printf(const char *, ...);
extern char **environ;
int main(int argc, char **argv) {
    void *nt = dlopen("/usr/lib/i386-linux-gnu/wine/i386-unix/ntdll.so", 2 /* RTLD_NOW */);
    void (*run)(int, char **, char **) = nt ? dlsym(nt, "__wine_main") : 0;
    if (!run) { printf("wine: %s\n", dlerror()); return 1; }
    run(argc, argv, environ);
    return 1;
}

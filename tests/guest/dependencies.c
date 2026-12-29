typedef unsigned long word;
struct dl_info { const char *file; void *base; const char *symbol; void *address; };
extern int branch(void), puts(const char *), strcmp(const char *, const char *);
extern int atexit(void (*)(void));
extern void *dlopen(const char *, int), *dlsym(void *, const char *);
extern const char *dlerror(void);
extern int dlclose(void *), dladdr(const void *, struct dl_info *);
extern unsigned _dyld_image_count(void);
extern void *_dyld_get_image_header(unsigned);
extern long _dyld_get_image_vmaddr_slide(unsigned);
extern const char *_dyld_get_image_name(unsigned);
extern void _dyld_register_func_for_add_image(void (*)(void *, long));
extern int _NSGetExecutablePath(char *, unsigned *);
extern int *_NSGetArgc(void);
extern char ***_NSGetArgv(void), ***_NSGetEnviron(void);
static int ctor, callbacks;
static void bye(void) { puts("bye"); }
static void notify(void *header, long slide) {
    if (header && (callbacks == 0 || slide == (long)header)) ++callbacks;
}
__attribute__((constructor)) static void init(int argc, char **argv) {
    if (argc == 2 && argv && argv[1][0] == 'x') ctor = branch();
    puts("main init");
}
int main(int argc, char **argv, char **envp) {
    if (ctor != 26 || branch() != 26) return 1;
    if (*_NSGetArgc() != argc || *_NSGetArgv() != argv || *_NSGetEnviron() != envp) return 2;
    char path[4096];
    unsigned n = 0;
    if (_NSGetExecutablePath(0, &n) != -1 || n > sizeof path ||
        _NSGetExecutablePath(path, &n) || strcmp(path, _dyld_get_image_name(0))) return 3;
    if (_dyld_image_count() != 3 || _dyld_get_image_header(3) ||
        _dyld_get_image_vmaddr_slide(0) || !_dyld_get_image_vmaddr_slide(1)) return 4;
    _dyld_register_func_for_add_image(notify);
    if (callbacks != 3) return 5;
    void *h = dlopen("@rpath/libbranch.dylib", 2);
    if (!h || h != _dyld_get_image_header(1)) return 6;
    int (*fn)(int) = dlsym(h, "leaf");
    if (!fn || fn(29) != 42 || dlsym((void *)-2, "leaf") != fn) return 7;
    struct dl_info info;
    if (!dladdr(fn, &info) || info.base != _dyld_get_image_header(2) ||
        strcmp(info.symbol, "leaf") || info.address != fn) return 8;
    if (dlsym(h, "not_a_symbol") || !dlerror() || dlerror() || dlclose(h)) return 9;
    if (dlopen("@loader_path/invalid.dylib", 2) || !dlerror() || _dyld_image_count() != 3)
        return 10;
    void *plugin = dlopen("@loader_path/plugins/extra.dylib", 6);
    if (!plugin || _dyld_image_count() != 4 || callbacks != 4) return 11;
    int (*extra)(int) = dlsym(plugin, "extra");
    if (!extra || extra(16) != 42 || dlsym((void *)-2, "extra") || dlclose(plugin)) return 12;
    if (atexit(bye)) return 13;
    puts("main");
    return 0;
}

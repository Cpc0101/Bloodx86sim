// Standalone sanitizer harness only. The embedding library cannot release
// the embedding application's process-wide font resources. Here the guest
// and its threads have exited and the process owns the only font client.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stddef.h>

__attribute__((destructor)) static void font_cleanup(void) {
    void *p = dlopen("libpangocairo-1.0.so.0", RTLD_NOW | RTLD_NOLOAD);
    if (!p) return;
    void (*drop)(void *) = dlsym(p, "pango_cairo_font_map_set_default");
    void (*finish)(void) = dlsym(p, "FcFini");
    if (drop && finish) {
        drop(NULL);
        finish();
    }
    dlclose(p);
}

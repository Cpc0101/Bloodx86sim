#ifndef BX_ARM64HOST_H
#define BX_ARM64HOST_H

// Public ABI used by Darling's x86_64 Mach-O arm64host and our ELF launcher.
// The dynamic loader handle and symbol lookup functions belong to Darwin.
#ifdef __cplusplus
extern "C" {
#endif

struct bx_dl_info {
    const char *image_path;
    void *image_base;
    const char *symbol;
    void *address;
};

struct bx_darwin_api {
    unsigned version;
    void *(*open)(const char *, int);
    void *(*symbol)(void *, const char *);
    int (*address)(const void *, struct bx_dl_info *);
    int *(*error)(void);
};

int a64_host_main(int argc, char **argv, char **envp, char **apple,
                  const struct bx_darwin_api *api);

#ifdef __cplusplus
}
#endif
#endif

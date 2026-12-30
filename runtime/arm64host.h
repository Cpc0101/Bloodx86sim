#ifndef BX_ARM64HOST_H
#define BX_ARM64HOST_H
#include <stdint.h>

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

// Native SysV helpers. The fn and stack arguments must be trusted ELF
// process addresses. The caller owns all arrays and the alternate stack.
struct bx_native_result { uint64_t rax, rdx, xmm0, xmm1; };
void a64_ncall(const void *fn, const uint64_t words[16], const uint64_t fp[8],
               struct bx_native_result *result);
void a64_call_on_stack(void (*fn)(void *), void *arg, void *stack_top);

// The optional host callback runs on the initializing thread between guest
// constructors and main. Return zero to proceed, or 1..255 to stop. Only
// during that callback can the host look up Mach-O symbols (with their
// leading underscore), enter an ARM64 routine, or request a thread dump.
int bloodx86_arm64host_run(int argc, char **argv, char **envp, char **apple,
                         const struct bx_darwin_api *api, int (*ready)(void *), void *context);
uint64_t bloodx86_guest_address(const char *macho_name);
int bloodx86_guest_invoke(uint64_t pc, const uint64_t words[8], const uint64_t fp[8],
                          struct bx_native_result *result);
// Assembly-only entry. r10 = guest PC, other registers as in SysV.
// Prefer bloodx86_guest_invoke from C, which also returns an error code.
void a64_tramp_entry(void);
int a64_gbt_dump(void);
extern const uint64_t x86sim_a64_key_scheme;
extern const uint64_t x86sim_a64_dyld_patches;

#ifdef __cplusplus
}
#endif
#endif

#ifndef BX_DIAGNOSTICS_H
#define BX_DIAGNOSTICS_H
#include <stdio.h>

struct bx_process;

// Call with the task gate held. These use guest virtual addresses only.
void bx_guest_stacks(struct bx_process *active, FILE *out);
void bx_guest_images(struct bx_process *active, FILE *out);
#endif

#ifndef BX_SYS_WAIT_H
#define BX_SYS_WAIT_H
#include <sys/types.h>
#define WNOHANG 1
#define WIFEXITED(s) (((s) & 0x7f) == 0)
#define WEXITSTATUS(s) (((s) >> 8) & 0xff)
#define WIFSIGNALED(s) (((unsigned)((s) & 0x7f)-1u) < 126u)
#define WTERMSIG(s) ((s) & 0x7f)
pid_t wait(int *);
pid_t waitpid(pid_t, int *, int);
#endif

#ifndef BX_UNISTD_H
#define BX_UNISTD_H
#include <sys/types.h>
#define STDIN_FILENO 0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2
#define F_OK 0
#define X_OK 1
#define W_OK 2
#define R_OK 4
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
int close(int);
ssize_t read(int, void *, size_t);
ssize_t write(int, const void *, size_t);
ssize_t pread(int, void *, size_t, off_t);
ssize_t pwrite(int, const void *, size_t, off_t);
off_t lseek(int, off_t, int);
int ftruncate(int, off_t);
int fsync(int);
int access(const char *, int);
int isatty(int);
int unlink(const char *);
int rmdir(const char *);
int dup(int);
int dup2(int, int);
int pipe(int [2]);
int usleep(unsigned);
unsigned sleep(unsigned);
pid_t getpid(void);
pid_t getppid(void);
pid_t fork(void);
int execv(const char *, char *const []);
int execve(const char *, char *const [], char *const []);
void _exit(int) __attribute__((noreturn));
#endif

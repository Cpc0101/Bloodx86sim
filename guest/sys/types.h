// Darwin arm64 widths used by the SDK-free guest interfaces.
#ifndef BX_SYS_TYPES_H
#define BX_SYS_TYPES_H
#include <stddef.h>
#include <stdint.h>
typedef int32_t pid_t;
typedef uint32_t uid_t;
typedef uint32_t gid_t;
typedef uint16_t mode_t;
typedef int64_t off_t;
typedef long ssize_t;
typedef uint32_t sigset_t;
#endif

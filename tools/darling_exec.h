#ifndef BX_DARLING_EXEC_H
#define BX_DARLING_EXEC_H

struct bx_option {
    const char *flag, *key, *value;
};

int bx_darling_exec(const char *prefix, int count, char **args,
                    const struct bx_option *options, const char *const *values);

#endif

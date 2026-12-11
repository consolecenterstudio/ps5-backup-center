#ifndef PBC_TEST_PS5_KERNEL_H
#define PBC_TEST_PS5_KERNEL_H
#include <stdint.h>
#include <sys/types.h>
uint64_t kernel_get_ucred_authid(pid_t);
void kernel_get_ucred_caps(pid_t, void *);
void kernel_set_ucred_authid(pid_t, uint64_t);
void kernel_set_ucred_caps(pid_t, const void *);
#endif

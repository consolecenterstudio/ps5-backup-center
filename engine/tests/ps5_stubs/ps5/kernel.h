#pragma once

#include <stdint.h>
#include <sys/types.h>

uint64_t kernel_get_ucred_authid(pid_t pid);
int kernel_get_ucred_caps(pid_t pid, uint8_t* caps);
int kernel_set_ucred_authid(pid_t pid, uint64_t authid);
int kernel_set_ucred_caps(pid_t pid, const uint8_t* caps);

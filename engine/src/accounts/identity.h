#ifndef PBC_ACCOUNT_IDENTITY_H
#define PBC_ACCOUNT_IDENTITY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum pbc_identity_status { PBC_ID_UNKNOWN = 0, PBC_ID_CONFIRMED_ZERO = 1, PBC_ID_NONZERO = 2 };
typedef struct {
    uint64_t account_id;
    int status;
    int read_result;
} pbc_account_identity;

/* Reads by raw local user ID. No name lookup, registry write, or activation. */
pbc_account_identity pbc_read_account_identity(const char* user_id);

#ifdef __cplusplus
}
#endif
#endif

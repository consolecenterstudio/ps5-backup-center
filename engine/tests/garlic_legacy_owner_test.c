#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

#if __has_include("accounts/identity.h")
#include "accounts/identity.h"
#define TEST_ACCOUNT_IDENTITY
#endif

struct test_statfs { char f_mntonname[1024]; };
static int test_statfs(const char*, struct test_statfs*);
static int test_open(const char*, int, ...);
static int test_stat(const char*, struct stat*);
static DIR* test_opendir(const char*);
static int test_mkdir(const char*, mode_t);
static int test_chmod(const char*, mode_t);
static int test_unlink(const char*);
static int test_setuid(uid_t);
static void test_sync(void);

#define PBCK_PS5
#define statfs test_statfs
#define open(...) test_open(__VA_ARGS__)
#define stat(...) test_stat(__VA_ARGS__)
#define opendir(...) test_opendir(__VA_ARGS__)
#define mkdir(...) test_mkdir(__VA_ARGS__)
#define chmod(...) test_chmod(__VA_ARGS__)
#define unlink(...) test_unlink(__VA_ARGS__)
#define setuid(...) test_setuid(__VA_ARGS__)
#define sync(...) test_sync(__VA_ARGS__)
#include "../src/saves/garlic_core.c"
#undef statfs
#undef open
#undef stat
#undef opendir
#undef mkdir
#undef chmod
#undef unlink
#undef setuid
#undef sync

static char fixture_root[1024], username_path[1200];
static int identity_state;
static unsigned installation_attempts, unmounts;
static void check(int ok, const char* why) { if (!ok) { fprintf(stderr, "%s\n", why); exit(1); } }
static int inside(const char* path) {
    const size_t n = strlen(fixture_root);
    return strncmp(path, fixture_root, n) == 0 && (path[n] == '/' || path[n] == 0);
}
static int test_open(const char* path, int flags, ...) {
    mode_t mode = 0600;
    if (flags & O_CREAT) { va_list args; va_start(args, flags); mode = va_arg(args, int); va_end(args); }
    if (strstr(path, "/username.dat")) return open(username_path, flags, mode);
    if (!inside(path)) { ++installation_attempts; errno = EACCES; return -1; }
    return open(path, flags, mode);
}
static int test_stat(const char* path, struct stat* state) {
    if (strcmp(path, TMP_KEY) == 0) { memset(state, 0, sizeof *state); state->st_mode = S_IFREG | 0600; state->st_size = 96; return 0; }
    if (!inside(path)) { ++installation_attempts; errno = ENOENT; return -1; }
    return stat(path, state);
}
static DIR* test_opendir(const char* path) { (void)path; errno = ENOENT; return NULL; }
static int test_mkdir(const char* path, mode_t mode) {
    if (!inside(path)) { ++installation_attempts; errno = EACCES; return -1; }
    return mkdir(path, mode);
}
static int test_chmod(const char* path, mode_t mode) {
    if (!inside(path)) { ++installation_attempts; errno = EACCES; return -1; }
    return chmod(path, mode);
}
static int test_unlink(const char* path) {
    if (!inside(path)) { ++installation_attempts; errno = EACCES; return -1; }
    return unlink(path);
}
static int test_statfs(const char* path, struct test_statfs* state) { (void)path; memset(state, 0, sizeof *state); return -1; }
static int test_setuid(uid_t user) { (void)user; return 0; }
static void test_sync(void) {}

uint64_t kernel_get_ucred_authid(pid_t pid) { (void)pid; return 0; }
#ifdef PBC_TEST_PS5_KERNEL_H
void kernel_get_ucred_caps(pid_t pid, void* caps) { (void)pid; memset(caps, 0, 16); }
void kernel_set_ucred_authid(pid_t pid, uint64_t id) { (void)pid; (void)id; }
void kernel_set_ucred_caps(pid_t pid, const void* caps) { (void)pid; (void)caps; }
#else
int kernel_get_ucred_caps(pid_t pid, uint8_t* caps) { (void)pid; memset(caps, 0, 16); return 0; }
int kernel_set_ucred_authid(pid_t pid, uint64_t id) { (void)pid; (void)id; return 0; }
int kernel_set_ucred_caps(pid_t pid, const uint8_t* caps) { (void)pid; (void)caps; return 0; }
#endif
int sceFsInitMountSaveDataOpt(MountOpt* opt) { (void)opt; return 0; }
int sceFsMountSaveData(MountOpt* opt, const char* path, const char* point, uint8_t* key) { (void)opt; (void)path; (void)point; (void)key; ++installation_attempts; return -1; }
int sceFsInitUmountSaveDataOpt(UmountOpt* opt) { (void)opt; return 0; }
int sceFsUmountSaveData(UmountOpt* opt, const char* point, int handle, int ignore) { (void)opt; (void)point; (void)handle; (void)ignore; ++unmounts; return 0; }
int sceFsTransactionSaveDataReadParam(const char* path, void* data, uint32_t size) { (void)path; (void)data; (void)size; return -1; }
int sceFsTransactionSaveDataWriteParam(const char* path, const void* data, uint32_t size) { (void)path; (void)data; (void)size; return -1; }
int sceSystemServiceGetAppIdOfRunningBigApp(void) { return 0; }
void sceLncUtilGetAppTitleId(unsigned int app, char* title) { (void)app; title[0] = 0; }
int sceUserServiceInitialize(const void* opt) { (void)opt; return 0; }
int sceUserServiceGetNpAccountId(int user, uint64_t* id) { (void)user; *id = identity_state == 2 ? 0 : 0x1234; return identity_state == 1 ? -1 : 0; }
int sceRegMgrGetStr(int key, char* text, size_t size) { (void)key; snprintf(text, size, "Fixture"); return 0; }
int sceRegMgrGetBin(int key, void* data, size_t size) {
    (void)key; uint64_t id = identity_state == 2 ? 0 : 0x1234;
    if (identity_state == 1 || size != sizeof id) return -1;
    memcpy(data, &id, size); return 0;
}
#ifdef TEST_ACCOUNT_IDENTITY
pbc_account_identity pbc_read_account_identity(const char* user) {
    (void)user; pbc_account_identity id = {0}; id.read_result = identity_state == 1 ? -1 : 0;
    id.status = identity_state == 1 ? PBC_ID_UNKNOWN : identity_state == 2 ? PBC_ID_CONFIRMED_ZERO : PBC_ID_NONZERO;
    id.account_id = identity_state == 2 ? 0 : 0x1234; return id;
}
#endif

static void write_sfo(const char* path) {
    const char* keys[] = {"ACCOUNT_ID", "PARAMS", "TITLE_ID", "SAVEDATA_DIRECTORY", "FORMAT"};
    const uint32_t sizes[] = {8, 1024, 10, 5, 4};
    unsigned char data[1600] = {0}; uint32_t key_at = 100, value_at, total;
    for (unsigned n = 0; n < 5; ++n) key_at += (uint32_t)strlen(keys[n]) + 1;
    value_at = key_at; key_at = 100; total = value_at;
    memcpy(data, "\0PSF", 4); uint32_t header[] = {0x101, 100, value_at, 5}; memcpy(data + 4, header, sizeof header);
    for (unsigned n = 0; n < 5; ++n) {
        unsigned char* entry = data + 20 + n * 16; uint16_t key = (uint16_t)(key_at - 100), type = 0x404;
        uint32_t offset = total - value_at;
        memcpy(entry, &key, 2); memcpy(entry + 2, &type, 2); memcpy(entry + 4, &sizes[n], 4); memcpy(entry + 8, &sizes[n], 4); memcpy(entry + 12, &offset, 4);
        strcpy((char*)data + key_at, keys[n]); key_at += (uint32_t)strlen(keys[n]) + 1;
        if (n == 0) { uint64_t account = 0x2222; memcpy(data + total, &account, 8); }
        if (n == 1) { uint32_t user = 2; memcpy(data + total + 4, &user, 4); memset(data + total + 8, 0xab, 32); }
        if (n == 2) memcpy(data + total, "CUSA00001", 10);
        if (n == 3) memcpy(data + total, "slot", 5);
        if (n == 4) memcpy(data + total, "obs", 4);
        total += sizes[n];
    }
    FILE* file = fopen(path, "wb"); check(file != NULL, "open private SFO fixture");
    check(fwrite(data, 1, total, file) == total && fclose(file) == 0, "write private SFO fixture");
}
int main(int argc, char** argv) {
    check(argc == 2 && strlen(argv[1]) < 800, "private ownership fixture root required");
    snprintf(fixture_root, sizeof fixture_root, "%s", argv[1]); check(mkdir(fixture_root, 0700) == 0, "create ownership fixture root");
    char directory[1200], path[1400]; snprintf(directory, sizeof directory, "%s/sce_sys", fixture_root);
    check(mkdir(directory, 0700) == 0, "create private SFO directory"); snprintf(path, sizeof path, "%s/param.sfo", directory);
    snprintf(username_path, sizeof username_path, "%s/username.dat", fixture_root);
    FILE* name = fopen(username_path, "wb"); check(name != NULL, "open username fixture"); check(fwrite("Fixture", 1, 7, name) == 7 && fclose(name) == 0, "write username fixture");
    for (identity_state = 0; identity_state < 3; ++identity_state) {
        write_sfo(path); installation_attempts = unmounts = 0;
        g_mounted = 1; g_enc_ps4 = 1; g_mount_real_sfo_len = 0;
        snprintf(g_mount_point, sizeof g_mount_point, "%s", fixture_root); snprintf(g_mounted_path, sizeof g_mounted_path, "%s/image", fixture_root);
        gc_finish_info result; char error[512] = {0};
        check(gc_import_finish("00000001", NULL, &result, error, sizeof error) < 0 && error[0] &&
            result.owner_result && !result.db_ok && unmounts == 0 && installation_attempts == 0,
            "legacy unknown, zero or incomplete PS4 ownership must stop before unmount or installation");
        g_mounted = 0; g_creds_saved = 0;
    }
    puts("production legacy owner reconstruction gate tests passed");
    return 0;
}

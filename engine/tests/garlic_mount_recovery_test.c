#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#if __has_include("accounts/identity.h")
#include "accounts/identity.h"
#define TEST_ACCOUNT_IDENTITY
#endif

struct test_statfs { char f_mntonname[1024]; };
static int test_stat(const char* path, struct stat* state);
static int test_statfs(const char* path, struct test_statfs* state);
static int test_unlink(const char* path);
static int test_open(const char* path, int flags, ...);
static int test_mkdir(const char* path, mode_t mode);
static int test_chmod(const char* path, mode_t mode);
static int test_setuid(uid_t uid);
static void test_sync(void);

// Compile the target branch itself; none of its filesystem or SDK operations reach a console.
#define PBCK_PS5
#define stat(...) test_stat(__VA_ARGS__)
#define statfs test_statfs
#define unlink(...) test_unlink(__VA_ARGS__)
#define open(...) test_open(__VA_ARGS__)
#define mkdir(...) test_mkdir(__VA_ARGS__)
#define chmod(...) test_chmod(__VA_ARGS__)
#define setuid(...) test_setuid(__VA_ARGS__)
#define sync(...) test_sync(__VA_ARGS__)
#include "../src/saves/garlic_core.c"
#undef stat
#undef statfs
#undef unlink
#undef open
#undef mkdir
#undef chmod
#undef setuid
#undef sync

static int stale_sd, stale_owner, stat_error, statfs_error, post_unmount_error, unmount_error, retain_mount;
static unsigned unmounts, removals, opens;

static void check(int ok, const char* why) {
    if (!ok) { fprintf(stderr, "%s\n", why); exit(1); }
}
static int test_stat(const char* path, struct stat* state) {
    if (strcmp(path, PBC_MNT_SD) != 0 && strcmp(path, PBC_MNT_OWNER) != 0) { errno = ENOENT; return -1; }
    if (stat_error) { errno = EACCES; return -1; }
    memset(state, 0, sizeof(*state)); state->st_mode = S_IFDIR | 0755; return 0;
}
static int test_statfs(const char* path, struct test_statfs* state) {
    if (statfs_error || (post_unmount_error && unmounts)) { errno = EIO; return -1; }
    const int mounted = strcmp(path, PBC_MNT_SD) == 0 ? stale_sd : stale_owner;
    memset(state, 0, sizeof(*state));
    snprintf(state->f_mntonname, sizeof state->f_mntonname, "%s", mounted ? path : "/data");
    return 0;
}
static int test_unlink(const char* path) {
    check(!stale_sd && !stale_owner, "working files removed while a retained mount is unresolved");
    check(strncmp(path, PBC_WORK "/", strlen(PBC_WORK) + 1) == 0, "cleanup left the working directory");
    ++removals; return 0;
}
static int test_open(const char* path, int flags, ...) { (void)path; (void)flags; ++opens; errno = ENOENT; return -1; }
static int test_mkdir(const char* path, mode_t mode) { (void)path; (void)mode; return 0; }
static int test_chmod(const char* path, mode_t mode) { (void)path; (void)mode; return 0; }
static int test_setuid(uid_t uid) { (void)uid; return 0; }
static void test_sync(void) {}

uint64_t kernel_get_ucred_authid(pid_t pid) { (void)pid; return 0; }
int kernel_get_ucred_caps(pid_t pid, uint8_t* caps) { (void)pid; memset(caps, 0, 16); return 0; }
int kernel_set_ucred_authid(pid_t pid, uint64_t authid) { (void)pid; (void)authid; return 0; }
int kernel_set_ucred_caps(pid_t pid, const uint8_t* caps) { (void)pid; (void)caps; return 0; }
int sceFsInitUmountSaveDataOpt(UmountOpt* opt) { (void)opt; return 0; }
int sceFsUmountSaveData(UmountOpt* opt, const char* path, int handle, int ignore) {
    (void)opt; (void)handle; (void)ignore; ++unmounts;
    if (unmount_error) return -17;
    if (!retain_mount) {
        if (strcmp(path, PBC_MNT_SD) == 0) stale_sd = 0;
        else if (strcmp(path, PBC_MNT_OWNER) == 0) stale_owner = 0;
        else check(0, "unexpected mount point");
    }
    return 0;
}
int sceFsInitMountSaveDataOpt(MountOpt* opt) { (void)opt; return 0; }
int sceFsMountSaveData(MountOpt* opt, const char* path, const char* mount, uint8_t* key) {
    (void)opt; (void)path; (void)mount; (void)key; check(0, "unexpected mount attempt"); return -1;
}
int sceFsTransactionSaveDataReadParam(const char* path, void* buf, uint32_t size) { (void)path; (void)buf; (void)size; return -1; }
int sceFsTransactionSaveDataWriteParam(const char* path, const void* buf, uint32_t size) { (void)path; (void)buf; (void)size; return -1; }
int sceRegMgrGetBin(int key, void* data, size_t size) { (void)key; (void)data; (void)size; return -1; }
int sceRegMgrGetStr(int key, char* data, size_t size) { (void)key; (void)data; (void)size; return -1; }
int sceUserServiceInitialize(const void* options) { (void)options; return 0; }
int sceUserServiceGetNpAccountId(int user, uint64_t* account) { (void)user; *account = 0; return -1; }
int sceSystemServiceGetAppIdOfRunningBigApp(void) { return 0; }
void sceLncUtilGetAppTitleId(unsigned int id, char* title) { (void)id; title[0] = 0; }
#if defined(TEST_ACCOUNT_IDENTITY)
pbc_account_identity pbc_read_account_identity(const char* uid) { (void)uid; pbc_account_identity identity = {0}; return identity; }
#endif

static void startup_failure(unsigned scenario) {
    stale_sd = scenario != 5; stale_owner = scenario == 5;
    stat_error = scenario == 1; statfs_error = scenario == 2; post_unmount_error = scenario == 3;
    retain_mount = scenario == 4; unmount_error = scenario == 0 || scenario == 5;
    gc_startup_cleanup();
    check(removals == 0, "failed startup must preserve every working file");
    const unsigned attempts = unmounts;
    gc_import_info imported; gc_mount_info mounted; char error[256];
    check(gc_import_encrypted("/fixture/sdimg_slot", NULL, 0, "00000001", &imported, error, sizeof error) < 0 &&
          strstr(error, "previous mount state is unknown") != NULL, "import must reject uncertain startup state");
    check(gc_mount_save("/fixture/sdimg_slot", &mounted, error, sizeof error) < 0 &&
          strstr(error, "previous mount state is unknown") != NULL, "inspection must reject uncertain startup state");
    check(gc_unmount() < 0 && removals == 0 && opens == 0, "caller cleanup cannot bypass startup uncertainty");
    if (!stat_error && !statfs_error && !post_unmount_error) check(unmounts > attempts, "failed startup must remain retryable");
    stat_error = statfs_error = post_unmount_error = unmount_error = retain_mount = 0;
    check(gc_unmount() == 0 && !stale_sd && !stale_owner && removals == 3, "successful retry confirms unmount before removing imports");
}
static void tracked_failure(void) {
    gc_startup_cleanup();
    check(unmounts == 0 && removals == 3, "unmounted startup needs no SDK unmount");
    removals = 0; stale_sd = 1; g_mounted = 1;
    snprintf(g_mount_point, sizeof g_mount_point, "%s", PBC_MNT_SD);
    snprintf(g_local_copy, sizeof g_local_copy, PBC_WORK "/sdimg_slot");
    snprintf(g_local_key, sizeof g_local_key, PBC_WORK "/slot.bin");
    unmount_error = 1;
    check(gc_unmount() < 0 && g_mounted && removals == 0, "tracked unmount failure preserves image and key");
    unmount_error = 0;
    check(gc_unmount() == 0 && !g_mounted && removals == 5, "tracked unmount retries and cleans only after success");
    check(gc_unmount() == 0, "repeated cleanup of a confirmed unmounted state is harmless");
}
int main(void) {
    // Each child starts with the production init_once static in its initial state.
    for (unsigned scenario = 0; scenario != 7; ++scenario) {
        const pid_t child = fork(); check(child >= 0, "fork mount-state fixture");
        if (child == 0) { if (scenario == 6) tracked_failure(); else startup_failure(scenario); _exit(0); }
        int status = 0;
        check(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0, "target-core mount recovery fixture failed");
    }
    puts("target-core mount recovery tests passed");
}

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mount.h>

struct fixture_statfs { char f_mntonname[1024]; };
static int fixture_statfs(const char* path, struct fixture_statfs* state) { (void)path; (void)state; return -1; }

static const char *username_fixture;
static unsigned username_reads, registry_reads, identity_reads, initializations;
static int fixture_open(const char *path, int flags, ...) {
    mode_t mode = 0777;
    if (flags & O_CREAT) { va_list args; va_start(args, flags); mode = va_arg(args, int); va_end(args); }
    if (strstr(path, "/username.dat")) { ++username_reads; path = username_fixture; }
    return open(path, flags, mode);
}
#define PBCK_PS5 1
#define open fixture_open
#define statfs fixture_statfs
#include "../src/saves/garlic_core.c"
#undef open
#undef statfs

int sceUserServiceInitialize(const void *options) { (void)options; ++initializations; return 0; }
int sceUserServiceGetNpAccountId(int user, uint64_t *out) {
    ++identity_reads;
    memset(out, 0, 512);
    if (user == 1) { *out = 0x1111; return 0; }
    if (user == 2) { *out = 0x2222; return 0; }
    if (user == 3) return 0;
    if ((uint32_t)user == 0xabcdef12u) { *out = 0x3456; return 0; }
    *out = 0x9999;
    return -123;
}
int sceRegMgrGetStr(int key, char *name, size_t size) {
    ++registry_reads;
    if (key != 125829632 && key != 125829632 + 65536) return -1;
    snprintf(name, size, "Same Name"); return 0;
}
int sceRegMgrGetBin(int key, void *out, size_t size) {
    ++registry_reads;
    if (size != 8 || (key != 125830400 && key != 125830400 + 65536)) return -1;
    uint64_t id = key == 125830400 ? 0x1111 : 0x2222; memcpy(out, &id, 8); return 0;
}
static void check(int ok, const char *why) { if (!ok) { fprintf(stderr, "%s\n", why); exit(1); } }
int main(int argc, char **argv) {
    check(argc == 2, "username fixture path required"); username_fixture = argv[1];
    FILE *file = fopen(username_fixture, "wb"); check(file != NULL, "username fixture open");
    check(fwrite("Same Name", 1, 9, file) == 9 && fclose(file) == 0, "username fixture write");
    uint64_t id = 0;
    check(get_account_id_for_user("00000002", &id) == 0 && id == 0x2222, "duplicate display names cannot select the first registry account");
    check(get_account_id_for_user("00000001", &id) == 0 && id == 0x1111, "the other raw user retains its own identity");
    check(get_account_id_for_user("ABCDEF12", &id) == 0 && id == 0x3456, "raw hexadecimal user IDs are read by value");
    check(get_account_id_for_user("00000003", &id) < 0 && id == 0, "successful zero reads do not enable unactivated restoration");
    check(get_account_id_for_user("00000004", &id) < 0 && id == 0, "failed SDK reads cannot expose written output as an identity");
    const unsigned reads = identity_reads;
    check(get_account_id_for_user("ps5:00000002", &id) < 0 && get_account_id_for_user("2", &id) < 0 &&
        get_account_id_for_user("0000000g", &id) < 0 && get_account_id_for_user(NULL, &id) < 0 &&
        get_account_id_for_user("00000002", NULL) < 0 && identity_reads == reads, "only exact raw user IDs reach the SDK");
    check(initializations == 1 && username_reads == 0 && registry_reads == 0, "owner lookup does not infer identity from a name or registry slot");
    puts("production platform owner lookup tests passed");
    return 0;
}

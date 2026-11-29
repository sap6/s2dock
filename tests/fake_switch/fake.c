/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Host mock of Horizon debug, pm:dmnt, ldr:dmnt and i2c services for testing
 * runtime/sysmodule/main.c.
 *
 * Simulates usb, eth, nvservices and omm mapped at BASE with two threads on
 * STACK, dumping patched memory to FAKE_{,ETH_,NV_,OMM_}MEMORY on detach.
 * Optional env vars configure dock state (FAKE_DOCK_{PID,HANDLED,UP,ANSWERS},
 * FAKE_I2C_LOG, FAKE_FAIL_I2C), omm data flags (FAKE_OMM_{FLAG,TV}{,_AT}),
 * and fault injection on FAKE_TARGET (default "usb"). */
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <switch.h>

#define BASE 0x7100000000ULL
#define EXTRA 0x7180000000ULL
#define STACK 0x7200000000ULL
#define STACK_SIZE 0x4000
#define DATA_SIZE 0x102000
#define DATA_REPLY 0xFFFF8 /* the identity reply; the state flags sit 0x24 bytes before it */
#define DATA_COPY 0x40     /* the same reply in a receive buffer */
#define USB_PID 0x52
#define ETH_PID 0x53
#define NV_PID 0x54
#define OMM_PID 0x55

char *fake_heap_start, *fake_heap_end;
void __libnx_initheap(void);
void __appInit(void);

struct proc {
    const char *name;
    u64 program_id, pid, size;
    u8 id_base;
    const char *out_env;
    u8 *memory, *data; /* data: DATA_SIZE bytes after the text, or NULL */
    int present, writes, tries, attaches;
};

#define PROCS 4
static struct proc procs[PROCS] = {
    {.name = "usb", .program_id = 0x0100000000000006ULL, .pid = USB_PID, .id_base = 1, .out_env = "FAKE_MEMORY"},
    {.name = "eth", .program_id = 0x0100000000000046ULL, .pid = ETH_PID, .id_base = 0x21, .out_env = "FAKE_ETH_MEMORY"},
    {.name = "nvservices", .program_id = 0x0100000000000019ULL, .pid = NV_PID, .id_base = 0x41, .out_env = "FAKE_NV_MEMORY"},
    {.name = "omm", .program_id = 0x0100000000000045ULL, .pid = OMM_PID, .id_base = 0x61, .out_env = "FAKE_OMM_MEMORY"},
};
static u8 extra[0x1000];
static u64 stack[STACK_SIZE / 8];
static u32 hos;
static struct proc *current;

static long setting(const char *name) { return getenv(name) ? strtol(getenv(name), NULL, 0) : 0; }

static int targeted(const struct proc *p)
{
    const char *t = getenv("FAKE_TARGET");
    return strcmp(p->name, t ? t : "usb") == 0;
}

static void load_proc(struct proc *p, const char *path)
{
    FILE *file = fopen(path, "rb");
    long length;
    if (!file || fseek(file, 0, SEEK_END) || (length = ftell(file)) < 0)
        exit(3);
    rewind(file);
    p->size = ((u64)length + 0xFFF) & ~0xFFFULL;
    p->memory = calloc(1, p->size ? p->size : 1);
    if (fread(p->memory, 1, (size_t)length, file) != (size_t)length)
        exit(3);
    fclose(file);
    p->present = 1;
}

__attribute__((constructor)) static void boot(void)
{
    static const char *const text_env[PROCS] = {"FAKE_TEXT", "FAKE_ETH_TEXT", "FAKE_NV_TEXT", "FAKE_OMM_TEXT"};
    for (int i = 0; i < PROCS; i++)
        if (getenv(text_env[i]))
            load_proc(&procs[i], getenv(text_env[i]));
    if (getenv("FAKE_DOCK_PID") && procs[0].present) {
        const u32 reply[4] = {0xFF008041, 0x5400057E, 0, (u32)setting("FAKE_DOCK_PID") << 16};
        const u32 roles[2] = {1, 1};
        u8 *data = procs[0].data = calloc(1, DATA_SIZE), *state = data + DATA_REPLY - 0x24;
        memcpy(data + DATA_COPY, reply, sizeof(reply));
        memcpy(data + DATA_REPLY, reply, sizeof(reply));
        memcpy(state + 4, roles, sizeof(roles));
        state[0] = 1;
        state[0xC] = (u8)setting("FAKE_DOCK_HANDLED");
        state[0xD] = (u8)setting("FAKE_DOCK_UP");
    }
    if (getenv("FAKE_OMM_FLAG_AT") && procs[3].present) {
        static const char *const pair[2][2] = {{"FAKE_OMM_FLAG_AT", "FAKE_OMM_FLAG"}, {"FAKE_OMM_TV_AT", "FAKE_OMM_TV"}};
        procs[3].data = calloc(1, DATA_SIZE);
        for (int k = 0; k < 2; k++)
            if (getenv(pair[k][0])) {
                u64 off = (u64)setting(pair[k][0]);
                if (off < procs[3].size || off >= procs[3].size + DATA_SIZE)
                    exit(3);
                procs[3].data[off - procs[3].size] = (u8)setting(pair[k][1]);
            }
    }
    __libnx_initheap();
    __appInit();
}

Result i2cInitialize(void) { return 0; }
void i2cExit(void) {}
Result i2cOpenSession(I2cSession *out, I2cDevice dev) { out->open = 1; return dev != I2cDevice_Bm92t30mwv; }
void i2csessionClose(I2cSession *s) { s->open = 0; }
Result i2csessionSendAuto(I2cSession *s, const void *buf, size_t size, I2cTransactionOption option)
{
    FILE *file = fopen(getenv("FAKE_I2C_LOG"), "a");
    const u8 *bytes = buf;
    if (!s->open || option != I2cTransactionOption_All || !file || current)
        exit(6);
    for (size_t i = 0; i < size; i++)
        fprintf(file, "%02x%c", bytes[i], i + 1 < size ? ' ' : '\n');
    fclose(file);
    if (setting("FAKE_FAIL_I2C"))
        return 1;
    if (procs[0].data && size == 3 && bytes[0] == 5 && bytes[1] == bytes[2] && bytes[1] == setting("FAKE_DOCK_ANSWERS"))
        procs[0].data[DATA_REPLY - 0x24 + 0xD] = 1;
    return 0;
}

Result smInitialize(void) { return 0; }
void smExit(void) {}
Result setsysInitialize(void) { return 0; }
void setsysExit(void) {}
Result setsysGetFirmwareVersion(SetSysFirmwareVersion *out) { *out = (SetSysFirmwareVersion){23, 0, 1}; return (Result)setting("FAKE_FAIL_SETSYS"); }
void hosversionSet(u32 version) { hos = version; }
u32 hosversionGet(void) { return hos; }
Result fsInitialize(void) { return 0; }
void fsExit(void) {}

static int sd_path(FsFileSystem *fs, const char *path, char out[FS_MAX_PATH + 8])
{
    /* Verify the caller passed a full FS_MAX_PATH buffer, as Horizon fsp-srv IPC requires. */
    volatile char tail = path[FS_MAX_PATH - 1];
    (void)tail;
    if (!fs || !fs->open || path[0] != '/' || strlen(path) >= FS_MAX_PATH)
        return 0;
    snprintf(out, FS_MAX_PATH + 8, "sdmc:%s", path);
    return 1;
}

Result fsOpenSdCardFileSystem(FsFileSystem *out) { out->open = 1; return 0; }
void fsFsClose(FsFileSystem *fs) { fs->open = 0; }

Result fsFsCreateDirectory(FsFileSystem *fs, const char *path)
{
    char real[FS_MAX_PATH + 8];
    return sd_path(fs, path, real) && mkdir(real, 0777) == 0 ? 0 : 1;
}

Result fsFsCreateFile(FsFileSystem *fs, const char *path, s64 size, u32 option)
{
    char real[FS_MAX_PATH + 8];
    int fd;
    if (size != 0 || option != 0 || !sd_path(fs, path, real))
        return 1;
    fd = open(real, O_WRONLY | O_CREAT | O_EXCL, 0666);
    if (fd < 0)
        return 1;
    close(fd);
    return 0;
}

Result fsFsOpenFile(FsFileSystem *fs, const char *path, u32 mode, FsFile *out)
{
    char real[FS_MAX_PATH + 8];
    int fd;
    if ((mode & ~(u32)(FsOpenMode_Read | FsOpenMode_Write | FsOpenMode_Append)) || !sd_path(fs, path, real))
        return 1;
    fd = open(real, (mode & FsOpenMode_Write) ? O_WRONLY : O_RDONLY);
    if (fd < 0)
        return 1;
    out->fd = fd;
    return 0;
}

Result fsFileGetSize(FsFile *f, s64 *out)
{
    off_t end = f && f->fd >= 0 ? lseek(f->fd, 0, SEEK_END) : -1;
    if (end < 0)
        return 1;
    *out = (s64)end;
    return 0;
}

Result fsFileWrite(FsFile *f, s64 off, const void *buf, u64 write_size, u32 option)
{
    if (!f || f->fd < 0 || off < 0)
        return 1;
    if (pwrite(f->fd, buf, (size_t)write_size, (off_t)off) != (ssize_t)write_size)
        return 1;
    if ((option & FsWriteOption_Flush) && fsync(f->fd) != 0)
        return 1;
    return 0;
}

void fsFileClose(FsFile *f)
{
    if (f && f->fd >= 0)
        close(f->fd), f->fd = -1;
}

Result fsFsOpenDirectory(FsFileSystem *fs, const char *path, u32 mode, FsDir *out)
{
    char real[FS_MAX_PATH + 8];
    DIR *d;
    if (!sd_path(fs, path, real) || (d = opendir(real)) == NULL)
        return 1;
    out->dir = d;
    out->mode = mode;
    snprintf(out->path, sizeof(out->path), "%s", real);
    return 0;
}

Result fsDirRead(FsDir *d, s64 *total_entries, size_t max_entries, FsDirectoryEntry *buf)
{
    struct dirent *e;
    s64 n = 0;
    if (!d || !d->dir)
        return 1;
    while ((size_t)n < max_entries && (e = readdir((DIR *)d->dir)) != NULL) {
        char full[FS_MAX_PATH + 280];
        struct stat st;
        int is_dir;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        snprintf(full, sizeof(full), "%s/%s", d->path, e->d_name);
        if (stat(full, &st) != 0)
            continue;
        is_dir = S_ISDIR(st.st_mode);
        if ((is_dir && !(d->mode & FsDirOpenMode_ReadDirs)) || (!is_dir && !(d->mode & FsDirOpenMode_ReadFiles)))
            continue;
        memset(&buf[n], 0, sizeof(buf[n]));
        snprintf(buf[n].name, sizeof(buf[n].name), "%s", e->d_name);
        buf[n].type = is_dir ? 0 : 1;
        n++;
    }
    *total_entries = n;
    return 0;
}

void fsDirClose(FsDir *d)
{
    if (d && d->dir)
        closedir((DIR *)d->dir), d->dir = NULL;
}
Result pmdmntInitialize(void) { return 0; }
void pmdmntExit(void) {}
Result ldrDmntInitialize(void) { return (Result)setting("FAKE_FAIL_LDR"); }
void ldrDmntExit(void) {}
void svcExitProcess(void) { exit(4); }
void svcSleepThread(s64 nano) { (void)nano; }

static struct proc *by_pid(u64 pid)
{
    for (int i = 0; i < PROCS; i++)
        if (procs[i].present && procs[i].pid == pid)
            return &procs[i];
    return NULL;
}

Result pmdmntGetProcessId(u64 *pid_out, u64 program_id)
{
    if (hos < MAKEHOSVERSION(5, 0, 0))
        return 1;
    for (int i = 0; i < PROCS; i++)
        if (procs[i].present && procs[i].program_id == program_id) {
            *pid_out = procs[i].pid;
            return 0;
        }
    return 1;
}

static void module_info(LoaderModuleInfo *out, u8 id_base, int fixed, u64 base, u64 length)
{
    memset(out, 0, sizeof(*out));
    for (int i = 0; i < 20; i++)
        out->build_id[i] = fixed ? id_base : (u8)(id_base + i);
    out->base_address = base;
    out->size = length;
}

Result ldrDmntGetProcessModuleInfo(u64 pid, LoaderModuleInfo *out, size_t max, s32 *num_out)
{
    struct proc *p = by_pid(pid);
    int count = p && targeted(p) && setting("FAKE_EXTRA_MODULE") ? 2 : 1;
    if (!p || max < (size_t)count)
        return 1;
    if (count == 2)
        module_info(out++, 0xEE, 1, EXTRA, sizeof(extra));
    module_info(out, p->id_base, 0, BASE, p->size + (p->data ? DATA_SIZE : 0));
    *num_out = count;
    return 0;
}

Result svcDebugActiveProcess(Handle *debug, u64 pid)
{
    struct proc *p = by_pid(pid);
    *debug = 7;
    if (!p || current || (targeted(p) && ++p->tries <= setting("FAKE_ATTACH_BUSY")))
        return 0xF401;
    if (targeted(p) && setting("FAKE_FAIL_THREADS") && p->attaches >= 1)
        exit(5); /* permanent thread-read failures must not retry */
    current = p;
    p->attaches++;
    if (targeted(p) && setting("FAKE_MAX_ATTACHES") && p->attaches > setting("FAKE_MAX_ATTACHES"))
        exit(7);
    if (targeted(p) && getenv("FAKE_MUTATE_AT") && p->attaches == 2) {
        u64 off = (u64)setting("FAKE_MUTATE_AT");
        if (off < p->size)
            p->memory[off] ^= 0xFF;
    }
    return 0;
}

static u8 *at(Handle debug, u64 addr, u64 length)
{
    if (!current || debug != 7)
        return NULL;
    if (addr >= BASE && addr + length <= BASE + current->size)
        return current->memory + (addr - BASE);
    if (current->data && addr >= BASE + current->size && addr + length <= BASE + current->size + DATA_SIZE)
        return current->data + (addr - BASE - current->size);
    if (addr >= EXTRA && addr + length <= EXTRA + sizeof(extra))
        return extra + (addr - EXTRA);
    if (addr >= STACK && addr + length <= STACK + STACK_SIZE)
        return (u8 *)stack + (addr - STACK);
    return NULL;
}

Result svcQueryDebugProcessMemory(MemoryInfo *info, u32 *pageinfo, Handle debug, u64 addr)
{
    *pageinfo = 0;
    if (!current || debug != 7)
        return 1;
    if (addr >= BASE && addr < BASE + current->size)
        *info = (MemoryInfo){.addr = BASE,
                             .size = targeted(current) && getenv("FAKE_TEXT_REGION_SIZE") ? (u64)setting("FAKE_TEXT_REGION_SIZE") : current->size,
                             .type = 3, .perm = Perm_Rx};
    else if (current->data && addr >= BASE + current->size && addr < BASE + current->size + DATA_SIZE)
        *info = current == &procs[3]
            ? (MemoryInfo){.addr = addr & ~0xFFFULL, .size = 0x1000, .type = 4, .perm = Perm_Rw}
            : (MemoryInfo){.addr = BASE + current->size, .size = DATA_SIZE, .type = 4, .perm = Perm_Rw};
    else if (addr >= EXTRA && addr < EXTRA + sizeof(extra))
        *info = (MemoryInfo){.addr = EXTRA, .size = sizeof(extra), .type = 3, .perm = Perm_Rx};
    else if (addr >= STACK + 0x1000 && addr < STACK + 0x2000
             && targeted(current) && current->attaches <= setting("FAKE_IPC_STACK"))
        *info = (MemoryInfo){.addr = STACK + 0x1000, .size = 0x1000, .type = 9,
                             .attr = MemAttr_IsIpcMapped, .ipc_refcount = 1};
    else if (addr >= STACK && addr < STACK + STACK_SIZE)
        *info = (MemoryInfo){.addr = addr < STACK + 0x2000 ? STACK : STACK + 0x2000,
                             .size = addr < STACK + 0x2000 ? 0x2000 : STACK_SIZE - 0x2000, .type = 9, .perm = Perm_Rw};
    else
        *info = (MemoryInfo){.addr = addr & ~0xFFFULL, .size = 0x1000};
    return 0;
}

Result svcReadDebugProcessMemory(void *buffer, Handle debug, u64 addr, u64 length)
{
    u8 *source = at(debug, addr, length);
    if (!source)
        return 1;
    memcpy(buffer, source, length);
    return 0;
}

Result svcWriteDebugProcessMemory(Handle debug, const void *buffer, u64 addr, u64 length)
{
    u8 *dst;
    if (!current)
        return 1;
    current->writes++;
    dst = at(debug, addr, length);
    if (!dst || addr < BASE || (addr >= BASE + current->size && current != &procs[3])
        || (targeted(current) && current->writes == setting("FAKE_FAIL_WRITE")))
        return 1;
    memcpy(dst, buffer, length);
    if (length && targeted(current) && current->writes == setting("FAKE_CORRUPT_WRITE"))
        dst[0] ^= 0xFF;
    return 0;
}

Result svcGetThreadList(s32 *num_out, u64 *tids_out, u32 max_tids, Handle debug)
{
    if (!current || debug != 7 || (targeted(current) && setting("FAKE_FAIL_THREADS")))
        return 1;
    for (u32 i = 0; i < 2 && i < max_tids; i++)
        tids_out[i] = 100 + i;
    *num_out = 2;
    return 0;
}

Result svcGetDebugThreadContext(ThreadContext *ctx, Handle debug, u64 threadID, u32 flags)
{
    long busy_for = getenv("FAKE_BUSY_FOR") ? setting("FAKE_BUSY_FOR") : 1L << 30;
    u64 address = current && targeted(current) && getenv("FAKE_BUSY_AT") && current->attaches <= busy_for
                  ? BASE + (u64)setting("FAKE_BUSY_AT") : 0;
    long where = setting("FAKE_BUSY_IN");

    if (!current || debug != 7 || flags != RegisterGroup_CpuAll || (threadID != 100 && threadID != 101))
        return 1;
    memset(ctx, 0, sizeof(*ctx));
    ctx->pc.x = 0x7000000100ULL;
    ctx->sp = STACK + (threadID == 100 ? 0x3000 : 0x1000);
    stack[0x2100 / 8] = 0;
    if (threadID == 101 && address) {
        u64 *slot = where == 1 ? &ctx->pc.x : where == 2 ? &ctx->lr : where == 4 ? &ctx->cpu_gprs[16].x
                  : where == 5 ? &ctx->fp : &stack[0x2100 / 8];
        *slot = address;
    }
    return 0;
}

Result svcCloseHandle(Handle handle)
{
    const char *out = current ? getenv(current->out_env) : NULL;
    FILE *file = out ? fopen(out, "wb") : NULL;
    if (handle != 7 || !current || !file || fwrite(current->memory, 1, current->size, file) != current->size
        || (current == &procs[3] && current->data && fwrite(current->data, 1, DATA_SIZE, file) != DATA_SIZE)
        || fclose(file))
        exit(3);
    current = NULL;
    return 0;
}

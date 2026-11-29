/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Atmosphere boot2 sysmodule that patches usb, eth and nvservices in memory
 * (plus omm when booted in the Switch 2 dock), logs to sd:/config/s2dock/log.txt
 * and exits.
 *
 * Each module is written only while stopped and no thread is inside or
 * returning into a multi-word patch span (see resolve.h and docs/internals.md).
 * Empty flag files in sd:/config/s2dock disable individual parts:
 * no-usb-switches, no-eth, no-display and no-boot-dock.
 */
#include <string.h>

#include <switch.h>

#include "resolve.h"

#define USB_PROGRAM_ID 0x0100000000000006ULL
#define ETH_PROGRAM_ID 0x0100000000000046ULL
#define NV_PROGRAM_ID 0x0100000000000019ULL
#define OMM_PROGRAM_ID 0x0100000000000045ULL
#define CONFIG_DIR "/config"
#define LOG_DIR "/config/s2dock"
#define LOG_PATH "/config/s2dock/log.txt"
#define MAX_MODULES 4
#define MAX_THREADS 128
#define STACK_SCAN 0x10000          /* bytes of each stack checked, from the stack pointer up */
#define ATTEMPTS 200                /* while busy: 200 tries 50 ms apart, about 10 s */
#define RETRY_NS 50000000LL

static const char *init_error;
static FsFileSystem sd;

/* Minimal sysmodule runtime; direct libnx FS calls avoid newlib stdio, fsdev and malloc. */
u32 __nx_applet_type = (u32)AppletType_None;
u32 __nx_fs_num_sessions = 1;

void __libnx_initheap(void)
{
    static char heap[0x100];
    extern char *fake_heap_start, *fake_heap_end;
    fake_heap_start = heap;
    fake_heap_end = heap + sizeof(heap);
}

void __appInit(void)
{
    SetSysFirmwareVersion fw;
    if (R_FAILED(smInitialize()))
        svcExitProcess();
    /* Required: pm:dmnt's command numbers depend on the firmware version. */
    if (R_FAILED(setsysInitialize()))
        init_error = "set:sys would not start";
    else {
        if (R_SUCCEEDED(setsysGetFirmwareVersion(&fw)))
            hosversionSet(MAKEHOSVERSION(fw.major, fw.minor, fw.micro));
        else
            init_error = "the firmware version could not be read";
        setsysExit();
    }
    if (R_FAILED(fsInitialize()) || R_FAILED(fsOpenSdCardFileSystem(&sd)))
        svcExitProcess();
    if (!init_error && R_FAILED(pmdmntInitialize()))
        init_error = "pm:dmnt would not start";
    if (!init_error && R_FAILED(ldrDmntInitialize()))
        init_error = "ldr:dmnt would not start";
    smExit();
}

void __appExit(void)
{
    ldrDmntExit();
    pmdmntExit();
    fsFsClose(&sd);
    fsExit();
}

static union {
    u32 text[0x40000];              /* a module's text segment; room for 1 MiB */
    FsDirectoryEntry dir[16];       /* 12.5 KiB batch for read_flags(); maps 4 pages into fsp-srv */
} scratch;
static u64 stack[2048];             /* 16 KiB stack scan chunk */
static u64 threads[MAX_THREADS];
static LoaderModuleInfo modules[MAX_MODULES];
static s32 loaded;
static const LoaderModuleInfo *module; /* module whose .text is currently in scratch.text */
static struct s2dock_change changes[S2DOCK_CHANGES];
static size_t applied;              /* number of active entries in changes[] */
static u64 change_lo, change_hi;    /* bounding address range of active changes */
static bool spans;                  /* true when any active change spans multiple words */
static const char *left_out;        /* skipped optional groups reported by the resolver */
static char log_buf[2048];
static size_t log_len;

struct buf { char *p, *limit; };

static void put(struct buf *b, const char *s)
{
    while (*s && b->p < b->limit)
        *b->p++ = *s++;
}

static void put_u32(struct buf *b, u32 value)
{
    char digits[10];
    int n = 0;
    do
        digits[n++] = (char)('0' + value % 10);
    while (value /= 10);
    while (n && b->p < b->limit)
        *b->p++ = digits[--n];
}

/* Upper-case hex module ID with trailing zero bytes dropped, matching Atmosphere. */
static void put_id(struct buf *b, const u8 id[0x20])
{
    size_t n = 0x20;
    while (n > 1 && !id[n - 1])
        n--;
    for (size_t i = 0; i < n && b->p + 1 < b->limit; i++) {
        *b->p++ = "0123456789ABCDEF"[id[i] >> 4];
        *b->p++ = "0123456789ABCDEF"[id[i] & 15];
    }
}

struct target {
    const char *name;
    u64 program_id;
    int (*resolve)(const uint32_t *, size_t, struct s2dock_change *, const char **);
    size_t count;
    const char *skip;
    void (*after_write)(Handle debug);
};

static const char attach_busy[] = "cannot attach to the process";
static const char thread_busy[] = "a thread was running the code to patch";
static const char dock_found[] = "started in the Switch 2 dock";

/* Horizon fsp-srv IPC commands require an FS_MAX_PATH-sized path buffer. */
static const char *fspath(const char *s)
{
    static char path[FS_MAX_PATH];
    memcpy(path, s, strlen(s) + 1);
    return path;
}

static void flush_log(void)
{
    FsFile file;
    s64 size = 0;

    if (!log_len)
        return;
    if (R_FAILED(fsFsOpenFile(&sd, fspath(LOG_PATH), FsOpenMode_Write | FsOpenMode_Append, &file))) {
        fsFsCreateDirectory(&sd, fspath(CONFIG_DIR));
        fsFsCreateDirectory(&sd, fspath(LOG_DIR));
        fsFsCreateFile(&sd, fspath(LOG_PATH), 0, 0);
        if (R_FAILED(fsFsOpenFile(&sd, fspath(LOG_PATH), FsOpenMode_Write | FsOpenMode_Append, &file))) {
            log_len = 0;
            return;
        }
    }
    if (R_SUCCEEDED(fsFileGetSize(&file, &size)))
        fsFileWrite(&file, size, log_buf, log_len, FsWriteOption_Flush);
    fsFileClose(&file);
    log_len = 0;
}

/* Buffers "fw 23.0.0 <name> <build id>: <what><detail>[; left out: <note>]\n" for flush_log(). */
static void report(const char *name, const char *what, const char *detail, const char *note)
{
    struct buf b;
    u32 hos = hosversionGet();

    if (sizeof(log_buf) - log_len < 640)
        flush_log();
    b = (struct buf){log_buf + log_len, log_buf + sizeof(log_buf) - 1};
    put(&b, "fw ");
    put_u32(&b, HOSVER_MAJOR(hos)); put(&b, ".");
    put_u32(&b, HOSVER_MINOR(hos)); put(&b, ".");
    put_u32(&b, HOSVER_MICRO(hos)); put(&b, " ");
    put(&b, name); put(&b, " ");
    if (module)
        put_id(&b, module->build_id);
    else
        put(&b, "?");
    put(&b, ": "); put(&b, what); put(&b, detail);
    if (note)
        put(&b, "; left out: "), put(&b, note);
    *b.p++ = '\n';
    log_len = (size_t)(b.p - log_buf);
}

/* Drops empty changes and those matching `skip`, computing [change_lo, change_hi) and `spans`. */
static void filter_changes(const char *skip)
{
    size_t kept = 0, skip_len = skip ? strlen(skip) : 0;
    spans = false;
    change_lo = ~0ULL;
    change_hi = 0;
    for (size_t i = 0; i < applied; i++) {
        u64 lo, hi;
        if (!changes[i].count || (skip && !strncmp(changes[i].name, skip, skip_len)))
            continue;
        if (changes[i].count > 1) {
            spans = true;
            lo = module->base_address + changes[i].offset;
            hi = lo + 4 * changes[i].count;
            if (lo < change_lo)
                change_lo = lo;
            if (hi > change_hi)
                change_hi = hi;
        }
        changes[kept++] = changes[i];
    }
    applied = kept;
}

/* Resolves the first matching executable module (largest first), reporting modules[0]'s error on failure. */
static const char *locate(Handle debug, const struct target *target)
{
    const char *error = "no module", *reason = NULL;

    for (s32 m = 0; m < loaded; m++) {
        MemoryInfo region;
        u32 page;
        if (R_FAILED(svcQueryDebugProcessMemory(&region, &page, debug, modules[m].base_address))
            || region.addr != modules[m].base_address || !region.size || region.size % 4
            || (region.perm & Perm_Rx) != Perm_Rx)
            reason = "no code at the module base";
        else if (region.size > sizeof(scratch.text))
            reason = "text segment larger than the buffer";
        else if (R_FAILED(svcReadDebugProcessMemory(scratch.text, debug, region.addr, region.size)))
            reason = "cannot read the module";
        else if (target->resolve(scratch.text, region.size / 4, changes, &reason) == 0) {
            module = &modules[m];
            left_out = reason;
            filter_changes(target->skip);
            return NULL;
        }
        if (m == 0)
            module = &modules[0], error = reason;
    }
    return error;
}

/* True if `address` falls strictly after the first word of any active multi-word change. */
static bool mid_change(u64 address)
{
    if (address <= change_lo || address >= change_hi)
        return false;
    for (size_t i = 0; i < applied; i++) {
        u64 first = module->base_address + changes[i].offset;
        if (changes[i].count > 1 && address > first && address < first + 4 * changes[i].count)
            return true;
    }
    return false;
}

/* Ensures no thread holds a mid-change address in registers or up to
 * STACK_SCAN bytes of readable stack, and no stack page is IPC-mapped. */
static const char *threads_clear(Handle debug)
{
    s32 count = 0;

    if (R_FAILED(svcGetThreadList(&count, threads, MAX_THREADS, debug)) || count < 0 || count > MAX_THREADS)
        return "cannot list the threads";
    for (s32 t = 0; t < count; t++) {
        ThreadContext ctx = {0};
        MemoryInfo region;
        u32 page;

        if (R_FAILED(svcGetDebugThreadContext(&ctx, debug, threads[t], RegisterGroup_CpuAll)))
            return "cannot read the threads";
        for (int r = 0; r < 29; r++)
            if (mid_change(ctx.cpu_gprs[r].x))
                return thread_busy;
        if (mid_change(ctx.fp) || mid_change(ctx.lr) || mid_change(ctx.pc.x))
            return thread_busy;
        for (u64 at = ctx.sp & ~7ULL, left = STACK_SCAN; left;) {
            u64 avail;
            if (R_FAILED(svcQueryDebugProcessMemory(&region, &page, debug, at)))
                return "cannot read the threads";
            if (region.ipc_refcount || (region.attr & MemAttr_IsIpcMapped))
                return thread_busy;
            if (!(region.perm & Perm_R) || region.addr > at || region.size <= at - region.addr)
                break;
            avail = region.size - (at - region.addr);
            if (avail > left)
                avail = left;
            while (avail) {
                u64 span = avail < sizeof(stack) ? avail : sizeof(stack);
                if (R_FAILED(svcReadDebugProcessMemory(stack, debug, at, span)))
                    return "cannot read the threads";
                for (u64 k = 0; k < span / 8; k++)
                    if (mid_change(stack[k]))
                        return thread_busy;
                at += span, avail -= span, left -= span;
            }
        }
    }
    return NULL;
}

/* Writes all patches with read-back check (pre-verifying original words after retries), rolling back on failure. */
static const char *write_changes(Handle debug, bool verify_before)
{
    u32 now[S2DOCK_MAX_WORDS];
    size_t i;

    for (i = 0; verify_before && i < applied; i++) {
        u64 at = module->base_address + changes[i].offset, size = 4 * changes[i].count;
        if (R_FAILED(svcReadDebugProcessMemory(now, debug, at, size))
            || memcmp(now, (u8 *)scratch.text + changes[i].offset, size))
            return "the code changed after it was located";
    }
    for (i = 0; i < applied; i++) {
        u64 at = module->base_address + changes[i].offset, size = 4 * changes[i].count;
        if (R_FAILED(svcWriteDebugProcessMemory(debug, changes[i].words, at, size))
            || R_FAILED(svcReadDebugProcessMemory(now, debug, at, size))
            || memcmp(now, changes[i].words, size)) {
            do
                svcWriteDebugProcessMemory(debug, (u8 *)scratch.text + changes[i].offset,
                                           module->base_address + changes[i].offset, 4 * changes[i].count);
            while (i--);
            return "writing the module failed; changes undone";
        }
    }
    return NULL;
}

/* --- boot-time re-docking when powered on in the Switch 2 dock -------------
 *
 * Unpatched usb rejects 057E:2062 before boot2 runs SD sysmodules, leaving the
 * 4-word Discover Identity reply cached in its USB-PD state with `handled == 1`
 * and `DisplayPort == 0`. Checking usb's writable memory on its first debug
 * attach detects a docked boot before usb is modified (so omm is patched first)
 * without needing a second attach on normal undocked boots. */
#define ID_WORDS 4
#define NEAR 0x34       /* span from plug-inserted byte (+0xE8) to end of reply (+0x11C) */
#define NEAR_REPLY 0x24 /* offset of the 4-word identity reply within `near` */
#define NEAR_POWER_ROLE 4
#define NEAR_DATA_ROLE 8
#define NEAR_HANDLED 0xC
#define NEAR_DISPLAYPORT 0xD
#define PD_COMMAND_REG 5
#define PD_SOFT_RESET 0x2C
#define PD_HARD_RESET 0x08
#define BUSY_POLLS 10
#define POLL_NS 500000000LL
#define SOFT_POLLS 6
#define WAIT_POLLS 10
#define WAIT_NS 1000000000LL

enum dock { DOCK_LOCKED, DOCK_NONE, DOCK_BUSY, DOCK_REFUSED, DOCK_UP };

static u64 usb_pid;
static LoaderModuleInfo usb_module;
static u64 reply_at; /* cached address of the Discover Identity reply in usb */
static bool check_dock;

static u32 word_at(const u8 *bytes)
{
    u32 value;
    memcpy(&value, bytes, sizeof(value));
    return value;
}

static bool is_state(const u8 near[NEAR])
{
    u32 power = word_at(near + NEAR_POWER_ROLE), data = word_at(near + NEAR_DATA_ROLE);
    return near[0] == 1 && (power == 1 || power == 2) && (data == 1 || data == 2)
           && near[NEAR_HANDLED] <= 1 && near[NEAR_DISPLAYPORT] <= 1;
}

static bool is_switch2_dock(const void *reply)
{
    const u8 *b = reply;
    return (word_at(b + 4) & 0xFFFF) == S2DOCK_VID_NINTENDO && word_at(b + 12) >> 16 == S2DOCK_PID_SWITCH2_DOCK;
}

/* Scans usb's writable memory for a Switch 2 dock Discover Identity reply with valid state flags. */
static u64 find_reply(Handle debug)
{
    u64 at = usb_module.base_address, end = at + usb_module.size;
    u8 near[NEAR];

    while (at < end) {
        MemoryInfo region;
        u32 page;
        u64 stop;
        if (R_FAILED(svcQueryDebugProcessMemory(&region, &page, debug, at)) || region.addr > at
            || region.size <= at - region.addr)
            return 0;
        stop = region.size < end - region.addr ? region.addr + region.size : end;
        while ((region.perm & Perm_Rw) == Perm_Rw && at < stop) {
            u64 size = stop - at < sizeof(scratch.text) ? stop - at : sizeof(scratch.text);
            u64 words = size / 4;
            if (R_FAILED(svcReadDebugProcessMemory(scratch.text, debug, at, size)))
                break;
            for (u64 i = 0; i + ID_WORDS <= words;) {
                u64 chunk = words - ID_WORDS + 1 - i;
                if (chunk >= 64) {
                    u32 hit = 0;
                    for (u32 j = 0; j < 64; j++)
                        hit |= (((scratch.text[i + j + 1] & 0xFFFFu) == S2DOCK_VID_NINTENDO)
                                & ((scratch.text[i + j + 3] >> 16) == S2DOCK_PID_SWITCH2_DOCK)) ? ~0u : 0u;
                    if (!hit) {
                        i += 64;
                        continue;
                    }
                    chunk = 64;
                }
                for (u64 k = i; k < i + chunk; k++)
                    if ((scratch.text[k + 1] & 0xFFFFu) == S2DOCK_VID_NINTENDO
                        && (scratch.text[k + 3] >> 16) == S2DOCK_PID_SWITCH2_DOCK
                        && at + 4 * k >= usb_module.base_address + NEAR_REPLY
                        && R_SUCCEEDED(svcReadDebugProcessMemory(near, debug, at + 4 * k - NEAR_REPLY, NEAR))
                        && is_state(near))
                        return at + 4 * k;
                i += chunk;
            }
            if (at + size >= stop)
                break;
            at += size - 4 * (ID_WORDS - 1);
        }
        at = stop;
    }
    return 0;
}

static enum dock look(void)
{
    enum dock state = DOCK_NONE;
    u8 near[NEAR];
    Handle debug;

    if (R_FAILED(svcDebugActiveProcess(&debug, usb_pid)))
        return DOCK_LOCKED;
    if (!reply_at)
        reply_at = find_reply(debug);
    if (reply_at && R_SUCCEEDED(svcReadDebugProcessMemory(near, debug, reply_at - NEAR_REPLY, NEAR))
        && is_switch2_dock(near + NEAR_REPLY) && near[0] == 1)
        state = near[NEAR_DISPLAYPORT] ? DOCK_UP : near[NEAR_HANDLED] ? DOCK_REFUSED : DOCK_BUSY;
    svcCloseHandle(debug);
    return state;
}

static bool pd_command(u8 command)
{
    const u8 message[3] = {PD_COMMAND_REG, command, command};
    I2cSession session;
    bool sent = false;

    if (R_FAILED(smInitialize()))
        return false;
    if (R_SUCCEEDED(i2cInitialize())) {
        if (R_SUCCEEDED(i2cOpenSession(&session, I2cDevice_Bm92t30mwv))) {
            sent = R_SUCCEEDED(i2csessionSendAuto(&session, message, sizeof(message), I2cTransactionOption_All));
            i2csessionClose(&session);
        }
        i2cExit();
    }
    smExit();
    return sent;
}

static bool comes_up(int polls, s64 ns)
{
    while (polls--) {
        svcSleepThread(ns);
        if (look() == DOCK_UP)
            return true;
    }
    return false;
}

/* Clears a boolean (0/1) byte in omm: 0 already 0, 1 cleared, -1 untouched/failed. */
static int clear_flag(Handle debug, u64 at)
{
    MemoryInfo region;
    u32 page;
    u8 flag = 0;
    const u8 zero = 0;
    if (R_FAILED(svcQueryDebugProcessMemory(&region, &page, debug, at)) || (region.perm & Perm_Rw) != Perm_Rw
        || R_FAILED(svcReadDebugProcessMemory(&flag, debug, at, 1)) || flag > 1)
        return -1;
    if (!flag)
        return 0;
    if (R_FAILED(svcWriteDebugProcessMemory(debug, &zero, at, 1)) || R_FAILED(svcReadDebugProcessMemory(&flag, debug, at, 1))
        || flag)
        return -1;
    return 1;
}

static uint64_t omm_flags[2];
static char omm_detail[192];

static int resolve_omm(const uint32_t *w, size_t n, struct s2dock_change *out, const char **error)
{
    return s2dock_resolve_omm(w, n, out, omm_flags, error);
}

static void clear_omm_flags(Handle debug)
{
    static const char *const names[2] = {"; the sleep byte", "; the TV switch-on byte"};
    struct buf b = {omm_detail, omm_detail + sizeof(omm_detail) - 1};

    put(&b, " for a start in the Switch 2 dock");
    for (int k = 0; k < 2; k++) {
        u64 at = omm_flags[k];
        int c = at && at < module->size ? clear_flag(debug, module->base_address + at) : -2;
        const char *res = c == 1 ? " was already set and is cleared"
                        : c == -1 ? " was left alone"
                        : c == -2 && !(k && left_out) ? " was not found" : NULL;
        if (res)
            put(&b, names[k]), put(&b, res);
    }
    *b.p = '\0';
}

static const struct target omm_target = {"omm", OMM_PROGRAM_ID, resolve_omm, S2DOCK_OMM_CHANGES, NULL, clear_omm_flags};

static const char *try_patch(u64 pid, const struct target *target)
{
    const char *error = NULL;
    bool fresh = !module;
    Handle debug;

    if (R_FAILED(svcDebugActiveProcess(&debug, pid)))
        return attach_busy;
    if (fresh && check_dock) {
        check_dock = false;
        usb_module = modules[0];
        reply_at = find_reply(debug);
        if (reply_at) {
            svcCloseHandle(debug);
            return dock_found;
        }
    }
    if (fresh)
        error = locate(debug, target);
    if (!error && (!spans || (error = threads_clear(debug)) == NULL)) {
        error = write_changes(debug, !fresh);
        if (!error && target->after_write)
            target->after_write(debug);
    }
    svcCloseHandle(debug);
    return error;
}

/* Finds `program_id`'s PID and loads its modules sorted largest-first (ties keep later entries). */
static const char *find_process(u64 program_id, u64 *pid)
{
    loaded = 0;
    module = NULL;
    if (R_FAILED(pmdmntGetProcessId(pid, program_id))
        || R_FAILED(ldrDmntGetProcessModuleInfo(*pid, modules, MAX_MODULES, &loaded)) || loaded < 1)
        return "process or its module list not found";
    if (loaded > MAX_MODULES)
        loaded = MAX_MODULES;
    for (s32 i = 1; i < loaded; i++) {
        LoaderModuleInfo cur = modules[i];
        s32 j = i;
        while (j > 0 && modules[j - 1].size <= cur.size) {
            modules[j] = modules[j - 1];
            j--;
        }
        modules[j] = cur;
    }
    return NULL;
}

/* Patches `target` (retrying transient attach/thread busy states) and logs the outcome. */
static u64 patch_target(const struct target *target, const char *detail)
{
    u64 pid = 0;
    const char *error;

    left_out = NULL;
    applied = target->count;
    error = find_process(target->program_id, &pid);
    for (int tries = 1; !error; tries++) {
        error = try_patch(pid, target);
        if (error == dock_found) {
            patch_target(&omm_target, omm_detail);
            left_out = NULL;
            applied = target->count;
            error = find_process(target->program_id, &pid);
            tries = 0;
            continue;
        }
        if ((error != attach_busy && error != thread_busy) || tries >= ATTEMPTS)
            break;
        error = NULL;
        svcSleepThread(RETRY_NS);
    }
    report(target->name, error ? "not patched: " : "patched", error ? error : detail, error ? NULL : left_out);
    return error ? 0 : pid;
}

static void dock_at_boot(void)
{
    const char *result = "docking did not start; take the console out and dock it again";
    enum dock state = look();

    for (int polls = 0; (state == DOCK_LOCKED || state == DOCK_BUSY) && polls < BUSY_POLLS; polls++) {
        svcSleepThread(POLL_NS);
        state = look();
    }
    if (state == DOCK_LOCKED)
        result = "cannot attach to usb; nothing sent";
    else if (state == DOCK_BUSY)
        result = "docking was still under way; nothing sent";
    else if (state != DOCK_REFUSED)
        return;
    else if (!pd_command(PD_SOFT_RESET))
        result = "the USB-PD controller could not be reached";
    else if (comes_up(SOFT_POLLS, POLL_NS))
        result = "docked after a USB-PD soft reset";
    else if (!pd_command(PD_HARD_RESET))
        result = "the USB-PD controller could not be reached";
    else if (comes_up(WAIT_POLLS, WAIT_NS))
        result = "docked after a USB-PD hard reset";
    module = &usb_module;
    report("usb", "started in the Switch 2 dock: ", result, NULL);
}

enum { FLAG_NO_USB_SWITCHES = 1, FLAG_NO_BOOT_DOCK = 2, FLAG_NO_ETH = 4, FLAG_NO_DISPLAY = 8 };

static unsigned read_flags(void)
{
    FsDir dir;
    size_t cap = sizeof(scratch.dir) / sizeof(scratch.dir[0]);
    s64 n = 0;
    unsigned flags = 0;

    if (R_FAILED(fsFsOpenDirectory(&sd, fspath(LOG_DIR), FsDirOpenMode_ReadFiles | FsDirOpenMode_NoFileSize, &dir)))
        return 0;
    while (R_SUCCEEDED(fsDirRead(&dir, &n, cap, scratch.dir)) && n > 0) {
        for (s64 i = 0; i < n; i++) {
            if (!strcmp(scratch.dir[i].name, "no-usb-switches"))
                flags |= FLAG_NO_USB_SWITCHES;
            else if (!strcmp(scratch.dir[i].name, "no-boot-dock"))
                flags |= FLAG_NO_BOOT_DOCK;
            else if (!strcmp(scratch.dir[i].name, "no-eth"))
                flags |= FLAG_NO_ETH;
            else if (!strcmp(scratch.dir[i].name, "no-display"))
                flags |= FLAG_NO_DISPLAY;
        }
        if ((size_t)n < cap)
            break;
    }
    fsDirClose(&dir);
    return flags;
}

int main(void)
{
    static const struct target eth = {"eth", ETH_PROGRAM_ID, s2dock_resolve_eth, S2DOCK_ETH_CHANGES, NULL, NULL};
    static const struct target nv = {"nvservices", NV_PROGRAM_ID, s2dock_resolve_nv, S2DOCK_NV_CHANGES, NULL, NULL};
    unsigned flags;

    if (init_error) {
        report("usb", "not patched: ", init_error, NULL);
        flush_log();
        return 0;
    }
    flags = read_flags();
    struct target usb = {"usb", USB_PROGRAM_ID, s2dock_resolve, S2DOCK_CHANGES,
                         (flags & FLAG_NO_USB_SWITCHES) ? "usb_switches_" : NULL, NULL};

    check_dock = !(flags & FLAG_NO_BOOT_DOCK);
    usb_pid = patch_target(&usb, (flags & FLAG_NO_USB_SWITCHES) ? ", without the USB switches" : "");
    check_dock = false;
    if (usb_pid)
        usb_module = *module;
    if (!(flags & FLAG_NO_ETH))
        patch_target(&eth, "");
    if (!(flags & FLAG_NO_DISPLAY))
        patch_target(&nv, "");
    flush_log();
    if (usb_pid && reply_at) {
        dock_at_boot();
        flush_log();
    }
    return 0;
}

/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Minimal host stub for libnx <switch.h>, implemented by tests/fake_switch/fake.c. */
#ifndef FAKE_SWITCH_H
#define FAKE_SWITCH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t s8;
typedef int32_t s32;
typedef int64_t s64;
typedef u32 Handle;
typedef u32 Result;

#define FS_MAX_PATH 0x301
#define R_FAILED(result) ((result) != 0)
#define R_SUCCEEDED(result) ((result) == 0)
#define MAKEHOSVERSION(major, minor, micro) (((u32)(major) << 16) | ((u32)(minor) << 8) | (u32)(micro))
#define HOSVER_MAJOR(version) (((version) >> 16) & 0xFF)
#define HOSVER_MINOR(version) (((version) >> 8) & 0xFF)
#define HOSVER_MICRO(version) ((version) & 0xFF)

enum { AppletType_None = -2 };
enum { MemAttr_IsIpcMapped = 2 };
enum { Perm_R = 1, Perm_W = 2, Perm_X = 4, Perm_Rw = Perm_R | Perm_W, Perm_Rx = Perm_R | Perm_X };
enum { FsOpenMode_Read = 1, FsOpenMode_Write = 2, FsOpenMode_Append = 4 };
enum { FsDirOpenMode_ReadDirs = 1, FsDirOpenMode_ReadFiles = 2 };
#define FsDirOpenMode_NoFileSize (1u << 31)
enum { FsWriteOption_None = 0, FsWriteOption_Flush = 1 };

typedef struct { int open; } FsFileSystem;
typedef struct { int fd; } FsFile;
typedef struct { void *dir; u32 mode; char path[FS_MAX_PATH + 8]; } FsDir;
typedef struct { char name[FS_MAX_PATH]; u8 pad[3]; s8 type; u8 pad2[3]; s64 file_size; } FsDirectoryEntry;

typedef struct { u8 major, minor, micro; } SetSysFirmwareVersion;
typedef struct { u8 build_id[0x20]; u64 base_address; u64 size; } LoaderModuleInfo;
typedef struct { u64 addr, size; u32 type, attr, perm, ipc_refcount, device_refcount, padding; } MemoryInfo;
typedef union { u64 x; u32 w; u32 r; } CpuRegister;
typedef union { u64 d; u32 s; } FpuRegister; /* smaller than libnx's; not used */
typedef struct {
    CpuRegister cpu_gprs[29];
    u64 fp, lr, sp;
    CpuRegister pc;
    u32 psr;
    FpuRegister fpu_gprs[32];
    u32 fpcr, fpsr;
    u64 tpidr;
} ThreadContext;
enum { RegisterGroup_CpuGprs = 1, RegisterGroup_CpuSprs = 2, RegisterGroup_CpuAll = 3 };
typedef struct { int open; } I2cSession;
typedef enum { I2cDevice_Bm92t30mwv = 11 } I2cDevice;
typedef enum { I2cTransactionOption_All = 3 } I2cTransactionOption;

Result smInitialize(void);
void smExit(void);
Result setsysInitialize(void);
void setsysExit(void);
Result setsysGetFirmwareVersion(SetSysFirmwareVersion *out);
void hosversionSet(u32 version);
u32 hosversionGet(void);
Result fsInitialize(void);
void fsExit(void);
Result fsOpenSdCardFileSystem(FsFileSystem *out);
void fsFsClose(FsFileSystem *fs);
Result fsFsCreateDirectory(FsFileSystem *fs, const char *path);
Result fsFsCreateFile(FsFileSystem *fs, const char *path, s64 size, u32 option);
Result fsFsOpenFile(FsFileSystem *fs, const char *path, u32 mode, FsFile *out);
Result fsFsOpenDirectory(FsFileSystem *fs, const char *path, u32 mode, FsDir *out);
Result fsFileGetSize(FsFile *f, s64 *out);
Result fsFileWrite(FsFile *f, s64 off, const void *buf, u64 write_size, u32 option);
void fsFileClose(FsFile *f);
Result fsDirRead(FsDir *d, s64 *total_entries, size_t max_entries, FsDirectoryEntry *buf);
void fsDirClose(FsDir *d);
Result pmdmntInitialize(void);
void pmdmntExit(void);
Result ldrDmntInitialize(void);
void ldrDmntExit(void);
Result pmdmntGetProcessId(u64 *pid_out, u64 program_id);
Result ldrDmntGetProcessModuleInfo(u64 pid, LoaderModuleInfo *out, size_t max, s32 *num_out);
Result svcDebugActiveProcess(Handle *debug, u64 pid);
Result svcQueryDebugProcessMemory(MemoryInfo *info, u32 *pageinfo, Handle debug, u64 addr);
Result svcReadDebugProcessMemory(void *buffer, Handle debug, u64 addr, u64 size);
Result svcWriteDebugProcessMemory(Handle debug, const void *buffer, u64 addr, u64 size);
Result svcGetThreadList(s32 *num_out, u64 *tids_out, u32 max_tids, Handle debug);
Result svcGetDebugThreadContext(ThreadContext *ctx, Handle debug, u64 threadID, u32 flags);
Result svcCloseHandle(Handle handle);
void svcSleepThread(s64 nano);
void svcExitProcess(void);
Result i2cInitialize(void);
void i2cExit(void);
Result i2cOpenSession(I2cSession *out, I2cDevice dev);
Result i2csessionSendAuto(I2cSession *s, const void *buf, size_t size, I2cTransactionOption option);
void i2csessionClose(I2cSession *s);

#endif

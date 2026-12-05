/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Instruction-pattern patch resolvers for the Switch usb, eth, nvservices and
 * omm system modules.
 *
 * Shared by the boot sysmodule and `s2dock check`. Plain C99, no allocation
 * or I/O, little-endian host. s2dock_resolve is not reentrant (it keeps a
 * branch-target index and the text of *error in static buffers); the other
 * three resolvers are stateless and reentrant.
 */
#ifndef S2DOCK_RESOLVE_H
#define S2DOCK_RESOLVE_H

#include <stddef.h>
#include <stdint.h>

#define S2DOCK_VID_NINTENDO 0x057Eu
#define S2DOCK_PID_SWITCH2_DOCK 0x2062u

#define S2DOCK_CHANGES 18
#define S2DOCK_ETH_CHANGES 2
#define S2DOCK_NV_CHANGES 2
#define S2DOCK_OMM_CHANGES 2
#define S2DOCK_MAX_WORDS 48

/* Contiguous word write; mid-range words may keep their existing value so a
 * multi-instruction site is checked and written as a single span. */
struct s2dock_change {
    const char *name;
    uint64_t offset; /* byte offset from .text base (offset 0) */
    uint32_t count;
    uint32_t words[S2DOCK_MAX_WORDS];
};

/* Resolves the S2DOCK_CHANGES usb sites in `text` (`count` 32-bit words).
 * The core docking sites (identity, vendor-query gate, DisplayPort pin check
 * and status classification) are required: if any fails, returns -1 and sets
 * *error to the failure reason. Optional groups (VDM fast-fail and LED, sleep and
 * wake, full wake after plug alert, re-dock while already host, USB switches)
 * are skipped individually on mismatch: their entries have count == 0, the
 * function returns 0, and *error lists the skipped groups (or NULL if none). */
int s2dock_resolve(const uint32_t *text, size_t count, struct s2dock_change out[S2DOCK_CHANGES],
                   const char **error);

/* Resolves all S2DOCK_ETH_CHANGES eth sites in `text` (`count` 32-bit words)
 * and returns 0, or returns -1 and sets *error to a static failure reason. */
int s2dock_resolve_eth(const uint32_t *text, size_t count, struct s2dock_change out[S2DOCK_ETH_CHANGES],
                       const char **error);

/* Resolves the S2DOCK_OMM_CHANGES omm sites for booting in the Switch 2 dock:
 * out[0] neutralises the AC-OK sleep-on-boot store (required; returns -1 if not
 * found), and out[1] neutralises the HDMI-CEC skip store (optional; count == 0
 * and noted in *error if not found). When `flag_offsets` is non-NULL, writes
 * the module-relative offsets of those two flag bytes (0 when unknown). */
int s2dock_resolve_omm(const uint32_t *text, size_t count, struct s2dock_change out[S2DOCK_OMM_CHANGES],
                       uint64_t flag_offsets[2], const char **error);

/* Resolves all S2DOCK_NV_CHANGES nvservices sites in `text` (`count` 32-bit
 * words) and returns 0, or returns -1 and sets *error to a static reason. */
int s2dock_resolve_nv(const uint32_t *text, size_t count, struct s2dock_change out[S2DOCK_NV_CHANGES],
                      const char **error);

#endif

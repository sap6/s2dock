# How s2dock works

s2dock is an Atmosphère `boot2` module (`4200005332444F43`). At each boot it
patches the running `usb`, `eth`, and `nvservices` system modules in memory,
writes a status log, and exits (44 ms undocked, 50 ms docked).

All offsets are `.text` offsets from firmware 22.1.0, and assembly listings
show the emitted patch instructions. The module hardcodes no offsets. It
locates each patch site at boot from instruction patterns and control flow.
Console measurements come from a Switch OLED on firmware 23.5.0 with dbrand's
Killswitch dock adapter and a 1080p TV.

## The Switch 2 dock

Sources: the Linux `bm92txx` driver [[1]](#references), mkopec's Switch 2
USB-PD capture [[2]](#references), switchbrew
[[3]](#references)[[4]](#references), and direct USB-PD captures taken with a
probe kernel on a phone
([captures/phone-probe-2026-11-25.txt](captures/phone-probe-2026-11-25.txt)).

### Comparison with the Switch dock

| Feature | Switch dock | Switch 2 dock | Stock `usb` / `eth` (22.1.0) |
| --- | --- | --- | --- |
| Identity | `057E:2003` | `057E:2062` | Rejected at `0x52644` ([Identity](#identity)) |
| Source PDOs | 5 V / 0.5 A, 15 V / 2.6 A | 5 V / 3 A, 9 V / 3 A, 15 V / 2.8 A | Selects 15 V / 2.8 A (42 W, above 39 W minimum) |
| SVIDs | `057E`, `FF01` | `FF01`, `057E` (reversed) | Enters `057E`, then `FF01` |
| DisplayPort capabilities | Bit 19 (receptacle pin D) [[1]](#references) | `0x805` (bit 11, plug pin D) | Aborts with `134-16` at `0x52884` ([DisplayPort pins](#displayport-pins)) |
| Vendor messages | `057E0000` requests, `057E0040` replies | `057E0001` requests, `057E0041` replies | Sends `057E0000` (rejected with `057E0080`), stalls 5 s in `0x54dd0` ([VDM fast-fail](#vdm-fast-fail-led-and-reply-acceptance)) |
| Sleep and wake | VDM `0x1C(1)` drops HPD, `0x1C(0)` raises it | Standard DisplayPort exit and re-entry, followed by `Attention` `0x9A` | Skips `0x1C`, leaving HPD high across sleep ([Sleep and wake](#sleep-and-wake)) |
| Front LED | VDM `0x01` (`057E0000 00010101 <value>`) | `057E0001 00000029 <brightness> <on fade> <off fade>`, reply `057E0041 00000029` | Sends `0x01`, rejected by the dock ([VDM fast-fail](#vdm-fast-fail-led-and-reply-acceptance)) |
| USB hub | Enabled by `usb` with VDM `0x20` 1.3 s after docking starts | Enabled when both USB switches (`057E0001` commands `0x41` and `0x44`) are `1` | Sends neither command ([USB switches](#usb-switches)) |
| LAN adapter | `057E:201B` (RTL8153B) [[4]](#references) | `057E:2065` (RTL8153B, `bcdDevice` `31.00`) [[3]](#references) | Matches none of `eth`'s five filters ([`eth`](#eth)) |

### USB-PD discovery and DisplayPort

On attach, the dock answers `Discover Identity` (`FF008001`) with six words:

```
FF008041 5400057E 00000000 20620000 65000031 00000000
```

Those words report Nintendo's vendor ID (`0x057E`), product ID `0x2062`,
`bcdDevice` `0x0000`, and product type VDO `0x65000031`. `Discover SVIDs`
returns `FF01057E 00000000`, with DisplayPort (`0xFF01`) ahead of Nintendo
(`0x057E`), and `Discover Modes` for `0xFF01` returns `0x00000805` (plug pin
assignment D, bit 11). `DP Status Update` (`FF018110 00000001`) answers
`0x0000001A` (enabled, connected, HPD low). Configuring pin assignment D
(`FF018111 00000806`) gets `ACK` (`FF018151`), then `Attention`
(`FF018106 0000009A`, HPD high) 101 to 102 ms later.

On the phone probe, that sequence trained two-lane HBR2 and held 1080p60 output
without entering Nintendo mode (`0x057E`) and without any periodic keep-alive
VDM (verified across seven minutes of silence after `3135 s` in the capture).
Exiting and re-entering DisplayPort took about 25 ms, again followed 102 ms
later by `Attention` `0x9A`.

Entering Nintendo mode (`057E8104`) succeeds in 8 to 12 ms while in the USB
host role. Sent in the USB device role right after a PD hard reset, the dock
first answers `BUSY` (`057E8184`, 1.8 ms) and then `ACK` (`057E8144`, 9 ms
later).

HDMI hot-plug is reported through DisplayPort `Attention` messages. Unplugging
the HDMI cable sends `0000001A`. Plugging it back in sends `0000009A`, a brief
`0x1A`/`0x9A` bounce, and `0000019A` (HPD high with `IRQ_HPD`) about 3.3 s
later, without dropping USB-C power.

### Vendor-defined messages

Switch 2 vendor commands use header `057E0001 <id> [args...]`. Accepted
commands reply `057E0041 <id> [data...]`, while unknown IDs or any command sent
before entering Nintendo mode (`057E8104`) return `057E0081`. Legacy Switch
`057E0000` commands (`0x01`, `0x16`, `0x1C`, `0x1E`, `0x20`, `0x7F`, or a bare
`057E0000`) return `057E0080` in 9 to 13 ms without disturbing video or USB.

Omitting the argument word on a write command writes `0` (it does not read the
register). Most stateful settings pair an even read ID `N` with a write ID
`N + 1`, except `0x43`/`0x44` and write-only commands `0x34`, `0x3C`, and
`0x52`. A USB-PD hard reset or physical re-plug restores defaults (video, USB,
and LAN on, LED off, Nintendo mode cleared).

A scan of `0x00` to `0xFF` on the phone probe (plus `0x130`/`0x131`, known from
[[2]](#references)) mapped every accepted command ID below `0x100`. All other
numbers in `0x00..0xFF` returned `057E0081`.

| Read | Default value | Write | Measured behaviour |
| --- | --- | --- | --- |
| `0x01` | `03010503` | - | Constant across all tests (meaning unknown) |
| `0x02` | `0003006F` | - | Dock firmware version [[2]](#references) |
| `0x03`, `0x05` | `100301CD 00026E62` | - | Identical two-word records (likely version data) |
| `0x04` | `330107DA 06016D61` (x2) | - | Version record [[2]](#references) |
| `0x06` | `330107DA 06016D68` (x2) | - | Version record [[2]](#references) |
| `0x07` | `00000000` (x2) | - | Meaning unknown |
| `0x08` | `00000000` (x4) | - | Meaning unknown |
| `0x18` | `0006412C 057E206B` | - | Decodes as a 20 V / 3 A fixed PDO and `057E:206B` (likely the dock's power supply) |
| `0x20` | `00000000` | - | Status polled by Switch 2 [[2]](#references), unchanged by HDMI hot-plug or writes |
| `0x22` | `00000000` | `0x23` | Bit 0 blanks DisplayPort: `1` sends `Attention` `0x1A` within 2 ms. `0` restores HPD (`0x9A` at 0.65 s, bounce, `0x19A` at 3.4 s) |
| `0x28` | `00000190 00320064 00320064` | `0x29` | Front LED: brightness, on-phase fade, off-phase fade ([details](#front-led)) |
| `0x30` | `00000027` to `00000028` | - | Dock temperature in °C ([details](#thermal-sensor-and-fan-curve)) |
| `0x32` | `463C2805 6E500014` | `0x33` | Thermal fan curve ([details](#thermal-sensor-and-fan-curve)). Writing `0` restarts the USB-C connection |
| - | - | `0x34` | Write-only (writing `0` had no observed effect) |
| `0x38` | `0190012C 00C80000` | `0x39` | Four 16-bit values: 400, 300, 200, 0 (meaning unknown) |
| `0x3A` | `00000000` | `0x3B` | Meaning unknown |
| - | - | `0x3C` | Write-only (writing `0` had no observed effect) |
| `0x40` | `00000001` | `0x41` | USB master switch A ([details](#usb-topology-and-switches)) |
| `0x43` | `00000001` | `0x44` | USB master switch B ([details](#usb-topology-and-switches)) |
| `0x48` | `00000001` | `0x49` | Bit 0 switches both external USB-A ports together while keeping hubs and LAN up |
| `0x50` | `00000001` | `0x51` | LAN adapter (`057E:2065`): `0` disconnects in ~70 ms and `1` reconnects in ~0.3 s |
| - | - | `0x52` | Write-only (writing `0` had no observed effect) |
| `0x130` | `00000000` | `0x131` | Accepts 1 to 4 argument words (no observed effect across tested values) |

#### Front LED

Commands `0x28` (read) and `0x29` (write) take three 32-bit words: brightness,
on-phase fade, and off-phase fade. At power-on, `0x28` returns
`00000190 00320064 00320064` (brightness `400`, with two 16-bit timing fields
`50` and `100` in each fade word).

Brightness `0` makes no change, `0x08` is barely visible, `0xFF` is bright, and
`400` (`0x190`) is visibly brighter than `0xFF`. A non-zero on-phase switches
the LED on, a non-zero off-phase switches it off, and setting both non-zero
produces a brief flash under half a second (matching the dock's own flash on
initial attach). Small fade values such as `000000FF` switch at once, while
large values such as `07D007D0` (2000 and 2000) fade gradually on and off.

#### USB topology and switches

The dock contains internal USB 2.0 and 3.0 hubs (`057E:200C`, product string
`"CRD-001"`), two external USB-A ports (top is hub port 2, bottom is hub
port 3), and a Realtek RTL8153B Gigabit LAN controller (`057E:2065`, hardware
version `0x6010` [[5]](#references), `bcdDevice` `31.00`, Nintendo OUI
`48:F1:EB`). Both master switches `0x41` (switch A) and `0x44` (switch B) must
be `1` for USB to connect upstream. Setting either to `0` disconnects the hubs,
LAN, and USB-A ports within 10 ms without disturbing HDMI video.

On the Switch without switch commands, switch B always read `1` (13 of 13
dockings), while switch A occasionally started at `0` (downstream devices
enumerated on 3 of 6 dockings). When switch A is `0`, Tegra's Type-C USB 2 port
(`PORTSC` 5) stays at `0x2a0` (powered, no device connected) for the entire
session, even though USB-A VBUS stays on and still charges wired controllers.
Console-side port resets, XUSB power cycles, toggling switch B alone, and
USB-PD soft resets never recover a `0x2a0` session. Sending `0x41 = 1` and
`0x44 = 1` from `usb`'s 1.3 s hub timer ([USB switches](#usb-switches)) brings
`PORTSC` 5 up at `0xe03` (connected, enabled, high-speed), and downstream
devices enumerated on 7 of 7 dockings within 2.5 to 4.3 s.

#### Thermal sensor and fan curve

`0x30` reports dock temperature in °C (39 to 40 °C at idle). The two-word fan
table read by `0x32` and written by `0x33` defaults to `463C2805 6E500014`. Low
to high, the first word's bytes are `5, 40, 60, 70`. Lowering the upper three
bytes (`40`, `60`, `70`) in steps to `20, 60, 70`, `20, 25, 70`, and
`20, 25, 30` produced three audible fan speeds and cooled `0x30` from 40 °C to
36 °C. The purpose of byte `5` and the second word (`20, 0, 80, 110`) is
unknown (changing `80` to `40` did not change the top speed).

Writing all zeros to `0x33` made the dock drop USB-C VBUS 41 ms later for
0.34 s and force a full reconnect that cleared Nintendo mode and all defaults.

### HDMI bridge and dock adapters

The dock's RTD2175N DisplayPort-to-HDMI bridge advertises DP 1.3+ extended
receiver capabilities through bit 7 of DPCD `0x0E` ([`nvservices`](#nvservices))
and passes HDMI-CEC standby and one-touch play through DPCD `0x5C0..0x5DF`.

The dock's USB-C plug sits in a spring-loaded sled and uses pin assignment D
(two DisplayPort lanes, one USB 3 SuperSpeed pair, SBU, and CC). Moulded
extenders such as the JSAUX DB05 depress the sled directly. A passive extension
cable must route all 24 pins including both CC wires, or it works in one plug
orientation only.

## Measured on the console

| Area | Measured on firmware 23.5.0 |
| --- | --- |
| Boot patching | 44 ms undocked (`init 13 ms`, `patch 17 ms`, `log 14 ms`) and 50 ms docked. Exits with 0 B resident RAM |
| Video, audio, charging | 1080p HDMI video, digital audio, 15 V / 2.8 A PD contract (power sink, USB host), HDMI-CEC standby and one-touch play |
| Docking latency | 6.2 to 6.6 s to TV picture (matching a Switch 2 on the same dock and TV), down from 10.25 s without [`nvservices`](#nvservices) and 18 to 20 s without [VDM fast-fail](#vdm-fast-fail-led-and-reply-acceptance) |
| Sleep and wake | Works via the console Power button and a controller's HOME button, with the TV following over HDMI-CEC ([Sleep and wake](#sleep-and-wake)) |
| Dock LED | Stays lit while docked ([VDM fast-fail, LED, and reply acceptance](#vdm-fast-fail-led-and-reply-acceptance)). The brief flash on initial attach comes from the dock's firmware and also happens on a Switch 2 |
| Downstream USB | Internal hubs, LAN controller, and USB-A ports enumerate within 2.5 to 4.3 s via [USB switches](#usb-switches) |
| Booting while docked | Switches output to the TV during boot and lands on the TV lock screen ([Booting while docked](#booting-while-docked)) |
| Wired LAN | `eth` binds its RTL8153B driver to `057E:2065` ([`eth`](#eth)). Live Ethernet traffic has not been tested yet |

## How the boot module works

On firmware 9.0.0+, `usb` (`0100000000000006`) starts before the SD card is
mounted, so Atmosphère's loader cannot apply `exefs_patches` to it. s2dock
(`4200005332444F43`) runs from `boot2` once the SD card is mounted and patches
the running processes in memory:

1. It reads the firmware version via `set:sys` (required by libnx before
   calling `pm:dmnt`), then handles `usb`, `eth`, and `nvservices`
   independently so a mismatch in one module never blocks the others.
2. For each target, it attaches with `svcDebugActiveProcess` (pausing all
   threads), reads `.text` into a 1 MiB buffer, and runs the C resolver in
   `runtime/resolver/resolve.c`. In [`usb`](#usb), all four core docking
   patches must match or nothing is written. If an optional group
   ([VDM fast-fail, LED, and reply acceptance](#vdm-fast-fail-led-and-reply-acceptance),
   [Sleep and wake](#sleep-and-wake),
   [Re-docking while already USB host](#re-docking-while-already-usb-host), or
   [USB switches](#usb-switches)) misses, s2dock skips it and logs the reason.
3. Whenever a patch spans more than one instruction, s2dock checks every
   thread's registers and up to 64 KiB of readable stack. If any word points
   inside a patched span, or a stack page is IPC-mapped, it detaches and
   retries up to 200 times at 50 ms intervals. Single-word replacements are
   atomic at instruction boundaries and skip this wait.
4. It writes all patches (re-verifying the original words first after any
   retry), reads every word back, and restores the originals if any write or
   read-back fails.
5. It detaches to resume the process, appends one status line per module to
   `sd:/config/s2dock/log.txt`, and exits.

### Booting while docked

When the console powers on already seated in the Switch 2 dock, unpatched `usb`
handles the attach before `boot2` launches SD modules: `0x52540` stores the
4-word `057E:2062` `Discover Identity` reply at `state+0x10c`, rejects it with
`134-601`, and `0x51ef0` marks the partner handled (`state+0xf4 = 1`) with
DisplayPort still off (`state+0xf5 = 0`) while keeping the 15 V contract and
USB host role.

On its first debug attach to `usb`, s2dock scans `usb`'s writable memory for
that `057E:2062` reply preceded by valid state flags (plug inserted at `-0x24`,
power and data roles at `-0x20` and `-0x1c`, handled at `-0x18`, DisplayPort at
`-0x17`). If found, it patches [`omm`](#omm) first so `omm` does not sleep at
the HOME menu, then patches `usb`.

If `usb` still has `handled == 1` and `DisplayPort == 0` after patching, s2dock
writes a reset command to BM92T36 register `0x05` over `i2c`. First it sends
`PD_SOFT_RST` (`0x2C2C` [[1]](#references)), which keeps VBUS up and triggers
`ALERT_PDO` (`0x51760`) so `usb` re-runs its attach path via
[Re-docking while already USB host](#re-docking-while-already-usb-host). s2dock
polls every 500 ms for up to 3 s. If DisplayPort does not come up, it falls
back to `PD_HARD_RST_CMD` (`0x0808` [[1]](#references)), which cycles VBUS
briefly on battery, and polls once a second for up to 10 s. s2dock sends
nothing if no `057E:2062` reply is present, DisplayPort is already active,
`usb` stays mid-attach after 5 s, `usb` failed to patch, or `no-boot-dock` is
present.

### Configuration flags

Empty flag files in `sd:/config/s2dock` disable individual parts:

| File | Effect |
| --- | --- |
| `no-eth` | Do not patch [`eth`](#eth) |
| `no-display` | Do not patch [`nvservices`](#nvservices) |
| `no-usb-switches` | Skip [USB switches](#usb-switches) in `usb` |
| `no-boot-dock` | Skip [`omm`](#omm) patching and USB-PD reset when [booting while docked](#booting-while-docked) |

### Log output

Each line in `sd:/config/s2dock/log.txt` starts with `fw <version>` (for
example, `fw 23.5.0`):

| Line in `log.txt` | Meaning |
| --- | --- |
| `<module> <id>: patched` | All patches for that module written and verified |
| `usb <id>: patched, without the USB switches` | Patched with `no-usb-switches` present |
| `usb <id>: patched; left out: <reasons>` | Named optional groups missed on this firmware, and all other patches were applied |
| `<module> <id>: not patched: <site or check>` | Required instruction pattern did not match, so the module was left untouched |
| `<module> <id>: not patched: a thread was running the code to patch` | A thread remained inside a patch span across all 200 retries |
| `<module> ?: not patched: cannot attach to the process` | Another debugger held the process, or kernel debug access is disabled |
| `usb <id>: started in the Switch 2 dock: <result>` | Boot-time USB-PD reset outcome ([Booting while docked](#booting-while-docked)) |
| `omm <id>: patched for a start in the Switch 2 dock` | `omm` sleep-on-boot and HDMI-CEC skip stores neutralised, and flags cleared if already set ([`omm`](#omm)) |

## Patches

### `usb`

Title `0100000000000006`, build `B734339F2280170AF0200573F9B943242CEF8C15` on
firmware 22.1.0.

| Patch | Group | Resolver name | Offset (22.1.0) |
| --- | --- | --- | --- |
| [Identity](#identity) | Core (required) | `accept_switch2_dock_pid` | `0x52644` |
| [Dock status](#dock-status) | Core (required) | `status_switch2_dock_*` | `0x51b4c`, `0x51b74` |
| [DisplayPort pins](#displayport-pins) | Core (required) | `dp_accept_plug_pin_d` | `0x52888` |
| [Vendor queries](#vendor-queries) | Core (required) | `skip_cradle_queries_for_switch2_dock` | `0x529ac` |
| [VDM fast-fail, LED, and reply acceptance](#vdm-fast-fail-led-and-reply-acceptance) | Optional | `vdm_query_switch2_dock`, `vdm_led_send_switch2_dock`, `vdm_recv_switch2_dock_ack` | `0x54e50`, `0x54d10`, `0x513e4` |
| [Sleep and wake](#sleep-and-wake) | Optional | `sleep_*`, `wake_*`, `wake_after_plug_switch2_dock` | `0x53d38`, `0x53da0`, `0x53fd8`, `0x54004`, `0x54038`, `0x541f4` |
| [Re-docking while already USB host](#re-docking-while-already-usb-host) | Optional | `dock_again_as_host_*` | `0x523fc`, `0x000c4` |
| [USB switches](#usb-switches) | Optional | `usb_switches_*` | `0x53378`, `0x68f84` |

#### Identity

`0x52644` (`accept_switch2_dock_pid`). After matching Nintendo's vendor ID
(`0x057E`), `0x52540` accepts two product IDs to enter Nintendo's SVID:
`0x2003` (used by both the original Switch dock and the Switch OLED dock) and
`0x2014`.

In firmware 22.1.0, `0x2014` is a non-display Nintendo PD accessory: `dp_enter`
(`0x52760`) rejects `057E:2014` right at entry (`0x52784`, returning `0x2286`,
DisplayPort unsupported), `0x51a90` classifies it as partner type `4` (which
`omm` ignores as a TV dock), and no other system module checks for it.
Nintendo's four non-dock PD power PIDs (`0x2004`, `0x2005`, `0x200B`, `0x200D`)
use a separate check at `0x51a10`.

Replacing `0x2014` in place with `0x2062` (`mov w8, #0x2062`) routes the
Switch 2 dock down the cradle path, leaves retail Switch docks and Nintendo
chargers untouched, and avoids `dp_enter`'s `0x2014` exclusion.

#### Dock status

`0x51b4c` and `0x51b74` (`status_switch2_dock_*`). `0x51a90` classifies
connected partners for `omm`. Widening the `PID - 0x2003` range check from
`0x11` (`0x2014`) to `0x5F` (`0x2062`) and branching into the `0x2003` block
reports `0x2062` as a cradle (partner type `1`) instead of partner type `0`.

#### DisplayPort pins

`0x52888` (`dp_accept_plug_pin_d`). After verifying a contract of at least
39 W and entering DisplayPort mode, `0x52880` checks bit 19 (receptacle pin
assignment D). Adding a check for bit 11 (plug pin assignment D) and branching
on failure to an identical PC-independent epilogue elsewhere in `dp_enter`
accepts the Switch 2 dock:

```
0x52888  tbnz w8, #11, 0x528a0
0x5288c  mov  w0, #0x2086
0x52890  b    0x52848
```

#### Vendor queries

`0x529ac` (`skip_cradle_queries_for_switch2_dock`). `0x52980` queries cradle
state (`0x16`) and two firmware versions (`0x0B`, `0x18`) and aborts docking if
any call fails. Folding a redundant single-error test into the existing
`134-600..649` range handler frees space to test bit 6 of the product ID (set
in `0x2062`, clear in `0x2003`) and return `1`:

```
0x529ac  ldrh w8, [x19, #0x11a]
0x529b0  tbnz w8, #6, 0x529bc
0x529b4  bl   0x54dc0
0x529b8  b    0x529d0
0x529bc  mov  w0, #1
```

#### VDM fast-fail, LED, and reply acceptance

Three sites form one optional group.

`0x54e50` (`vdm_query_switch2_dock`): `0x54dd0` sends Nintendo VDMs and waits
up to 5 s for a reply while holding mutex `pd+0x1138`. Because the Switch 2
dock rejects `057E0000` with `057E0080` (ignored by `usb`), each legacy call
stalled docking for 5 s. Compressing the post-command unplug checks frees room
to return `134-602` (`0x4B486`) immediately for `0x2062` on every VDM except
LED writes (`w4 == 1, w5 == 1, x3 != NULL`):

```
0x54e50  ldrh w8, [x19, #0x11a]
0x54e54  tbz  w8, #6, 0x54e68
0x54e58  cmp  w21, #1
0x54e5c  ccmp w22, #1, #0, eq
0x54e60  b.ne 0x54ee4
0x54e64  cbz  x26, 0x54ee4
```

For LED writes, it stages `057E0001`, `00000029`, `000000FF` in
`[sp, #0..0xB]` and passes `x6 = sp`, `w7 = 0xFF` to `SendCradleVdm`.

`0x54d10` (`vdm_led_send_switch2_dock`): compressing both unplug checks in
`SendCradleVdm` (`0x54c60`) frees room to populate the fade words from `*x3`
and write the 20-byte Switch 2 LED payload ([Front LED](#front-led)) to BM92T36
register `0x60` before issuing `SEND_VDM` (`0x1111`):

```
0x54d88  ldr  w8, [x6]
0x54d8c  str  w8, [x2]
0x54d90  ldr  w9, [sp, #8]
0x54d94  cmp  w9, #0
0x54d98  csel w8, w7, wzr, ne
0x54d9c  csel w9, wzr, w7, ne
0x54da0  stp  w8, w9, [x6, #0xc]
0x54da4  mov  x1, x6
0x54da8  mov  w2, #0x14
0x54dac  b    0x54d20
```

`omm`'s LED parameter selects `057E0001 00000029 000000FF 000000FF 00000000`
(on) or `057E0001 00000029 000000FF 00000000 000000FF` (off). Writing
`057E0001` into `[x2]` also makes `0x54fd0` match the `057E0041` reply header.

`0x513e4` (`vdm_recv_switch2_dock_ack`): the VDM receive thread (`0x51320`)
forwards an unstructured reply only when `filter[VDO1[31:16]] == 1`. Because
`057E0041 00000029` has `VDO1[31:16] == 0` (`filter[0] == -1`), it would be
dropped. Loading both 16-bit halfwords directly frees two instructions to
accept `VDO0[15:0] == 0x0041` as well:

```
0x51418  cmp  w9, #0x41
0x5141c  ccmp w8, #1, #4, ne
0x51420  b.ne 0x513b4
```

#### Sleep and wake

The sleep and wake patches are paired as one optional group, with a separate
optional sub-patch for plug alerts during sleep.

`0x53d38` and `0x53da0` (`sleep_*`): before SC7 sleep, `0x53cb0` sends
`0x1C(1)` to drop `OUT_HPD` on Switch docks with firmware `>= 0x01D60210`.
Retargeting the `< 0x01D60210` branch into a compressed range check sends
BM92T36 `STOP_HPD_EXIT_DP` (`0x3B3B`) for `0x2062` to drop `OUT_HPD` before
sleep:

```
0x53da8  ldrh w8, [x19, #0x11a]
0x53dac  tbz  w8, #6, 0x53dec
0x53db0  mov  x0, x19
0x53db4  mov  x1, xzr
0x53db8  mov  w2, #4
0x53dbc  mov  w3, #0x3b3b
0x53dc0  bl   0x545f0
```

`0x53fd8`, `0x54004`, and `0x54038` (`wake_*`): on full wake (`0x541b0`),
`0x53f80` sends `0x1C(0)` on a Switch dock. For `0x2062`, retargeting the
firmware version check calls `dp_enter` (`0x52760`), so the dock sends
`Attention` with HPD high, `nvservices` retrains the link, and `omm` sends
HDMI-CEC one-touch play:

```
0x5403c  ldrh w8, [x19, #0x11a]
0x54040  tbz  w8, #6, 0x5402c
0x54044  mov  x0, x19
0x54048  b    0x54028
```

`0x541f4` (`wake_after_plug_switch2_dock`, requires the pair above): when a
plug alert arrived during sleep, `0x541b0` waits for the alert to clear and
returns without signalling `0x53f80` on the assumption that a fresh attach will
configure DisplayPort. If the alert did not start a new docking, DisplayPort
stays off. For `0x2062`, the early return branches back into the normal
wake-signal path (untested on hardware):

```
0x541f4  ldrh w8, [x19, #0x11a]
0x541f8  tbnz w8, #6, 0x54208
0x541fc  b    0x54248
```

#### Re-docking while already USB host

`0x523fc` and `0x000c4` (`dock_again_as_host_*`). `usb`'s attach handler
(`0x523d0`) swaps the data role before reading identity and returns `134-554`
immediately if the console is already USB host. Because a USB-PD soft reset
preserves data roles, [booting while docked](#booting-while-docked) aborted
there. Replacing `add w0, w0, #0x600` with a branch to a 5-word stub in the
zero padding after `_start` lets `0x2062` proceed while keeping `134-554` for
all other partners:

```
0x523fc  b    0xc4
0x000c4  ldrh w8, [x19, #0x11a]
0x000c8  add  w0, w0, #0x600
0x000cc  tst  w8, #0x40
0x000d0  csel w0, wzr, w0, ne
0x000d4  b    0x52400
```

#### USB switches

`0x53378` and `0x68f84` (`usb_switches_*`). Requires the register block-write
helper (`0x543b0`) located by
[VDM fast-fail, LED, and reply acceptance](#vdm-fast-fail-led-and-reply-acceptance)
and enables the dock's two master USB switches
([USB topology and switches](#usb-topology-and-switches)).

Every docking arms `usb`'s 1.3 s hub timer (`0x53350`). On docks whose reported
firmware version is `< 0xC9A` (always true for `0x2062` because
[Vendor queries](#vendor-queries) are skipped), the handler branches early to
an epilogue that restores `x30` and exits. Retargeting that `b.lo` to a
31-word stub in the trailing `.text` zero padding (`0x68f84` on 22.1.0, with 43
zero words available on 23.5.0) sends `0x41 = 1` and `0x44 = 1` once per
docking via `ACCEPT_VDM` (`0x1616`), register `0x60` (`0x543b0`), and
`SEND_VDM` (`0x1111`, `0x545f0`):

```
0x53378  b.lo 0x68f84
0x68f84  ldrh w8, [x19, #0x11a]
0x68f88  tbz  w8, #6, 0x68f9c
0x68f8c  adr  x1, 0x68fe8          ; 057E0001 00000041 00000001
0x68f90  bl   0x68fa0
0x68f94  adr  x1, 0x68ff4          ; 057E0001 00000044 00000001
0x68f98  bl   0x68fa0
0x68f9c  b    0x533b8              ; handler epilogue (restores x30)
0x68fa0  stp  x29, x30, [sp, #-0x20]!
0x68fa4  str  x1, [sp, #0x10]
0x68fa8  mov  x0, x19
0x68fac  mov  x1, xzr
0x68fb0  mov  w2, #4
0x68fb4  mov  w3, #0x1616
0x68fb8  bl   0x545f0
0x68fbc  mov  x0, x19
0x68fc0  ldr  x1, [sp, #0x10]
0x68fc4  mov  w2, #0xc
0x68fc8  mov  w3, #0x60
0x68fcc  bl   0x543b0
0x68fd0  mov  x0, x19
0x68fd4  mov  x1, xzr
0x68fd8  mov  w2, #4
0x68fdc  mov  w3, #0x1111
0x68fe0  ldp  x29, x30, [sp], #0x20
0x68fe4  b    0x545f0
```

The dock's reply to `0x44` stays buffered in BM92T36 (status 2 bit 0 set) until
the next `ACCEPT_VDM`, matching stock `usb` fire-and-forget commands.

### `nvservices`

Title `0100000000000019`, build `795BFA3EE49A448E0BF9A55C3371F78BEB030369` on
firmware 22.1.0.

On DisplayPort enable (`0x422f0`), the driver caches the raw DPCD `0x0E` byte
(`TRAINING_AUX_RD_INTERVAL`). Link training (`0x43960`) sleeps `byte * 4 ms`
after each clock-recovery step (`0x43b30`) and channel-equalisation step
(`0x43d8c`). In the DisplayPort specification, only bits 6:0 encode the
training interval. DP 1.3+ sinks such as the Switch 2 dock set bit 7
(`EXTENDED_RECEIVER_CAPABILITY_FIELD_PRESENT`), which inflates each wait to
512 ms. `dp_clock_recovery_wait_mask` and `dp_equalisation_wait_mask` mask the
byte to bits 6:0:

```
0x43b30  ldrb  w8, [x19, #0x3a1]
0x43b34  ands  w8, w8, #0x7f
0x43b38  mov   w9, #0x900
0x43b3c  movk  w9, #0x3d, lsl #16
0x43b40  umull x9, w8, w9
```

Sinks reporting a non-zero interval in bits 6:0 still get the requested delay,
while TV output time drops from 10.25 s to 6.2 to 6.6 s.

### `eth`

Title `0100000000000046`, build `F93978DCBE7F54855E2A47C6625FDCE6EE91360C` on
firmware 22.1.0.

On USB hot-plug (`0x72e0`) and rescan, `eth` loops over five adapter filters
(`057E:201B`, `0B95:1790`, `0B95:7720`, `2001:4A00`, `0BDA:8153`), copies each
16-byte `UsbHsInterfaceFilter` onto the stack, and calls its
`usbHsQueryAvailableInterfaces` wrapper (`0x2f420`).

`eth`'s built-in cradle RTL8153B driver (`0x7450`) already supports the Switch
2 dock's LAN hardware revision ([USB topology and switches](#usb-topology-and-switches)).
Inlining the wrapper's three non-null pointer checks
(`eth_query_check_dock_lan`, `eth_query_retry_switch2_dock`) frees space to
retry a zero-match `057E:201B` query in place with `idProduct = 0x2065`:

```
0x2f49c  ldr   w8, [x20]
0x2f4a0  ldrh  w9, [x19, #4]
0x2f4a4  orr   w8, w8, w0
0x2f4a8  mov   w10, #0x201b
0x2f4ac  cmp   w8, #0
0x2f4b0  ccmp  w9, w10, #0, eq
0x2f4b4  b.eq  0x2f4e8
...
0x2f4e8  mov   w9, #0x2065
0x2f4ec  strh  w9, [x19, #4]
0x2f4f0  b     0x2f480
```

A Switch dock still matches on the first `057E:201B` query, and the other four
adapter filters stay untouched.

### `omm`

Title `0100000000000045` (also hosts `spsm`), build
`BC49A2D721D37B7023A7ECEAD313FD3144846A5C` on firmware 22.1.0. s2dock patches
`omm` only when [booting while docked](#booting-while-docked), before `usb`.

Powering on in the Switch 2 dock often reports PMIC power-on reason
`0x010000c0` ("AC OK", with no Power-button bit because VBUS dips briefly
during initial negotiation). When `omm` startup (`0x5a440`) sees AC OK,
`+0x80+0x488 == 0`, and a cradle reported by `usb` (`0x5bf10`, partner type `1`
or `2`), it sets two bytes in its global state: `+0x120a` (`0x5a560`, skip
HDMI-CEC one-touch play once) and `+0x120b` (`0x5a608`, put the console back to
sleep at the HOME menu). Because Atmosphère's `boot2` launches `omm` before SD
card modules [[6]](#references) and `0x5a440` initialises the display before
checking the power-on reason, `0x5a440` can still be running when s2dock
patches `usb`. When that happens, the console sleeps about 11 s later as HOME
starts.

s2dock rewrites both stores atomically (`strb w8` to `strb wzr`,
`omm_no_sleep_after_charger_power_on` and `omm_tv_on_after_charger_power_on`)
and clears either byte in memory (`omm+0x143b4a` and `omm+0x143b4b` on 22.1.0)
during the same debug stop if already `1`:

```
0x5a560  strb wzr, [x20, #0x20a]
0x5a608  strb wzr, [x20, #0x20b]
```

s2dock leaves non-boolean values (`> 1`) alone and skips the HDMI-CEC skip
store on its own if a future firmware removes it.

### Other firmware modules

Across all 52 system modules in firmware 22.1.0, `omm` is the only consumer of
`usb`'s cradle status (`0x5c110`, requiring bit 0 set, bit 15 clear, and
partner type `1` or `2`). It ignores failed LED, firmware-version, and recovery
VDMs, though it sends the LED VDM before turning off the handheld backlight
(`0x5a730`), which is why an unanswered LED VDM stalled TV output by 5 s.

`ptm` (`0100000000000010`) reads the 15 V contract over `usb:pd` without
checking dock VID/PID and sets the charger input limit to 1,200 mA (18 W), the
same as a Switch dock. No handheld charging toast appears because `usb` signals
charger attachment together with docked status (`0x518a4`). `usb` starts the
USB host controller after `DR_SWAP` (`0x1818`) and adds no fixed sleeps before
reporting docked status, while `nvservices` adds about 136 ms of fixed
link-training delays beyond the DPCD `0x0E` waits.

## Building and testing

Building the Switch sysmodule requires `podman` or `docker` (pinned to
`devkitpro/devkita64:20260219` by default). The PC tools and host tests require
Python 3.11+ and a C compiler (`capstone` and `lz4` are optional).

```sh
tools/build-sysmodule.sh                # build exefs.nsp and verify SVCs against s2dock.json
tools/release.sh <tag> [--draft]        # build, test, and package dist/s2dock-<tag>.zip + SHA256SUMS.txt
python3 tools/render-diagrams.py        # regenerate docs/img/*-{dark,light}.svg (--check verifies them)
python -m unittest discover -s tests    # run synthetic resolver, NSO/LZ4, CLI, and sysmodule tests
S2DOCK_SANITIZE=1 python -m unittest discover -s tests  # run with ASan/UBSan enabled
python -m s2dock info  main [main ...]  # inspect build ID and segments of NSO0 files
python -m s2dock check main [main ...] --disasm 2       # run resolve.c on usb, eth, nvservices, or omm NSO0s
```

Synthetic AArch64 fixtures in `tests/asm.py` exercise all four resolvers and
the boot module without firmware binaries. To also run SHA-256 verification and
mutation tests against real firmware 22.1.0 dumps, point `S2DOCK_DUMPS` at a
directory containing `sysmods-22.1.0/<title id>/main`.

`tools/gdb/dock-state.gdb` inspects `usb`'s live dock state over Atmosphère's
GDB stub.

## References

1. Rohm BM92TXX Linux driver patch series (May 2026): <https://ratatoskr.run/linux-gpio/2026/05/8993431/t>
2. mkopec, "Making a €40 USB-C hub work as a Nintendo Switch 2 dock": <https://blog.nozomi.space/posts/sw2_dock/>
3. switchbrew, "Switch 2: Dock": <https://switchbrew.org/wiki/Switch_2:_Dock>
4. switchbrew, "USB services" and "Ethernet services": <https://switchbrew.org/wiki/USB_services>, <https://switchbrew.org/wiki/Ethernet_services>
5. Linux `drivers/net/usb/r8152.c`: <https://github.com/torvalds/linux/blob/master/drivers/net/usb/r8152.c>
6. Atmosphère, `libraries/libstratosphere/source/boot2/boot2_api.board.nintendo_nx.cpp` (`AdditionalLaunchPrograms`, `LaunchPostSdCardBootPrograms`): <https://github.com/Atmosphere-NX/Atmosphere>

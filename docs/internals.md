# Switch 2 dock protocol notes

USB-PD and DisplayPort differences between the Switch dock and Switch 2 dock,
captured with a probe kernel on a phone and compared against firmware 22.1.0.

## The Switch 2 dock

Sources: the Linux `bm92txx` driver [[1]](#references), mkopec's Switch 2
USB-PD capture [[2]](#references), switchbrew
[[3]](#references)[[4]](#references), and direct USB-PD captures taken with a
probe kernel on a phone
([captures/phone-probe-2026-11-25.txt](captures/phone-probe-2026-11-25.txt)).

### Comparison with the Switch dock

| Feature | Switch dock | Switch 2 dock | Stock `usb` / `eth` (22.1.0) |
| --- | --- | --- | --- |
| Identity | `057E:2003` | `057E:2062` | Rejected at `0x52644` |
| Source PDOs | 5 V / 0.5 A, 15 V / 2.6 A | 5 V / 3 A, 9 V / 3 A, 15 V / 2.8 A | Selects 15 V / 2.8 A (42 W, above 39 W minimum) |
| SVIDs | `057E`, `FF01` | `FF01`, `057E` (reversed) | Enters `057E`, then `FF01` |
| DisplayPort capabilities | Bit 19 (receptacle pin D) [[1]](#references) | `0x805` (bit 11, plug pin D) | Aborts with `134-16` at `0x52884` |
| Vendor messages | `057E0000` requests, `057E0040` replies | `057E0001` requests, `057E0041` replies | Sends `057E0000` (rejected with `057E0080`), stalls 5 s in `0x54dd0` |
| Sleep and wake | VDM `0x1C(1)` drops HPD, `0x1C(0)` raises it | Standard DisplayPort exit and re-entry, followed by `Attention` `0x9A` | Skips `0x1C`, leaving HPD high across sleep |
| Front LED | VDM `0x01` (`057E0000 00010101 <value>`) | `057E0001 00000029 <brightness> <on fade> <off fade>`, reply `057E0041 00000029` | Sends `0x01`, rejected by the dock |
| USB hub | Enabled by `usb` with VDM `0x20` 1.3 s after docking starts | Enabled when both USB switches (`057E0001` commands `0x41` and `0x44`) are `1` | Sends neither command |
| LAN adapter | `057E:201B` (RTL8153B) [[4]](#references) | `057E:2065` (RTL8153B, `bcdDevice` `31.00`) [[3]](#references) | Matches none of `eth`'s five filters |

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
`0x44 = 1` from `usb`'s 1.3 s hub timer brings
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
receiver capabilities through bit 7 of DPCD `0x0E`
and passes HDMI-CEC standby and one-touch play through DPCD `0x5C0..0x5DF`.

The dock's USB-C plug sits in a spring-loaded sled and uses pin assignment D
(two DisplayPort lanes, one USB 3 SuperSpeed pair, SBU, and CC). Moulded
extenders such as the JSAUX DB05 depress the sled directly. A passive extension
cable must route all 24 pins including both CC wires, or it works in one plug
orientation only.

## References

1. Rohm BM92TXX Linux driver patch series (May 2026): <https://ratatoskr.run/linux-gpio/2026/05/8993431/t>
2. mkopec, "Making a €40 USB-C hub work as a Nintendo Switch 2 dock": <https://blog.nozomi.space/posts/sw2_dock/>
3. switchbrew, "Switch 2: Dock": <https://switchbrew.org/wiki/Switch_2:_Dock>
4. switchbrew, "USB services" and "Ethernet services": <https://switchbrew.org/wiki/USB_services>, <https://switchbrew.org/wiki/Ethernet_services>
5. Linux `drivers/net/usb/r8152.c`: <https://github.com/torvalds/linux/blob/master/drivers/net/usb/r8152.c>

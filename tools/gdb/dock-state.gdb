# SPDX-License-Identifier: GPL-2.0-or-later
# dock-state.gdb: print the running usb module's dock state over Atmosphere's GDB stub.
#
# Field offsets are those of fw 22.1.0; they were the same on fw 23.5.0.
#
# Setup:
#   1. In sd:/atmosphere/config/system_settings.ini:
#        [atmosphere]
#        enable_htc = u8!0x0
#        enable_standalone_gdbstub = u8!0x1
#      Reboot (listens on TCP <console-ip>:22225).
#   2. Attach, print, and detach promptly (USB-C is paused while attached):
#        gdb -q -x tools/gdb/dock-state.gdb
#        (gdb) target extended-remote <ip>:22225
#        (gdb) info os processes        # find usb pid
#        (gdb) attach <pid>
#        (gdb) monitor get info         # first address under "Modules:" is <base>
#        (gdb) s2dock-state <base>
#        (gdb) detach

set $s2dock_state_offset = 0x34D020
# fw 23.5.0 has the state object 0x1000 lower. 22.1.0's address is not mapped
# there, so the 23.5.0 one is tried first (it is mapped on both). If a future
# firmware unmaps base + 0x34C020 + 0x17D0, GDB stops before `find`; run the
# `find /g` line directly to locate the state object.
set $s2dock_state_offset_2350 = 0x34C020
set $s2dock_power = 0x138898580a283a98
set $s2dock_search = 0x360000

define s2dock-state
  if $argc != 1
    printf "usage: s2dock-state <base address of the usb module>\n"
  else
    set $s2_st = (unsigned long)($arg0) + $s2dock_state_offset_2350
    if *(unsigned long *)($s2_st + 0x17D0) != $s2dock_power
      set $s2_st = (unsigned long)($arg0) + $s2dock_state_offset
    end
    if *(unsigned long *)($s2_st + 0x17D0) != $s2dock_power
      printf "not at a known offset; searching %#lx bytes from base\n", $s2dock_search
      find /g (unsigned long)($arg0), +$s2dock_search, $s2dock_power
      if $numfound == 1
        set $s2_st = (unsigned long)$_ - 0x17D0
        printf "state at base + %#lx (using 22.1.0 field offsets)\n", $s2_st - (unsigned long)($arg0)
      end
    end
    if *(unsigned long *)($s2_st + 0x17D0) != $s2dock_power
      printf "state object not found; check module base\n"
    else
      set $s2_pdo = *(unsigned int *)($s2_st + 0x121C)
      set $s2_rdo = *(unsigned int *)($s2_st + 0x1220)
      set $s2_v = (($s2_pdo >> 10) & 0x3ff) * 50
      set $s2_i = (($s2_rdo >> 10) & 0x3ff) * 10
      printf "state object            %#lx\n", $s2_st
      printf "+0x38  cradle status    0x%08x\n", *(unsigned int *)($s2_st + 0x38)
      printf "+0x50  power fault code %u\n", *(unsigned int *)($s2_st + 0x50)
      printf "+0xE8  plug inserted    %u\n", *(unsigned char *)($s2_st + 0xE8)
      printf "+0xEC  power role       %u  (1 sink, 2 source)\n", *(unsigned int *)($s2_st + 0xEC)
      printf "+0xF0  data role        %u  (1 host, 2 device)\n", *(unsigned int *)($s2_st + 0xF0)
      printf "+0xF4  partner handled  %u\n", *(unsigned char *)($s2_st + 0xF4)
      printf "+0xF5  DisplayPort up   %u\n", *(unsigned char *)($s2_st + 0xF5)
      printf "+0xF6  power too low    %u\n", *(unsigned char *)($s2_st + 0xF6)
      printf "+0x100 device state     0x%08x\n", *(unsigned int *)($s2_st + 0x100)
      printf "+0x104 dock PD fw       0x%08x\n", *(unsigned int *)($s2_st + 0x104)
      printf "+0x108 dock MCU fw      0x%08x\n", *(unsigned int *)($s2_st + 0x108)
      printf "+0x110 vendor ID        0x%04x\n", *(unsigned short *)($s2_st + 0x110)
      printf "+0x11A product ID       0x%04x\n", *(unsigned short *)($s2_st + 0x11A)
      printf "+0x1210 status words    0x%04x 0x%04x\n", *(unsigned short *)($s2_st + 0x1210), *(unsigned short *)($s2_st + 0x1212)
      printf "+0x121C PDO             0x%08x  -> %u mV\n", $s2_pdo, $s2_v
      printf "+0x1220 RDO             0x%08x  -> %u mA\n", $s2_rdo, $s2_i
      printf "contract                %u mW (DisplayPort min %u)\n", $s2_v * $s2_i / 1000, *(unsigned short *)($s2_st + 0x17D4)
    end
  end
end

document s2dock-state
Print usb dock state: s2dock-state <module base address>.
end

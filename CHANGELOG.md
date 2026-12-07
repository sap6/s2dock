# Changelog

## 0.1.0 - 2026-12-07

Initial public release of the `boot2` module (`4200005332444F43`). At each boot
it patches `usb`, `eth`, and `nvservices` in memory, writes a status log to
`config/s2dock/log.txt`, and exits.

- `usb` accepts the Switch 2 dock (`057E:2062`), plug pin assignment D, and
  cradle status reporting. Unsupported legacy vendor requests return
  immediately instead of stalling for 5 s, and dock LED requests are translated
  to the Switch 2 format (`057E0001` command `0x29`) with `057E0041` reply
  acceptance.
- Docked sleep and wake exit DisplayPort (`0x3B3B`) before sleep and re-enter
  on full wake, including after a sleep-time plug alert (untested).
- The 1.3 s hub timer enables the dock's USB switches (`0x41 = 1`, `0x44 = 1`)
  so downstream USB-A ports and LAN enumerate reliably.
- Booting in the dock lets `usb` re-dock while already USB host, sends a
  USB-PD soft reset (falling back to hard reset), and suppresses `omm`'s AC-OK
  sleep-on-boot and HDMI-CEC skip flags so the console lands on the TV lock
  screen.
- `nvservices` masks DPCD `0x0E` (`TRAINING_AUX_RD_INTERVAL`) to bits 6:0 so DP
  1.3+ sinks do not add 512 ms per link-training wait.
- `eth` falls back to the Switch 2 dock's RTL8153B (`057E:2065`) when the
  Switch dock LAN query (`057E:201B`) returns no match.
- Optional patch groups skip individually on mismatch with a log note. Empty
  flag files (`no-eth`, `no-display`, `no-usb-switches`, `no-boot-dock`) in
  `config/s2dock` disable parts manually.
- PC tooling includes `python -m s2dock info` / `check` and containerised build
  and release scripts (`tools/build-sysmodule.sh`, `tools/release.sh`).

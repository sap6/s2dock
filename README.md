<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/img/hero-dark.svg">
    <source media="(prefers-color-scheme: light)" srcset="docs/img/hero-light.svg">
    <img src="docs/img/hero-dark.svg" width="100%" alt="s2dock: a Switch docked in a Switch 2 dock, with a picture on the TV">
  </picture>
</p>

**s2dock** is an [Atmosphère](https://github.com/Atmosphere-NX/Atmosphere) boot
module that lets a Switch use the Switch 2 dock.

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/img/onedock-dark.svg">
    <source media="(prefers-color-scheme: light)" srcset="docs/img/onedock-light.svg">
    <img src="docs/img/onedock-dark.svg" width="100%" alt="Before: a Switch dock for the Switch and a Switch 2 dock for the Switch 2. With s2dock and a dock adapter: the Switch 2 dock for both">
  </picture>
</p>

Because the Switch and Switch OLED do not physically fit in the Switch 2 dock's
slot, you need a USB-C dock adapter. Only dbrand's Killswitch dock adapter
(also sold separately) has been tested. Moulded Switch 2 dock extenders such as
the JSAUX DB05 and FYOUNG, as well as 24-pin USB4 extension cables such as the
Cable Matters 201414, match the required pinout but have not been tested yet.

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/img/adapter-dark.svg">
    <source media="(prefers-color-scheme: light)" srcset="docs/img/adapter-light.svg">
    <img src="docs/img/adapter-dark.svg" width="560" alt="A Switch and a Switch 2, each sitting in a dock adapter in front of a Switch 2 dock">
  </picture>
</p>

| Status | Features |
| --- | --- |
| **Working** | 1080p HDMI video and audio · 15 V / 18 W charging · HDMI-CEC TV power · dock LED · dock USB ports · docked sleep and wake (Power button or controller HOME) · booting while docked |
| **Untested** | Wired LAN (implemented, not tested yet. Please open a [test report](https://github.com/sap6/s2dock/issues/new?template=test-report.yml) if you try it) |
| **Not supported** | Dock firmware updates |

## Install

1. Download the latest zip from [Releases](https://github.com/sap6/s2dock/releases) and extract it to the
   root of your SD card.
2. Reboot into Atmosphère.

At each boot, s2dock patches the running `usb`, `eth`, and `nvservices` system
modules in memory, writes a status line per module to `config/s2dock/log.txt`,
and exits with nothing left running in the background. Patch sites are resolved
dynamically at boot so the module can survive firmware updates. If a site or
module no longer matches, it is skipped and logged.

To uninstall, delete `atmosphere/contents/4200005332444F43` and reboot.

Technical details, flag files, protocol notes, and build instructions can be
found in [docs/internals.md](docs/internals.md).

Thanks to [Morphe Patches](https://github.com/MorpheApp/morphe-patches) for the
dynamic patching inspiration, the Linux
[bm92txx](https://ratatoskr.run/linux-gpio/2026/05/8993431/t) driver and
[Switchroot](https://github.com/switchroot) for BM92T36 register documentation,
[mkopec's Switch 2 dock write-up](https://blog.nozomi.space/posts/sw2_dock/) for
Switch 2 dock USB-PD and USB switch analysis,
[sys-dock](https://github.com/masagrator/sys-dock) as a prior Switch dock
sysmodule reference, and [Atmosphère](https://github.com/Atmosphere-NX/Atmosphere),
[switchbrew](https://switchbrew.org), and
[libnx](https://github.com/switchbrew/libnx).

This repository contains no Nintendo code, firmware, or keys, and was built for
interoperability between my own Switch and Switch 2 dock. Licensed under
[GPLv2 or later](LICENSE). Use at your own risk.

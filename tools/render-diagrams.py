#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Generate the light and dark README SVG diagrams in docs/img/.

  python3 tools/render-diagrams.py          write all SVGs
  python3 tools/render-diagrams.py --check  verify committed SVGs match
"""

from __future__ import annotations

import argparse
import sys
import xml.etree.ElementTree as ET
from dataclasses import dataclass
from pathlib import Path

OUT_DIR = Path(__file__).resolve().parent.parent / "docs" / "img"
FONT_FAMILY = (
    'ui-monospace, "SF Mono", "JetBrains Mono", Menlo, Consolas, "DejaVu Sans Mono", monospace'
)


@dataclass(frozen=True)
class Theme:
    name: str
    card_bg: str
    card_stroke: str
    card_stroke_opacity: str
    dot_fill: str
    dot_opacity: str
    divider_stroke: str
    divider_opacity: str
    head: str
    label: str
    accent: str
    cyan: str
    coral: str
    cable_track: str
    dotted_arrow: str
    tv_bezel: str
    tv_stroke: str
    tv_stand: str
    tv_screen_bg: str
    dock2_back: str
    dock2_back_stroke: str
    dock2_slot: str
    dock2_front: str
    dock2_front_stroke: str
    dock2_highlight_opacity: str
    dock2_led: str
    dock1_back: str
    dock1_back_stroke: str | None
    dock1_slot: str
    dock1_slot_opacity: str
    dock1_front: str
    dock1_front_stroke: str | None
    dock1_crease: str
    dock1_crease_opacity: str
    sw1_joy_stroke: str | None
    sw1_body_fill: str
    sw1_body_stroke: str
    sw2_joy_fill: str
    sw2_joy_stroke: str | None
    sw2_body_fill: str
    sw2_body_stroke: str
    sw2_btn: str
    adapter_pin: str
    adapter_body: str
    adapter_stroke: str
    adapter_stroke_opacity: str
    cradle_fill: str
    cradle_stroke: str
    cradle_highlight_opacity: str
    shadow_opacity: str
    glass_bg: str
    glass_tint_opacity: str
    glass_band_scale: float
    glass_edge_opacity: str


DARK = Theme(
    name="dark",
    card_bg="#0d1016",
    card_stroke="#ffffff",
    card_stroke_opacity="0.09",
    dot_fill="#ffffff",
    dot_opacity="0.055",
    divider_stroke="#ffffff",
    divider_opacity="0.08",
    head="#eef2f8",
    label="#8c96ad",
    accent="#3fd8ff",
    cyan="#3fd8ff",
    coral="#ff5a6e",
    cable_track="#31394c",
    dotted_arrow="#58627a",
    tv_bezel="#0d1016",
    tv_stroke="#5a657d",
    tv_stand="#5a657d",
    tv_screen_bg="#1a2130",
    dock2_back="#171b24",
    dock2_back_stroke="#394154",
    dock2_slot="#06080c",
    dock2_front="#212735",
    dock2_front_stroke="#485166",
    dock2_highlight_opacity="0.06",
    dock2_led="#4ade80",
    dock1_back="#b9c0cc",
    dock1_back_stroke=None,
    dock1_slot="#0d1016",
    dock1_slot_opacity="0.55",
    dock1_front="#eef1f6",
    dock1_front_stroke=None,
    dock1_crease="#0d1016",
    dock1_crease_opacity="0.08",
    sw1_joy_stroke=None,
    sw1_body_fill="#0d1016",
    sw1_body_stroke="#2d3445",
    sw2_joy_fill="#262b36",
    sw2_joy_stroke=None,
    sw2_body_fill="#0d1016",
    sw2_body_stroke="#2d3445",
    sw2_btn="#606a80",
    adapter_pin="#8c96ad",
    adapter_body="#cfd7e6",
    adapter_stroke="#ffffff",
    adapter_stroke_opacity="0.45",
    cradle_fill="#282f3e",
    cradle_stroke="#667085",
    cradle_highlight_opacity="0.08",
    shadow_opacity="0",
    glass_bg="#0e121b",
    glass_tint_opacity="0.025",
    glass_band_scale=1.0,
    glass_edge_opacity="0.08",
)

LIGHT = Theme(
    name="light",
    card_bg="#f6f8fa",
    card_stroke="#d0d7de",
    card_stroke_opacity="1",
    dot_fill="#1f2328",
    dot_opacity="0.055",
    divider_stroke="#d0d7de",
    divider_opacity="1",
    head="#1f2328",
    label="#57606a",
    accent="#0284c7",
    cyan="#0ea5e9",
    coral="#f43f5e",
    cable_track="#cbd5e1",
    dotted_arrow="#8c959f",
    tv_bezel="#1e2430",
    tv_stroke="#475569",
    tv_stand="#64748b",
    tv_screen_bg="#182030",
    dock2_back="#1f2430",
    dock2_back_stroke="#475569",
    dock2_slot="#090c12",
    dock2_front="#2c3344",
    dock2_front_stroke="#526075",
    dock2_highlight_opacity="0.11",
    dock2_led="#22c55e",
    dock1_back="#cbd5e1",
    dock1_back_stroke="#94a3b8",
    dock1_slot="#1e293b",
    dock1_slot_opacity="0.65",
    dock1_front="#ffffff",
    dock1_front_stroke="#94a3b8",
    dock1_crease="#64748b",
    dock1_crease_opacity="0.2",
    sw1_joy_stroke=' stroke="#1f2328" stroke-opacity="0.18" stroke-width="1.4"',
    sw1_body_fill="#161b24",
    sw1_body_stroke="#3b4559",
    sw2_joy_fill="#2c3240",
    sw2_joy_stroke=' stroke="#1f2328" stroke-opacity="0.22" stroke-width="1.2"',
    sw2_body_fill="#161b24",
    sw2_body_stroke="#3b4559",
    sw2_btn="#75829a",
    adapter_pin="#64748b",
    adapter_body="#ffffff",
    adapter_stroke="#64748b",
    adapter_stroke_opacity="1",
    cradle_fill="#2f3747",
    cradle_stroke="#5b677d",
    cradle_highlight_opacity="0.12",
    shadow_opacity="0.09",
    glass_bg="#0c1018",
    glass_tint_opacity="0.04",
    glass_band_scale=1.35,
    glass_edge_opacity="0.13",
)


def _fmt(v: float) -> str:
    return f"{v:.1f}"


def _home_screen(x: float, y: float, w: float, h: float, bg: str, focus: str) -> str:
    sx = w / 190.0
    sy = h / 108.0
    tile = 46.2 * min(sx, sy)
    gap = 10.5 * sx
    tx0 = x + (w - (3 * tile + 2 * gap)) / 2
    ty = y + h * 0.28
    icon_y = y + h * 0.85
    icon_r = 3.9 * min(sx, sy)
    icon_step = 19.0 * sx
    icon_x0 = x + w / 2 - 2 * icon_step
    icons = "".join(
        f'<circle cx="{_fmt(icon_x0 + i * icon_step)}" cy="{_fmt(icon_y)}" r="{_fmt(icon_r)}" fill="#353f54"/>'
        for i in range(5)
    )
    return (
        f'<rect x="{x:g}" y="{y:g}" width="{w:g}" height="{h:g}" rx="3" fill="{bg}"/>'
        f'<circle cx="{_fmt(x + 19.2 * sx)}" cy="{_fmt(y + 15.1 * sy)}" r="{_fmt(4.5 * min(sx, sy))}" fill="#5b6680"/>'
        f'<rect x="{_fmt(x + 140.6 * sx)}" y="{_fmt(y + 13.1 * sy)}" width="{_fmt(19.0 * sx)}" height="3.5" rx="1.75" fill="#465066"/>'
        f'<rect x="{_fmt(x + 163.4 * sx)}" y="{_fmt(y + 13.1 * sy)}" width="{_fmt(11.4 * sx)}" height="3.5" rx="1.75" fill="#5b6680"/>'
        f'<rect x="{_fmt(tx0)}" y="{_fmt(ty)}" width="{_fmt(tile)}" height="{_fmt(tile)}" rx="3.5" fill="#232c40" stroke="{focus}" stroke-width="2.2"/>'
        f'<rect x="{_fmt(tx0 + tile + gap)}" y="{_fmt(ty)}" width="{_fmt(tile)}" height="{_fmt(tile)}" rx="3.5" fill="#202738"/>'
        f'<rect x="{_fmt(tx0 + 2 * (tile + gap))}" y="{_fmt(ty)}" width="{_fmt(tile)}" height="{_fmt(tile)}" rx="3.5" fill="#202738"/>'
        f'<rect x="{_fmt(tx0 + tile * 0.22)}" y="{_fmt(ty + tile * 0.24)}" width="{_fmt(tile * 0.56)}" height="{_fmt(tile * 0.26)}" rx="2" fill="{focus}" fill-opacity="0.35"/>'
        f'<rect x="{_fmt(tx0 + tile * 0.22)}" y="{_fmt(ty + tile * 0.60)}" width="{_fmt(tile * 0.36)}" height="{_fmt(tile * 0.14)}" rx="1.5" fill="#7f8ca8" fill-opacity="0.45"/>'
        f"{icons}"
    )


def _off_screen_glass(x: float, y: float, w: float, h: float, clip_id: str, theme: Theme) -> str:
    dx = h * 0.48
    bands = [
        (0.14, 0.24, "#dce8ff", 0.032),
        (0.37, 0.52, "#e4eeff", 0.062),
        (0.555, 0.595, "#ffffff", 0.095),
        (0.62, 0.635, "#ffffff", 0.045),
        (0.79, 0.87, "#dce8ff", 0.038),
        (0.895, 0.915, "#ffffff", 0.065),
    ]
    paths = []
    for f0, f1, fill, op in bands:
        x0 = x + w * f0
        x1 = x + w * f1
        adj = min(op * theme.glass_band_scale, 0.20)
        paths.append(
            f'<path d="M{_fmt(x0)} {y:g} H{_fmt(x1)} L{_fmt(x1 - dx)} {y + h:g} H{_fmt(x0 - dx)} Z"'
            f' fill="{fill}" fill-opacity="{adj:.3f}"/>'
        )
    return (
        f'<g clip-path="url(#{clip_id})">'
        f'<rect x="{x:g}" y="{y:g}" width="{w:g}" height="{h:g}" rx="3" fill="{theme.glass_bg}"/>'
        f'<rect x="{x:g}" y="{y:g}" width="{w:g}" height="4" fill="#04060a" fill-opacity="0.65"/>'
        f'<path d="M{x:g} {y:g} H{x + w:g} V{_fmt(y + h * 0.36)} L{x:g} {_fmt(y + h * 0.18)} Z"'
        f' fill="#9fb8e8" fill-opacity="{theme.glass_tint_opacity}"/>'
        + "".join(paths)
        + f'<path d="M{x + 3:g} {_fmt(y + 0.8)} H{x + w - 3:g}" stroke="#ffffff" stroke-opacity="{theme.glass_edge_opacity}" stroke-width="1"/>'
        f'<path d="M{x + 3:g} {_fmt(y + h - 0.8)} H{x + w - 3:g}" stroke="#ffffff" stroke-opacity="0.045" stroke-width="1"/>'
        f"</g>"
        f'<rect x="{x:g}" y="{y:g}" width="{w:g}" height="{h:g}" rx="3" fill="none" stroke="#ffffff" stroke-opacity="0.065" stroke-width="1"/>'
    )


def _switch1(tx: float, ty: float, scale: float, theme: Theme, screen_clip: str | None = None) -> str:
    joy_stroke = theme.sw1_joy_stroke or ""
    screen = (
        _off_screen_glass(55, 8, 190, 108, screen_clip, theme)
        if screen_clip
        else _home_screen(55, 8, 190, 108, "#161b26", "#3fd8ff")
    )
    return (
        f'  <g transform="translate({_fmt(tx)} {_fmt(ty)}) scale({scale:g})">\n'
        f'    <path d="M46 0 H24 a24 24 0 0 0 -24 24 V102 a24 24 0 0 0 24 24 H46 Z" fill="#cfb470"{joy_stroke}/>\n'
        f'    <path d="M254 0 H276 a24 24 0 0 1 24 24 V102 a24 24 0 0 1 -24 24 H254 Z" fill="#cfb470"{joy_stroke}/>\n'
        f'    <path d="M4 60 L42 50 V122 H24 a20 20 0 0 1 -20 -20 Z" fill="#5a8263"/>\n'
        f'    <path d="M296 60 L258 50 V122 H276 a20 20 0 0 0 20 -20 Z" fill="#f3efe4"/>\n'
        f'    <rect x="46" y="0" width="208" height="126" rx="4" fill="{theme.sw1_body_fill}" stroke="{theme.sw1_body_stroke}" stroke-width="1.5"/>\n'
        f"    {screen}\n"
        f'    <circle cx="22" cy="38" r="10.5" fill="#1b1b1e"/><circle cx="22" cy="38" r="6" fill="#35353a"/>\n'
        f'    <g fill="#1b1b1e"><circle cx="22" cy="66" r="3.8"/><circle cx="22" cy="86" r="3.8"/><circle cx="12" cy="76" r="3.8"/><circle cx="32" cy="76" r="3.8"/></g>\n'
        f'    <rect x="28" y="13" width="9" height="2.6" rx="1.3" fill="#1b1b1e"/>\n'
        f'    <rect x="26" y="101" width="8" height="8" rx="2" fill="#1b1b1e"/>\n'
        f'    <path d="M263 14.3 h9 M267.5 9.8 v9" stroke="#1b1b1e" stroke-width="2.6" stroke-linecap="round"/>\n'
        f'    <g fill="#1b1b1e"><circle cx="278" cy="28" r="3.8"/><circle cx="278" cy="48" r="3.8"/><circle cx="268" cy="38" r="3.8"/><circle cx="288" cy="38" r="3.8"/></g>\n'
        f'    <circle cx="278" cy="76" r="10.5" fill="#1b1b1e"/><circle cx="278" cy="76" r="6" fill="#35353a"/>\n'
        f'    <circle cx="270" cy="105" r="4.2" fill="none" stroke="#1b1b1e" stroke-width="2"/>\n'
        f"  </g>"
    )


def _switch2(tx: float, ty: float, scale: float, theme: Theme, screen_clip: str | None = None) -> str:
    joy_stroke = theme.sw2_joy_stroke or ""
    screen = (
        _off_screen_glass(57, 7, 216, 124, screen_clip, theme)
        if screen_clip
        else _home_screen(57, 7, 216, 124, "#161b26", "#ff5a6e")
    )
    return (
        f'  <g transform="translate({_fmt(tx)} {_fmt(ty)}) scale({scale:g})">\n'
        f'    <path d="M49 0 H26 a26 26 0 0 0 -26 26 V112 a26 26 0 0 0 26 26 H49 Z" fill="{theme.sw2_joy_fill}"{joy_stroke}/>\n'
        f'    <path d="M281 0 H304 a26 26 0 0 1 26 26 V112 a26 26 0 0 1 -26 26 H281 Z" fill="{theme.sw2_joy_fill}"{joy_stroke}/>\n'
        f'    <rect x="45" y="0" width="4" height="138" fill="{theme.cyan}"/><rect x="281" y="0" width="4" height="138" fill="{theme.coral}"/>\n'
        f'    <rect x="49" y="0" width="232" height="138" rx="4" fill="{theme.sw2_body_fill}" stroke="{theme.sw2_body_stroke}" stroke-width="1.5"/>\n'
        f"    {screen}\n"
        f'    <circle cx="24" cy="42" r="12.5" fill="{theme.cyan}"/><circle cx="24" cy="42" r="10.5" fill="#12141b"/><circle cx="24" cy="42" r="6" fill="{theme.sw2_btn}"/>\n'
        f'    <g fill="{theme.sw2_btn}"><circle cx="24" cy="74" r="4"/><circle cx="24" cy="96" r="4"/><circle cx="13" cy="85" r="4"/><circle cx="35" cy="85" r="4"/></g>\n'
        f'    <rect x="31" y="14" width="9" height="2.6" rx="1.3" fill="{theme.sw2_btn}"/>\n'
        f'    <rect x="28" y="112" width="8" height="8" rx="2" fill="{theme.sw2_btn}"/>\n'
        f'    <path d="M289 15.3 h9 M293.5 10.8 v9" stroke="{theme.sw2_btn}" stroke-width="2.6" stroke-linecap="round"/>\n'
        f'    <g fill="{theme.sw2_btn}"><circle cx="306" cy="31" r="4"/><circle cx="306" cy="53" r="4"/><circle cx="295" cy="42" r="4"/><circle cx="317" cy="42" r="4"/></g>\n'
        f'    <circle cx="306" cy="85" r="12.5" fill="{theme.coral}"/><circle cx="306" cy="85" r="10.5" fill="#12141b"/><circle cx="306" cy="85" r="6" fill="{theme.sw2_btn}"/>\n'
        f'    <circle cx="297" cy="115" r="4.2" fill="none" stroke="{theme.sw2_btn}" stroke-width="2"/>\n'
        f"  </g>"
    )


def _shadow(cx: float, cy: float, rx: float, ry: float, theme: Theme) -> str:
    if theme.shadow_opacity == "0":
        return ""
    return f'  <ellipse cx="{_fmt(cx)}" cy="{_fmt(cy)}" rx="{_fmt(rx)}" ry="{_fmt(ry)}" fill="#0f172a" fill-opacity="{theme.shadow_opacity}"/>\n'


def _dock2_back(tx: float, ty: float, scale: float, theme: Theme) -> str:
    return (
        f'  <g transform="translate({_fmt(tx)} {_fmt(ty)}) scale({scale:g})">'
        f'<rect width="250" height="120" rx="36" fill="{theme.dock2_back}" stroke="{theme.dock2_back_stroke}" stroke-width="1.5"/>'
        f'<rect x="26" y="8" width="198" height="9" rx="4.5" fill="{theme.dock2_slot}"/></g>'
    )


def _dock2_front(tx: float, ty: float, scale: float, theme: Theme, led: bool = False) -> str:
    led_svg = f'<rect x="34" y="96" width="10" height="4" rx="2" fill="{theme.dock2_led}"/>' if led else ""
    return (
        f'  <g transform="translate({_fmt(tx)} {_fmt(ty)}) scale({scale:g})">'
        f'<rect y="26" width="250" height="94" rx="36" fill="{theme.dock2_front}" stroke="{theme.dock2_front_stroke}" stroke-width="1.5"/>'
        f'<path d="M40 44 h170" stroke="#ffffff" stroke-opacity="{theme.dock2_highlight_opacity}" stroke-width="2"/>'
        f"{led_svg}</g>"
    )


def _dock2_whole(tx: float, ty: float, scale: float, theme: Theme) -> str:
    return (
        f'  <g transform="translate({_fmt(tx)} {_fmt(ty)}) scale({scale:g})">'
        f'<rect width="250" height="120" rx="36" fill="{theme.dock2_back}" stroke="{theme.dock2_back_stroke}" stroke-width="1.5"/>'
        f'<rect x="26" y="8" width="198" height="9" rx="4.5" fill="{theme.dock2_slot}"/>'
        f'<rect y="26" width="250" height="94" rx="36" fill="{theme.dock2_front}" stroke="{theme.dock2_front_stroke}" stroke-width="1.5"/>'
        f'<path d="M40 44 h170" stroke="#ffffff" stroke-opacity="{theme.dock2_highlight_opacity}" stroke-width="2"/></g>'
    )


def _dock1_whole(tx: float, ty: float, scale: float, theme: Theme) -> str:
    back_s = f' stroke="{theme.dock1_back_stroke}" stroke-width="1.5"' if theme.dock1_back_stroke else ""
    front_s = f' stroke="{theme.dock1_front_stroke}" stroke-width="1.5"' if theme.dock1_front_stroke else ""
    return (
        f'  <g transform="translate({_fmt(tx)} {_fmt(ty)}) scale({scale:g})">'
        f'<rect width="220" height="120" rx="14" fill="{theme.dock1_back}"{back_s}/>'
        f'<rect x="14" y="7" width="192" height="9" rx="4.5" fill="{theme.dock1_slot}" fill-opacity="{theme.dock1_slot_opacity}"/>'
        f'<rect y="22" width="220" height="98" rx="14" fill="{theme.dock1_front}"{front_s}/>'
        f'<path d="M18 40 h184" stroke="{theme.dock1_crease}" stroke-opacity="{theme.dock1_crease_opacity}" stroke-width="2"/></g>'
    )


def _card_shell(w: int, h: int, aria: str, theme: Theme, extra_defs: str, styles: list[str], body: str) -> str:
    style_lines = "\n".join(f"    {line}" for line in styles)
    border_op = "" if theme.card_stroke_opacity == "1" else f' stroke-opacity="{theme.card_stroke_opacity}"'
    return (
        f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w} {h}" role="img" aria-label="{aria}">\n'
        f"  <defs>\n"
        f'    <pattern id="dots" width="24" height="24" patternUnits="userSpaceOnUse">'
        f'<circle cx="2" cy="2" r="1" fill="{theme.dot_fill}" fill-opacity="{theme.dot_opacity}"/></pattern>\n'
        f'    <clipPath id="card"><rect width="{w}" height="{h}" rx="24"/></clipPath>\n'
        f"{extra_defs}"
        f"  </defs>\n"
        f"  <style>\n"
        f"    text {{ font-family: {FONT_FAMILY}; }}\n"
        f"{style_lines}\n"
        f"  </style>\n"
        f'  <g clip-path="url(#card)">\n'
        f'    <rect width="{w}" height="{h}" fill="{theme.card_bg}"/>\n'
        f'    <rect width="{w}" height="{h}" fill="url(#dots)"/>\n'
        f"  </g>\n"
        f'  <rect x="0.5" y="0.5" width="{w - 1}" height="{h - 1}" rx="23.5" fill="none" stroke="{theme.card_stroke}"{border_op}/>\n'
        f"\n"
        f"{body}\n"
        f"</svg>\n"
    )


def render_hero(theme: Theme) -> str:
    tv_screen = _home_screen(8, 8, 172, 98, theme.tv_screen_bg, "#3fd8ff")
    body = (
        f'  <text x="76" y="228" font-size="112" font-weight="700" fill="{theme.head}" letter-spacing="-4">s2dock</text>\n'
        f'  <rect x="82" y="252" width="179" height="4" rx="2" fill="{theme.cyan}"/>\n'
        f'  <rect x="273" y="252" width="179" height="4" rx="2" fill="{theme.coral}"/>\n'
        f"\n"
        f'  <g transform="translate(956 54)">\n'
        f'    <text class="label" x="94" y="-14" text-anchor="middle">tv</text>\n'
        f'    <rect width="188" height="114" rx="10" fill="{theme.tv_bezel}" stroke="{theme.tv_stroke}" stroke-width="2"/>\n'
        f"    {tv_screen}\n"
        f'    <path d="M94 114 v14 M60 128 h68" stroke="{theme.tv_stand}" stroke-width="3" stroke-linecap="round"/>\n'
        f"  </g>\n"
        f'  <path d="M912 296 C 984 296, 1004 260, 1004 170" fill="none" stroke="{theme.cable_track}" stroke-width="5" stroke-linecap="round"/>\n'
        f'  <path class="flow" d="M912 296 C 984 296, 1004 260, 1004 170" fill="none" stroke="{theme.accent}" stroke-width="3" stroke-linecap="round"/>\n'
        f"\n"
        f'  <text class="label" x="756" y="114" text-anchor="middle">switch</text>\n'
        + _shadow(756, 358, 136, 7, theme)
        + _dock2_back(599.8, 208.0, 1.25, theme) + "\n"
        + _switch1(618.0, 130.0, 0.92, theme, screen_clip="sw-scr") + "\n"
        + _dock2_front(599.8, 208.0, 1.25, theme, led=True) + "\n"
        + '  <text class="label" x="756" y="380" text-anchor="middle">switch 2 dock</text>'
    )
    return _card_shell(
        1200,
        404,
        "s2dock: a switch docked in a switch 2 dock, with a picture on the tv",
        theme,
        '    <clipPath id="sw-scr"><rect x="55" y="8" width="190" height="108" rx="3"/></clipPath>\n',
        [
            f".label {{ font-size: 15px; fill: {theme.label}; letter-spacing: 0.4px; }}",
            ".flow { stroke-dasharray: 3 15; animation: flow 1.1s linear infinite; }",
            "@keyframes flow { to { stroke-dashoffset: -18; } }",
            "@media (prefers-reduced-motion: reduce) { .flow { animation: none; } }",
        ],
        body,
    )


def render_onedock(theme: Theme) -> str:
    div_op = "" if theme.divider_opacity == "1" else f' stroke-opacity="{theme.divider_opacity}"'
    adap_op = "" if theme.adapter_stroke_opacity == "1" else f' stroke-opacity="{theme.adapter_stroke_opacity}"'
    body = (
        f'  <path d="M600 40 V414" stroke="{theme.divider_stroke}"{div_op}/>\n'
        f"\n"
        f'  <text class="eyebrow" x="48" y="56">before</text>\n'
        f'  <text class="head" x="48" y="90">one dock for each console</text>\n'
        f'  <text class="label" x="170" y="138" text-anchor="middle">switch</text>\n'
        + _switch1(80.0, 152.0, 0.6, theme) + "\n"
        + f'  <path d="M170 238 C 170 264, 170 250, 170 280" fill="none" stroke="{theme.dotted_arrow}" stroke-width="3" stroke-linecap="round" stroke-dasharray="1 9"/>'
        f'<path d="M164 272 L170 280 L176 272" fill="none" stroke="{theme.dotted_arrow}" stroke-width="3" stroke-linecap="round" stroke-linejoin="round"/>\n'
        + _shadow(170, 385, 76, 5, theme)
        + _dock1_whole(84.2, 290.0, 0.78, theme) + "\n"
        + '  <text class="label" x="170" y="416" text-anchor="middle">switch dock</text>\n'
        "\n"
        '  <text class="label" x="430" y="138" text-anchor="middle">switch 2</text>\n'
        + _switch2(331.0, 148.0, 0.6, theme) + "\n"
        + f'  <path d="M430 238 C 430 264, 430 250, 430 280" fill="none" stroke="{theme.dotted_arrow}" stroke-width="3" stroke-linecap="round" stroke-dasharray="1 9"/>'
        f'<path d="M424 272 L430 280 L436 272" fill="none" stroke="{theme.dotted_arrow}" stroke-width="3" stroke-linecap="round" stroke-linejoin="round"/>\n'
        + _shadow(430, 385, 86, 5, theme)
        + _dock2_whole(332.5, 290.0, 0.78, theme) + "\n"
        + '  <text class="label" x="430" y="416" text-anchor="middle">switch 2 dock</text>\n'
        "\n"
        '  <text class="eyebrow accent" x="648" y="56">with s2dock</text>\n'
        '  <text class="head" x="648" y="90">one dock for both</text>\n'
        '  <text class="label" x="750" y="138" text-anchor="middle">switch</text>\n'
        + _switch1(660.0, 152.0, 0.6, theme) + "\n"
        + '  <text class="label" x="1050" y="138" text-anchor="middle">switch 2</text>\n'
        + _switch2(951.0, 148.0, 0.6, theme) + "\n"
        + f'  <rect x="743" y="228" width="14" height="7" rx="2" fill="{theme.adapter_pin}"/>\n'
        f'  <rect x="722" y="234" width="56" height="20" rx="6" fill="{theme.adapter_body}" stroke="{theme.adapter_stroke}"{adap_op} stroke-width="1.2"/>\n'
        f'  <rect x="741" y="254" width="18" height="6" rx="2" fill="{theme.adapter_pin}"/>\n'
        f'  <text class="label accent" x="790" y="249">dock adapter</text>\n'
        f'  <path d="M750 262 C 750 288, 860 252, 860 282" fill="none" stroke="{theme.cable_track}" stroke-width="5" stroke-linecap="round"/>'
        f'<path class="flow" d="M750 262 C 750 288, 860 252, 860 282" fill="none" stroke="{theme.accent}" stroke-width="3" stroke-linecap="round"/>'
        f'<path d="M854 274 L860 282 L866 274" fill="none" stroke="{theme.accent}" stroke-width="3" stroke-linecap="round" stroke-linejoin="round"/>\n'
        f'  <path d="M1050 238 C 1050 264, 940 252, 940 282" fill="none" stroke="{theme.dotted_arrow}" stroke-width="3" stroke-linecap="round" stroke-dasharray="1 9"/>'
        f'<path d="M934 274 L940 282 L946 274" fill="none" stroke="{theme.dotted_arrow}" stroke-width="3" stroke-linecap="round" stroke-linejoin="round"/>\n'
        + _shadow(900, 385, 86, 5, theme)
        + _dock2_whole(802.5, 290.0, 0.78, theme) + "\n"
        + '  <text class="label" x="900" y="416" text-anchor="middle">switch 2 dock</text>'
    )
    return _card_shell(
        1200,
        444,
        "before: a switch dock for the switch and a switch 2 dock for the switch 2. with s2dock and a dock adapter: the switch 2 dock for both",
        theme,
        "",
        [
            f".label {{ font-size: 15px; fill: {theme.label}; letter-spacing: 0.4px; }}",
            f".eyebrow {{ font-size: 14px; fill: {theme.label}; letter-spacing: 1px; }}",
            f".head {{ font-size: 23px; font-weight: 700; fill: {theme.head}; }}",
            f".accent {{ fill: {theme.accent}; }}",
            ".flow { stroke-dasharray: 3 15; animation: flow 1.1s linear infinite; }",
            "@keyframes flow { to { stroke-dashoffset: -18; } }",
            "@media (prefers-reduced-motion: reduce) { .flow { animation: none; } }",
        ],
        body,
    )


def render_adapter(theme: Theme) -> str:
    body = (
        '  <text class="eyebrow" x="48" y="56">example: dbrand killswitch dock adapter</text>\n'
        '  <text class="label" x="190" y="99" text-anchor="middle">switch</text>\n'
        + _shadow(190, 254, 92, 4.5, theme)
        + _dock2_back(80.0, 113.3, 0.88, theme) + "\n"
        + _switch1(58.0, 129.1, 0.88, theme, screen_clip="sw1-scr") + "\n"
        + f'  <rect x="92.3" y="218.9" width="195.4" height="33.4" rx="6.2" fill="{theme.cradle_fill}" stroke="{theme.cradle_stroke}" stroke-width="1.5"/>'
        f'<path d="M104.3 227.7 H275.7" stroke="#ffffff" stroke-opacity="{theme.cradle_highlight_opacity}" stroke-width="2"/>\n'
        + '  <text class="label" x="517" y="89" text-anchor="middle">switch 2</text>\n'
        + _shadow(517, 254, 102, 4.5, theme)
        + _dock2_back(407.0, 102.7, 0.88, theme) + "\n"
        + _switch2(371.8, 118.6, 0.88, theme, screen_clip="sw2-scr") + "\n"
        + f'  <rect x="409.6" y="218.9" width="214.9" height="33.4" rx="6.2" fill="{theme.cradle_fill}" stroke="{theme.cradle_stroke}" stroke-width="1.5"/>'
        f'<path d="M421.6 227.7 H612.4" stroke="#ffffff" stroke-opacity="{theme.cradle_highlight_opacity}" stroke-width="2"/>'
    )
    return _card_shell(
        720,
        294,
        "a switch and a switch 2, each sitting in a killswitch dock adapter in front of a switch 2 dock",
        theme,
        '    <clipPath id="sw1-scr"><rect x="55" y="8" width="190" height="108" rx="3"/></clipPath>\n'
        '    <clipPath id="sw2-scr"><rect x="57" y="7" width="216" height="124" rx="3"/></clipPath>\n',
        [
            f".label {{ font-size: 15px; fill: {theme.label}; letter-spacing: 0.4px; }}",
            f".eyebrow {{ font-size: 14px; fill: {theme.label}; letter-spacing: 1px; }}",
        ],
        body,
    )


DIAGRAMS = (
    ("hero", render_hero),
    ("onedock", render_onedock),
    ("adapter", render_adapter),
)
THEMES = (DARK, LIGHT)
FORBIDDEN_TAGS = ("linearGradient", "radialGradient", "filter", "feGaussianBlur")


def _validate_svg(name: str, text: str) -> None:
    root = ET.fromstring(text)
    for elem in root.iter():
        tag = elem.tag.split("}")[-1]
        if tag in FORBIDDEN_TAGS:
            raise ValueError(f"{name}: forbidden SVG element <{tag}>")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Generate or verify docs/img/ light and dark SVGs.")
    parser.add_argument("--check", action="store_true", help="exit non-zero if any SVG differs from generator output")
    args = parser.parse_args(argv)

    expected = {}
    for stem, render in DIAGRAMS:
        for theme in THEMES:
            filename = f"{stem}-{theme.name}.svg"
            svg = render(theme)
            _validate_svg(filename, svg)
            expected[filename] = svg

    if args.check:
        stale = []
        for filename, svg in expected.items():
            path = OUT_DIR / filename
            if not path.exists() or path.read_text(encoding="utf-8") != svg:
                stale.append(filename)
        extras = sorted(p.name for p in OUT_DIR.glob("*.svg") if p.name not in expected)
        if stale or extras:
            if stale:
                print(f"out of date: {', '.join(stale)}", file=sys.stderr)
            if extras:
                print(f"unexpected SVGs: {', '.join(extras)}", file=sys.stderr)
            return 1
        print(f"all {len(expected)} SVGs match generator")
        return 0

    OUT_DIR.mkdir(parents=True, exist_ok=True)
    for filename, svg in expected.items():
        (OUT_DIR / filename).write_text(svg, encoding="utf-8")
    print(f"wrote {len(expected)} SVGs to {OUT_DIR}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

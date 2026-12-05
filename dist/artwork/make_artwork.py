#!/usr/bin/env python3
# Jagoda Music Player
# Copyright 2026, jagodamsuic contributors
#
# This program is free software: you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, either version 3 of the License, or (at your option) any later version.
#
# Draws the blueberry artwork of Jagoda: the application icon in every size, the grey icon of the tray, the macOS and Windows icons, the picture shown for no music and the playlist backgrounds.
# The berry is drawn from a seed, so every berry is a little different and a berry is the same every time.
# Run it from the root of the sources: python3 dist/artwork/make_artwork.py
# It needs rsvg-convert (librsvg), and iconutil for the macOS icon, which is only made on macOS.

import shutil
import struct
import tempfile
import math
import os
import random
import subprocess
import sys

ROOT = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
ARTWORK = os.path.join(ROOT, "dist", "artwork")


def smooth_closed_path(points):
  # Catmull-Rom through the points, as cubic Bezier curves.
  count = len(points)
  path = "M%.1f %.1f" % points[0]
  for i in range(count):
    p0, p1, p2, p3 = points[i - 1], points[i], points[(i + 1) % count], points[(i + 2) % count]
    c1 = (p1[0] + (p2[0] - p0[0]) / 6.0, p1[1] + (p2[1] - p0[1]) / 6.0)
    c2 = (p2[0] - (p3[0] - p1[0]) / 6.0, p2[1] - (p3[1] - p1[1]) / 6.0)
    path += " C%.1f %.1f %.1f %.1f %.1f %.1f" % (c1[0], c1[1], c2[0], c2[1], p2[0], p2[1])
  return path + " Z"


def polygon_path(points):
  return "M" + " L".join("%.1f %.1f" % point for point in points) + " Z"


CROWN_MARKUP = """  <path d="%(rim)s" fill="#7F9BD5" fill-opacity="0.8" filter="url(#%(p)s-soft)" clip-path="url(#%(p)s-clip)"/>
  <path d="%(rim)s" fill="url(#%(p)s-sepals)"/>
  <path d="%(rim)s" fill="#E6EDFA" fill-opacity="0.35" filter="url(#%(p)s-grain)"/>
  <g clip-path="url(#%(p)s-rim-clip)">%(creases)s</g>
  <path d="%(opening)s" fill="url(#%(p)s-cavity)"/>
  <path d="%(opening)s" fill="none" stroke="#C4D3F1" stroke-opacity="0.6" stroke-width="4" stroke-linejoin="round" clip-path="url(#%(p)s-lip-clip)"/>
  <g clip-path="url(#%(p)s-opening-clip)">
    <path d="%(opening)s" fill="none" stroke="#0A1030" stroke-opacity="0.6" stroke-width="22" filter="url(#%(p)s-soft)"/>
    <ellipse cx="%(ringx).1f" cy="%(ringy).1f" rx="%(ringrx).1f" ry="%(ringry).1f" fill="none" stroke="#5E4628" stroke-opacity="0.9" stroke-width="10" stroke-dasharray="58 9 31 14 77 6 40 11" stroke-linecap="round"/>
    <ellipse cx="%(ringx).1f" cy="%(ringy).1f" rx="%(ringrx).1f" ry="%(ringry).1f" transform="translate(0 -3)" fill="none" stroke="#8E7048" stroke-opacity="0.55" stroke-width="3" stroke-dasharray="40 22 18 30 55 16"/>
    <ellipse cx="%(ringx).1f" cy="%(ringy).1f" rx="10" ry="6" fill="#2A1E12"/>
  </g>
"""


class Berry:

  def __init__(self, seed, prefix="b", cx=512.0, cy=566.0, rx=446.0, ry=430.0, crown=True):
    self.random = random.Random(seed)
    self.with_crown = crown
    self.prefix = prefix
    self.cx, self.cy, self.rx, self.ry = cx, cy, rx, ry
    # The crown is at the top, seen from a little above, so it's a wide ellipse.
    self.crown_cx = cx + self.random.uniform(-10, 10)
    self.crown_cy = cy - ry + 118
    self.crown_rx = rx * 0.47
    self.crown_ry = rx * 0.17

  def body_outline(self):
    # Round, a little flatter at the bottom, with a few slow bumps.
    phases = [self.random.uniform(0, 2 * math.pi) for _ in range(3)]
    points = []
    for i in range(96):
      angle = 2 * math.pi * i / 96
      wobble = 1 + 0.011 * math.sin(2 * angle + phases[0]) + 0.008 * math.sin(3 * angle + phases[1]) + 0.005 * math.sin(5 * angle + phases[2])
      y_scale = 0.97 if math.sin(angle) > 0 else 1.0
      points.append((self.cx + self.rx * wobble * math.cos(angle), self.cy + self.ry * wobble * y_scale * math.sin(angle)))
    return smooth_closed_path(points)

  def rim(self):
    # The outer edge of the crown: five torn, papery sepals around the cavity.
    # The sepals at the back stand up, so they rise above the top of the berry.
    phase = -math.pi / 2 + self.random.uniform(-0.18, 0.18)
    lobe_heights = [self.random.uniform(0.7, 1.15) for _ in range(5)]
    self.lobe_phase = phase
    points = []
    count = 200
    for i in range(count):
      t = 2 * math.pi * i / count
      lobe_index = int(((t - phase) % (2 * math.pi)) / (2 * math.pi / 5)) % 5
      lobe = max(0.0, math.cos(5 * (t - phase))) ** 2.2 * lobe_heights[lobe_index]
      radius = 1.0 + 0.2 * lobe + self.random.uniform(-0.04, 0.04) * (0.4 + lobe)
      if self.random.random() < 0.05:
        radius -= self.random.uniform(0.03, 0.07)
      x = self.crown_cx + self.crown_rx * radius * math.cos(t)
      y = self.crown_cy + self.crown_ry * radius * math.sin(t)
      if math.sin(t) < 0:
        y -= 70 * lobe * -math.sin(t)
      else:
        y += 10 * lobe * math.sin(t)
      points.append((x, y))
    return polygon_path(points)

  def opening(self):
    # The opening of the cavity, seen from the front, so the back wall inside is visible.
    points = []
    for i in range(110):
      t = 2 * math.pi * i / 110
      radius = 1 + self.random.uniform(-0.035, 0.035)
      points.append((self.crown_cx + self.crown_rx * 0.84 * radius * math.cos(t), self.crown_cy + 10 + self.crown_ry * 0.86 * radius * math.sin(t)))
    return polygon_path(points)

  def creases(self):
    # Faint folds along the sepals, from the cavity towards their tips.
    lines = []
    for k in range(5):
      t = self.lobe_phase + 2 * math.pi * k / 5 + self.random.uniform(-0.08, 0.08)
      x1 = self.crown_cx + self.crown_rx * 0.86 * math.cos(t)
      y1 = self.crown_cy + 10 + self.crown_ry * 0.88 * math.sin(t)
      x2 = self.crown_cx + self.crown_rx * 1.12 * math.cos(t)
      y2 = self.crown_cy + self.crown_ry * 1.12 * math.sin(t) - (55 * -math.sin(t) if math.sin(t) < 0 else -8 * math.sin(t))
      lines.append('<path d="M%.1f %.1f Q%.1f %.1f %.1f %.1f" fill="none" stroke="#3B5596" stroke-opacity="0.35" stroke-width="5" stroke-linecap="round"/>' % (x1, y1, (x1 + x2) / 2 + self.random.uniform(-8, 8), (y1 + y2) / 2, x2, y2))
    return "".join(lines)

  def specks(self, count):
    specks = []
    for _ in range(count):
      angle = self.random.uniform(0, 2 * math.pi)
      distance = math.sqrt(self.random.uniform(0, 1)) * 0.95
      x = self.cx + self.rx * distance * math.cos(angle)
      y = self.cy + self.ry * distance * math.sin(angle)
      dark = self.random.random() < 0.75
      specks.append('<circle cx="%.1f" cy="%.1f" r="%.1f" fill="%s" fill-opacity="%.2f"/>' % (x, y, self.random.uniform(1.4, 3.2), "#1B2340" if dark else "#D8E2F6", self.random.uniform(0.35, 0.7)))
    return "".join(specks)

  def art(self):
    p = self.prefix
    outline = self.body_outline()
    rim = self.rim()
    creases = self.creases()
    opening = self.opening()
    seed = self.random.randint(1, 999)
    values = {
      "p": p, "outline": outline, "rim": rim, "opening": opening, "seed": seed, "seed2": seed + 31, "seed3": seed + 57,
      "cx": self.cx, "cy": self.cy, "r": self.rx * 1.02,
      "hx": self.cx - self.rx * 0.38, "hy": self.cy - self.ry * 0.4, "hr": self.rx * 1.6,
      "ccx": self.crown_cx, "ccy": self.crown_cy, "crx": self.crown_rx, "cry": self.crown_ry * 1.5,
      "rimtop": self.crown_cy - self.crown_ry * 1.2 - 70, "rimbottom": self.crown_cy + self.crown_ry * 1.25,
      "ringx": self.crown_cx + self.random.uniform(-14, 14), "ringy": self.crown_cy + 26, "ringrx": self.crown_rx * 0.44, "ringry": self.crown_ry * 0.4,
      "specks": self.specks(140), "creases": creases, "lipy": self.crown_cy + 10, "crown": "",
    }
    defs = """
  <radialGradient id="%(p)s-skin" gradientUnits="userSpaceOnUse" cx="%(hx).1f" cy="%(hy).1f" r="%(hr).1f">
    <stop offset="0" stop-color="#4E6DB4"/>
    <stop offset="0.45" stop-color="#2F4C92"/>
    <stop offset="0.8" stop-color="#1D3270"/>
    <stop offset="1" stop-color="#132452"/>
  </radialGradient>
  <radialGradient id="%(p)s-bloom" gradientUnits="userSpaceOnUse" cx="%(hx).1f" cy="%(hy).1f" r="%(hr).1f">
    <stop offset="0" stop-color="#9DB6E8"/>
    <stop offset="0.5" stop-color="#7595D3"/>
    <stop offset="1" stop-color="#5373BB"/>
  </radialGradient>
  <radialGradient id="%(p)s-limb" gradientUnits="userSpaceOnUse" cx="%(cx).1f" cy="%(cy).1f" r="%(r).1f">
    <stop offset="0.7" stop-color="#0A1438" stop-opacity="0"/>
    <stop offset="1" stop-color="#0A1438" stop-opacity="0.55"/>
  </radialGradient>
  <linearGradient id="%(p)s-under" x1="0" y1="0" x2="0" y2="1">
    <stop offset="0.5" stop-color="#0A1438" stop-opacity="0"/>
    <stop offset="1" stop-color="#0A1438" stop-opacity="0.35"/>
  </linearGradient>
  <radialGradient id="%(p)s-light" cx="0.5" cy="0.5" r="0.5">
    <stop offset="0" stop-color="#F2F6FF" stop-opacity="0.3"/>
    <stop offset="1" stop-color="#F2F6FF" stop-opacity="0"/>
  </radialGradient>
  <linearGradient id="%(p)s-sepals" gradientUnits="userSpaceOnUse" x1="0" y1="%(rimtop).1f" x2="0" y2="%(rimbottom).1f">
    <stop offset="0" stop-color="#BFD0F0"/>
    <stop offset="0.45" stop-color="#93ACDD"/>
    <stop offset="1" stop-color="#6481C4"/>
  </linearGradient>
  <linearGradient id="%(p)s-top-fade" x1="0" y1="0" x2="0" y2="1">
    <stop offset="0.1" stop-color="#FFFFFF" stop-opacity="0.85"/>
    <stop offset="0.55" stop-color="#FFFFFF" stop-opacity="0"/>
  </linearGradient>
  <mask id="%(p)s-top" maskUnits="userSpaceOnUse" x="0" y="0" width="1024" height="1024">
    <rect x="0" y="0" width="1024" height="1024" fill="url(#%(p)s-top-fade)"/>
  </mask>
  <linearGradient id="%(p)s-cavity" x1="0" y1="0" x2="0" y2="1">
    <stop offset="0" stop-color="#7895D0"/>
    <stop offset="0.3" stop-color="#3C5596"/>
    <stop offset="0.62" stop-color="#18234C"/>
    <stop offset="1" stop-color="#0B1028"/>
  </linearGradient>
  <filter id="%(p)s-blotches" x="0" y="0" width="1" height="1">
    <feTurbulence type="fractalNoise" baseFrequency="0.0055 0.0065" numOctaves="3" seed="%(seed)d" result="blotches"/>
    <feColorMatrix in="blotches" type="luminanceToAlpha" result="blotch-alpha"/>
    <feComponentTransfer in="blotch-alpha" result="blotch-mask">
      <feFuncA type="linear" slope="5" intercept="-1.15"/>
    </feComponentTransfer>
    <feTurbulence type="fractalNoise" baseFrequency="0.11 0.13" numOctaves="2" seed="%(seed2)d" result="grain"/>
    <feColorMatrix in="grain" type="luminanceToAlpha" result="grain-alpha"/>
    <feComponentTransfer in="grain-alpha" result="grain-mask">
      <feFuncA type="linear" slope="1.6" intercept="0.1"/>
    </feComponentTransfer>
    <feComposite in="blotch-mask" in2="grain-mask" operator="arithmetic" k1="1" k2="0" k3="0" k4="0" result="mask"/>
    <feComposite in="SourceGraphic" in2="mask" operator="in"/>
  </filter>
  <filter id="%(p)s-grain" x="0" y="0" width="1" height="1">
    <feTurbulence type="fractalNoise" baseFrequency="0.16 0.18" numOctaves="2" seed="%(seed3)d" result="grain"/>
    <feColorMatrix in="grain" type="luminanceToAlpha" result="grain-alpha"/>
    <feComponentTransfer in="grain-alpha" result="mask">
      <feFuncA type="linear" slope="2.2" intercept="-0.7"/>
    </feComponentTransfer>
    <feComposite in="SourceGraphic" in2="mask" operator="in"/>
  </filter>
  <filter id="%(p)s-soft" x="-0.3" y="-0.3" width="1.6" height="1.6">
    <feGaussianBlur stdDeviation="10"/>
  </filter>
  <clipPath id="%(p)s-clip">
    <path d="%(outline)s"/>
  </clipPath>
  <clipPath id="%(p)s-rim-clip">
    <path d="%(rim)s"/>
  </clipPath>
  <clipPath id="%(p)s-lip-clip">
    <rect x="0" y="%(lipy).1f" width="1024" height="1024"/>
  </clipPath>
  <clipPath id="%(p)s-opening-clip">
    <path d="%(opening)s"/>
  </clipPath>
""" % values
    values["crownshadow"] = ""
    if self.with_crown:
      values["crown"] = CROWN_MARKUP % values
      values["crownshadow"] = '<ellipse cx="%(ccx).1f" cy="%(ccy).1f" rx="%(crx).1f" ry="%(cry).1f" transform="translate(0 30)" fill="#0A1438" fill-opacity="0.35" filter="url(#%(p)s-soft)"/>' % values
    body = """
  <path d="%(outline)s" fill="url(#%(p)s-skin)"/>
  <g clip-path="url(#%(p)s-clip)">
    <rect x="0" y="0" width="1024" height="1024" fill="url(#%(p)s-bloom)" filter="url(#%(p)s-blotches)"/>
    <rect x="0" y="0" width="1024" height="1024" fill="url(#%(p)s-bloom)" fill-opacity="0.7" mask="url(#%(p)s-top)"/>
    <rect x="0" y="0" width="1024" height="1024" fill="#DCE5F7" fill-opacity="0.35" filter="url(#%(p)s-grain)"/>
    %(specks)s
    <path d="%(outline)s" fill="url(#%(p)s-limb)"/>
    <rect x="0" y="0" width="1024" height="1024" fill="url(#%(p)s-under)"/>
    <ellipse cx="%(hx).1f" cy="%(hy).1f" rx="230" ry="170" transform="rotate(-30 %(hx).1f %(hy).1f)" fill="url(#%(p)s-light)"/>
    %(crownshadow)s
  </g>
%(crown)s
""" % values
    return defs, body


def svg(width, height, defs, body):
  return '<svg xmlns="http://www.w3.org/2000/svg" width="%d" height="%d" viewBox="0 0 %d %d">\n<defs>%s</defs>\n%s\n</svg>\n' % (width, height, width, height, defs, body)


def write(name, text):
  path = os.path.join(OUT, name)
  with open(path, "w") as f:
    f.write(text)
  return path


def render(svg_path, png_path, width, height=None):
  height = height or width
  subprocess.run(["rsvg-convert", "-w", str(width), "-h", str(height), "-o", png_path, svg_path], check=True)


SEED = 7


def svg(width, height, defs, body):
  return '<svg xmlns="http://www.w3.org/2000/svg" width="%d" height="%d" viewBox="0 0 %d %d">\n<defs>%s</defs>\n%s\n</svg>\n' % (width, height, width, height, defs, body)


def write_svg(name, text):
  path = os.path.join(ARTWORK, name)
  with open(path, "w") as f:
    f.write(text)
  return path


def render(svg_path, png_path, width, height=None):
  os.makedirs(os.path.dirname(png_path), exist_ok=True)
  subprocess.run(["rsvg-convert", "-w", str(width), "-h", str(height or width), "-o", png_path, svg_path], check=True)


def write_ico(svg_path, ico_path, sizes):
  # A Windows icon with a PNG image for each size, which Windows supports since Vista.
  images = []
  with tempfile.TemporaryDirectory() as directory:
    for size in sizes:
      png_path = os.path.join(directory, "%d.png" % size)
      render(svg_path, png_path, size)
      with open(png_path, "rb") as f:
        images.append((size, f.read()))
  header = struct.pack("<HHH", 0, 1, len(images))
  offset = len(header) + 16 * len(images)
  entries = b""
  data = b""
  for size, png in images:
    entries += struct.pack("<BBBBHHII", size % 256, size % 256, 0, 0, 1, 32, len(png), offset + len(data))
    data += png
  os.makedirs(os.path.dirname(ico_path), exist_ok=True)
  with open(ico_path, "wb") as f:
    f.write(header + entries + data)


def write_icns(svg_path, icns_path):
  if not shutil.which("iconutil"):
    print("iconutil not found, the macOS icon is not made")
    return
  with tempfile.TemporaryDirectory() as directory:
    iconset = os.path.join(directory, "jagoda.iconset")
    os.makedirs(iconset)
    for size in (16, 32, 128, 256, 512):
      render(svg_path, os.path.join(iconset, "icon_%dx%d.png" % (size, size)), size)
      render(svg_path, os.path.join(iconset, "icon_%dx%d@2x.png" % (size, size)), size * 2)
    os.makedirs(os.path.dirname(icns_path), exist_ok=True)
    subprocess.run(["iconutil", "-c", "icns", "-o", icns_path, iconset], check=True)


def main():

  os.makedirs(ARTWORK, exist_ok=True)

  defs, body = Berry(SEED).art()
  icon = write_svg("jagoda.svg", svg(1024, 1024, defs, body))

  defs, body = Berry(SEED).art()
  grey_filter = '<filter id="grey" filterUnits="userSpaceOnUse" x="0" y="0" width="1024" height="1024"><feColorMatrix type="saturate" values="0"/></filter>'
  grey = write_svg("jagoda-grey.svg", svg(1024, 1024, defs + grey_filter, '<g filter="url(#grey)" opacity="0.85">%s</g>' % body))

  defs, body = Berry(SEED).art()
  faded = write_svg("jagoda-faded.svg", svg(1024, 1024, defs, '<g opacity="0.16">%s</g>' % body))

  defs, body = Berry(SEED).art()
  question = """
  <g transform="translate(0 80)">
    <path d="M436 500 C 436 424, 588 424, 588 500 C 588 562, 512 572, 512 640" fill="none" stroke="#FFFFFF" stroke-opacity="0.95" stroke-width="66" stroke-linecap="round" stroke-linejoin="round"/>
    <circle cx="512" cy="750" r="42" fill="#FFFFFF" fill-opacity="0.95"/>
  </g>
"""
  nomusic = write_svg("jagoda-nomusic.svg", svg(1024, 1024, defs, body + question))

  # The macOS icon is on a tile, since macOS shows icons without one on a grey tile.
  defs, body = Berry(SEED).art()
  tile_defs = """
  <linearGradient id="tile" x1="0" y1="0" x2="0" y2="1">
    <stop offset="0" stop-color="#FFFDF8"/>
    <stop offset="1" stop-color="#ECE5D8"/>
  </linearGradient>
  <filter id="tile-shadow" x="-0.2" y="-0.2" width="1.4" height="1.4">
    <feGaussianBlur stdDeviation="14"/>
  </filter>
"""
  tile_body = """
  <rect x="100" y="114" width="824" height="824" rx="186" fill="#000000" fill-opacity="0.25" filter="url(#tile-shadow)"/>
  <rect x="100" y="100" width="824" height="824" rx="186" fill="url(#tile)"/>
  <g transform="translate(512 518) scale(0.68) translate(-512 -530)">%s</g>
""" % body
  macos = write_svg("jagoda-macos.svg", svg(1024, 1024, defs + tile_defs, tile_body))

  # A handful of blueberries for the playlist background, faded like the picture it replaced, turned every way.
  cluster_defs = ""
  cluster_body = ""
  for index, (x, y, size, rotate, crown) in enumerate([(60, 390, 320, -34, True), (300, 460, 260, 42, True), (-20, 585, 230, 0, False), (390, 610, 200, 74, True), (160, 535, 300, 12, True)]):
    berry_defs, berry_body = Berry(SEED + 10 + index, prefix="c%d" % index, crown=crown).art()
    cluster_defs += berry_defs
    cluster_body += '<g transform="translate(%g %g) scale(%g) rotate(%g 512 566)">%s</g>' % (x, y, size / 1024.0, rotate, berry_body)
  blueberries = write_svg("jagoda-blueberries.svg", svg(590, 800, cluster_defs, '<g opacity="0.24">%s</g>' % cluster_body))

  for size in (22, 32, 48, 64, 128):
    render(icon, os.path.join(ROOT, "data", "icons", "%dx%d" % (size, size), "jagoda.png"), size)
    render(grey, os.path.join(ROOT, "data", "icons", "%dx%d" % (size, size), "jagoda-grey.png"), size)
  render(icon, os.path.join(ROOT, "data", "icons", "full", "jagoda.png"), 1000)
  render(grey, os.path.join(ROOT, "data", "icons", "full", "jagoda-grey.png"), 1000)
  render(icon, os.path.join(ROOT, "data", "pictures", "jagoda.png"), 512)
  render(grey, os.path.join(ROOT, "data", "pictures", "jagoda-grey.png"), 512)
  render(faded, os.path.join(ROOT, "data", "pictures", "jagoda-faded.png"), 512)
  render(blueberries, os.path.join(ROOT, "data", "pictures", "blueberries.png"), 590, 800)
  # Twice the size it's shown at, for high resolution screens.
  render(nomusic, os.path.join(ROOT, "data", "pictures", "nomusic.png"), 150)
  render(icon, os.path.join(ROOT, "dist", "unix", "jagoda.png"), 64)
  # The Windows installer isn't built for Jagoda, so its icon keeps the name the installer uses.
  write_ico(icon, os.path.join(ROOT, "dist", "windows", "strawberry.ico"), (16, 24, 32, 48, 64, 128, 256))
  write_icns(macos, os.path.join(ROOT, "dist", "macos", "jagoda.icns"))


if __name__ == "__main__":
  main()

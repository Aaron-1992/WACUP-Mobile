"""Crisp pixel lettering and tiny icons for the chip8bit window.

The window deliberately keeps one dark tracker layout.  This module changes the
paint, not the controls: text is rendered without antialiasing, with optional
nearest-neighbour scaling for large display lettering. The icons are small
original bitmaps, not external game art.
"""

from typing import Dict, List

import pygame


class PixelFont:
    """A pygame-font compatible face with crisp raster/pixel lettering.

    App code only needs ``render``, ``size`` and ``get_height``.  The other font
    methods are delegated so this remains a drop-in replacement for the existing
    font objects and their caches.
    """

    def __init__(self, path, size: int, bold: bool = False):
        # Large display lettering gets a chunky 2x pixel treatment.  Body and
        # tracker text stays at its native raster size: downscaling small glyphs
        # before doubling them makes labels harder to read, not more pixel-art.
        self.scale = 2 if size >= 30 else 1
        small_size = max(6, int(round(size / self.scale)))
        self._font = pygame.font.Font(path, small_size)
        self._font.set_bold(bold)

    def render(self, text, antialias=False, color=(255, 255, 255), background=None):
        # Always render without antialiasing, even if an old caller passes True.
        surface = self._font.render(str(text), False, color, background)
        if self.scale != 1 and surface.get_width() and surface.get_height():
            surface = pygame.transform.scale(
                surface, (surface.get_width() * self.scale,
                          surface.get_height() * self.scale))
        return surface

    def size(self, text):
        width, height = self._font.size(str(text))
        return width * self.scale, height * self.scale

    def get_height(self) -> int:
        return self._font.get_height() * self.scale

    def get_linesize(self) -> int:
        return self._font.get_linesize() * self.scale

    def __getattr__(self, name):
        return getattr(self._font, name)


# Original 8x7 bitmaps.  Keeping the icons as data makes them crisp at any
# integer scale and avoids shipping a sprite sheet or copyrighted artwork.
_ICONS: Dict[str, List[str]] = {
    "note": [
        "......##",
        "......##",
        "......##",
        "......##",
        "..#####.",
        ".#####..",
        "..###...",
    ],
    "add": [
        "...##...",
        "...##...",
        "...##...",
        "########",
        "########",
        "...##...",
        "...##...",
    ],
    "demo": [
        "##......",
        "####....",
        "######..",
        "########",
        "######..",
        "####....",
        "##......",
    ],
    "convert": [
        "...##...",
        "..####..",
        ".######.",
        "##.##.##",
        "...##...",
        "..####..",
        "...##...",
    ],
    "stop": [
        "########",
        "########",
        "########",
        "########",
        "########",
        "########",
        "########",
    ],
    "play": [
        "##......",
        "####....",
        "######..",
        "########",
        "######..",
        "####....",
        "##......",
    ],
    "save": [
        "########",
        "#......#",
        "#..##..#",
        "#..##..#",
        "#......#",
        "#..##..#",
        "########",
    ],
    "folder": [
        "##......",
        "####....",
        "########",
        "#......#",
        "#......#",
        "#......#",
        "########",
    ],
    "chip": [
        "..####..",
        ".#....#.",
        "#..##..#",
        "#.####.#",
        "#..##..#",
        ".#....#.",
        "..####..",
    ],
}


def pixel_icon(surface, rect, theme, name: str, colour=None) -> None:
    """Draw one original bitmap icon centred in ``rect`` at an integer scale."""
    rows = _ICONS.get(name, _ICONS["chip"])
    scale = max(1, min(rect.width // 8, rect.height // 7))
    width, height = 8 * scale, 7 * scale
    x = rect.centerx - width // 2
    y = rect.centery - height // 2
    colour = colour or theme.accent
    for row, bits in enumerate(rows):
        for column, bit in enumerate(bits):
            if bit == "#":
                pygame.draw.rect(surface, colour,
                                 (x + column * scale, y + row * scale,
                                  scale, scale))

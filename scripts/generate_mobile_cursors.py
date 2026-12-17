#!/usr/bin/env python3
"""Build Android and Harmony touch-pointer vectors from the same hotspot geometry."""
import argparse
from pathlib import Path
import xml.etree.ElementTree as ET

# Paths use local coordinates relative to the click hotspot (0, 0). Each layer
# is either a filled silhouette or a line outlined for contrast on video.
def filled(path):
    return [(path, 'white', 'black', 1.5)]


def lines(path):
    return [(path, 'none', 'black', 3.6), (path, 'none', 'white', 1.6)]


ARROW = filled('M0 0 L0 17 L4.5 13 L8 20 L11 18.5 L7.5 11.5 L15 11.5 Z')
CIRCLE = 'M0 -8 A8 8 0 1 1 0 8 A8 8 0 1 1 0 -8 Z'
# Order is RemoteCursorShape in libs/wire/include/remote_cursor_shape.h.
# Rotation is clockwise around the hotspot.
GLYPHS = []


def glyph(layers, rotation=0):
    GLYPHS.append((layers, rotation))


glyph(ARROW)
glyph([])  # none
glyph(lines('M-5 -4 Q-5 -9 0 -9 Q7 -9 5 -3 Q4 -1 1 1 Q0 2 0 4 M0 8 L0 8.5'))  # help
glyph(filled('M0 0 Q-2 0 -2 2 V10 L-5 7 Q-7 6 -8 8 L-3 17 Q-2 19 0 19 H8 Q11 15 11 11 V7 Q11 5 8 5 Q7 3 5 4 Q4 2 2 3 V2 Q2 0 0 0 Z'))  # pointer
glyph(ARROW + lines('M11 0 A4 4 0 1 1 10 6 M11 0 V3 L13 4'))  # progress
glyph(lines('M-6 -8 H6 Q6 -4 0 0 Q6 4 6 8 H-6 Q-6 4 0 0 Q-6 -4 -6 -8 Z'))  # wait
glyph(lines('M-10 0 H-2 M2 0 H10 M0 -10 V-2 M0 2 V10'))  # crosshair
glyph(lines('M-4 -8 Q0 -6 4 -8 M0 -7 V7 M-4 8 Q0 6 4 8'))  # text
glyph(ARROW + lines('M9 6 Q9 1 15 1 H17 M14 -2 L17 1 L14 4'))  # alias
glyph(ARROW + lines('M9 2 H17 M13 -2 V6'))  # copy
glyph(lines('M-9 0 H9 M-6 -3 L-9 0 L-6 3 M6 -3 L9 0 L6 3 M0 -9 V9 M-3 -6 L0 -9 L3 -6 M-3 6 L0 9 L3 6'))  # move
for _ in ('no_drop', 'not_allowed'):
    glyph(lines(CIRCLE + ' M-5.6 -5.6 L5.6 5.6'))
glyph(filled('M-4 8 L-10 0 Q-11 -3 -8 -3 L-5 0 L-7 -7 Q-7 -10 -4 -9 L-1 -2 L-2 -10 Q-1 -12 1 -10 L3 -2 L3 -9 Q5 -11 6 -8 L6 -1 L8 -6 Q10 -8 11 -5 L9 3 Q8 7 5 9 Z'))  # grab
glyph(filled('M-6 6 L-9 0 Q-10 -4 -7 -4 L-5 -3 V-5 Q-4 -8 -1 -6 Q1 -9 4 -6 Q7 -8 8 -4 Q11 -5 10 -1 L8 6 L5 9 H-3 Z'))  # grabbing
COLUMN = lines('M-2 -7 V7 M2 -7 V7 M-4 0 H-10 L-7 -3 M-10 0 L-7 3 M4 0 H10 L7 -3 M10 0 L7 3')
glyph(COLUMN)
glyph(COLUMN, 90)
NORTH = lines('M0 8 V-8 M-5 -3 L0 -8 L5 -3')
for angle in (0, 90, 180, 270, 45, -45, 135, -135):  # n, e, s, w, ne, nw, se, sw
    glyph(NORTH, angle)
AXIS = lines('M-9 0 H9 M-5 -4 L-9 0 L-5 4 M5 -4 L9 0 L5 4')
for angle in (0, 90, -45, 45):  # ew, ns, nesw, nwse
    glyph(AXIS, angle)


def android(output):
    ns = 'http://schemas.android.com/apk/res/android'
    ET.register_namespace('android', ns)

    def attrs(**values):
        return {f'{{{ns}}}{k}': str(v) for k, v in values.items()}

    colors = {'white': '#FFFFFFFF', 'black': '#FF171717', 'none': '#00000000'}
    root = ET.Element('level-list')
    for value, (layers, angle) in enumerate(GLYPHS):
        item = ET.SubElement(root, 'item', attrs(minLevel=value, maxLevel=value))
        vector = ET.SubElement(item, 'vector', attrs(width='48dp', height='48dp', viewportWidth=48, viewportHeight=48))
        group = ET.SubElement(vector, 'group', attrs(translateX=24, translateY=24, rotation=angle))
        for path, fill, stroke, width in layers or [('M0 0', 'none', 'none', 0)]:
            ET.SubElement(group, 'path', attrs(pathData=path, fillColor=colors[fill], strokeColor=colors[stroke],
                                              strokeWidth=width, strokeLineCap='round', strokeLineJoin='round'))
    target = output / 'drawable' / 'remote_cursor_shapes.xml'
    target.parent.mkdir(parents=True, exist_ok=True)
    ET.ElementTree(root).write(target, encoding='utf-8', xml_declaration=True)


def harmony(output):
    output.mkdir(parents=True, exist_ok=True)
    for value, (layers, angle) in enumerate(GLYPHS):
        root = ET.Element('svg', xmlns='http://www.w3.org/2000/svg', width='48', height='48', viewBox='0 0 48 48')
        group = ET.SubElement(root, 'g', transform=f'translate(24 24) rotate({angle})')
        for path, fill, stroke, width in layers:
            ET.SubElement(group, 'path', d=path, fill=fill, stroke=stroke, **{
                'stroke-width': str(width), 'stroke-linecap': 'round', 'stroke-linejoin': 'round'})
        ET.ElementTree(root).write(output / f'{value}.svg', encoding='utf-8', xml_declaration=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('platform', choices=['android', 'harmony'])
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    (android if args.platform == 'android' else harmony)(args.output)

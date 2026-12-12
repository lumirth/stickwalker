# /// script
# dependencies = ["numpy", "opencv-python-headless"]
# ///
"""Recompute the package estimates in docs/hardware/peers.md from manual picks."""
import math
from statistics import median

import cv2
import numpy as np

# Read raw pixel orientations without EXIF. Turn the first four views
# clockwise, Grinberg counterclockwise and Kako 15 by 180 degrees.
# Each row names a view, the crop (left, top, width, height) scaled to
# 992 x 800, 18 board features, U7 center and two U5 edge midpoints.
VIEWS = [
    ("wires-01", (885, 200, 1627, 1312), [
        (20, 368), (71, 359), (256, 404), (315, 271), (390, 309),
        (433, 302), (557, 290), (675, 274), (560, 329), (517, 365),
        (804, 249), (245, 581), (494, 539), (415, 651), (343, 699),
        (399, 697), (453, 684), (495, 669), (375, 471), (515, 179),
        (514, 100),
    ]),
    ("wires-03", (882, 555, 1488, 1200), [
        (21, 362), (72, 360), (261, 410), (318, 279), (396, 314),
        (441, 311), (565, 301), (682, 286), (568, 341), (526, 375),
        (811, 270), (250, 584), (503, 546), (423, 660), (351, 706),
        (409, 706), (462, 694), (502, 679), (383, 480), (524, 201),
        (521, 127),
    ]),
    ("bare-03", (884, 242, 1736, 1400), [
        (18, 307), (73, 307), (268, 376), (335, 229), (418, 286),
        (462, 286), (594, 284), (714, 281), (594, 327), (550, 361),
        (848, 268), (255, 564), (518, 538), (429, 656), (353, 701),
        (412, 701), (466, 692), (508, 678), (400, 466), (563, 168),
        (563, 80),
    ]),
    ("bare-01", (946, 120, 1519, 1225), [
        (8, 393), (64, 389), (253, 455), (314, 325), (395, 364),
        (439, 364), (564, 364), (680, 356), (565, 404), (522, 434),
        (810, 346), (233, 629), (494, 603), (409, 711), (331, 757),
        (388, 756), (443, 745), (484, 733), (375, 527), (529, 245),
        (529, 166),
    ]),
    ("Grinberg", (252, 0, 806, 650), [
        (114, 309), (160, 305), (325, 357), (382, 220), (457, 258),
        (492, 254), (607, 241), (720, 227), (610, 288), (570, 321),
        (851, 195), (312, 524), (544, 497), (462, 604), (400, 651),
        (453, 646), (499, 635), (540, 622), (419, 451), (555, 176),
        (555, 103),
    ]),
    ("Kako 15", (145, 0, 543, 438), [
        (61, 244), (115, 245), (301, 316), (370, 182), (445, 230),
        (486, 233), (609, 234), (716, 236), (606, 276), (565, 303),
        (838, 230), (280, 485), (522, 466), (436, 563), (365, 602),
        (419, 602), (465, 594), (505, 582), (425, 425), (591, 180),
        (591, 100),
    ]),
]


def height(a, b):
    src, dst = (np.array(view[2], float) for view in (a, b))
    transform, _ = cv2.findHomography(src[:18], dst[:18], 0)
    shift = dst[18:] - cv2.perspectiveTransform(src[None, 18:], transform)[0]
    ruler, near, far = shift
    return 0.9 * (ruler @ ((near + far) / 2)) / (ruler @ ruler)


def walker():
    pairs = [(height(a, b), height(b, a)) for a in VIEWS[:4] for b in VIEWS[4:]]
    print("Forward and reverse medians (mm)", *(round(median(v), 3) for v in zip(*pairs)))
    mm = median((a + b) / 2 for a, b in pairs)
    print(f"Walker median {mm:.3f} mm, changing only U7 height {mm*8/9:.3f}–{mm*10/9:.3f} mm")


def cartridge():
    # Kako 10 rotated 180°, crop from y=168 at 2x, and Kako 7 from y=155 at 5x.
    top = [(303, 478), (992, 478), (476, 598), (818, 598), (403, 520), (894, 520),
           (1090, 370), (1155, 370), (842, 406), (1003, 406), (301, 392)]
    side = [(242, 287), (1250, 313), (426, 361), (958, 375), (364, 308), (1092, 327),
            (1394, 257), (1497, 259), (1021, 258), (1265, 267), (296, 237)]
    transform, _ = cv2.findHomography(np.array(top, float), np.array(side, float), 0)
    center = np.array([[[650, 540], [651, 540], [650, 541]]], float)
    p, x, y = cv2.perspectiveTransform(center, transform)[0]
    dx, dy = x - p, y - p
    # Local transverse scale divided by horizontal scale. Assume a top-down
    # first view and weak perspective over the part in the second.
    sine = np.linalg.det([dx, dy]) / (dx @ dx)
    for angle in (19, math.degrees(math.asin(sine))):
        a = math.radians(angle)
        mm = (7 * 22 / 94 - 1.6 * math.sin(a)) / math.cos(a)
        print(f"Cartridge at {angle:.2f}°: {mm:.3f} mm, {7 / 94 / math.cos(a):.3f} mm per pixel")


if __name__ == "__main__":
    walker()
    cartridge()

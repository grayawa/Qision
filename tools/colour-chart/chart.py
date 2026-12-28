#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The colour chart's values, computed (tools/colour-chart/README.md).

  chart.py tsv     the patches and the bytes the display's picture must hold: chart.tsv
  chart.py html    the same colours as a page for Safari in visionOS: chart.html
  chart.py wrong   what a display shows where P3's codes are taken for sRGB's
"""
import sys

WHITE = (0.3127, 0.3290)
SRGB = ((0.640, 0.330), (0.300, 0.600), (0.150, 0.060))
P3 = ((0.680, 0.320), (0.265, 0.690), (0.150, 0.060))


def mul(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(3)) for j in range(len(b[0]))] for i in range(3)]


def inverse(m):
    (a, b, c), (d, e, f), (g, h, i) = m
    det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g)
    return [[(e * i - f * h) / det, (c * h - b * i) / det, (b * f - c * e) / det],
            [(f * g - d * i) / det, (a * i - c * g) / det, (c * d - a * f) / det],
            [(d * h - e * g) / det, (b * g - a * h) / det, (a * e - b * d) / det]]


def to_xyz(primaries):
    """Linear RGB of these primaries and D65 to XYZ."""
    def xyz(x, y):
        return [x / y, 1, (1 - x - y) / y]
    columns = [xyz(*p) for p in primaries]
    m = [[columns[j][i] for j in range(3)] for i in range(3)]
    scale = mul(inverse(m), [[v] for v in xyz(*WHITE)])
    return [[m[i][j] * scale[j][0] for j in range(3)] for i in range(3)]


SRGB_TO_P3 = mul(inverse(to_xyz(P3)), to_xyz(SRGB))
P3_TO_SRGB = inverse(SRGB_TO_P3)


def apply(m, v):
    return [sum(m[i][j] * v[j] for j in range(3)) for i in range(3)]


def decode(e):
    return e / 12.92 if e <= 0.04045 else ((e + 0.055) / 1.055) ** 2.4


def encode(v):
    return v * 12.92 if v <= 0.0031308 else 1.055 * v ** (1 / 2.4) - 0.055


def byte(v):
    """What an 8-bit sRGB-curve target keeps of a linear value: nothing below 0 or above 1."""
    return round(255 * encode(min(max(v, 0), 1)))


def srgb(*codes):
    return apply(SRGB_TO_P3, [decode(c / 255) for c in codes])


def p3(*codes):
    return [decode(c / 255) for c in codes]


# A layer over a patch: linear P3 and its opacity.
NOTHING = ([0, 0, 0], 0)
LAYERS = [("white 20%", ([1, 1, 1], 0.2)), ("black 50%", ([0, 0, 0], 0.5)), ("white 50%", ([1, 1, 1], 0.5)),
          ("P3 red 50%", (p3(255, 0, 0), 0.5)), ("sRGB blue 30%", (srgb(0, 0, 255), 0.3))]
HUES = [("red", (1, 0, 0)), ("green", (0, 1, 0)), ("blue", (0, 0, 1)), ("cyan", (0, 1, 1)), ("magenta", (1, 0, 1)),
        ("yellow", (1, 1, 0))]
# What is behind the window: linear P3, opaque.
BACKDROP = [0.05, 0.10, 0.20]


def patches():
    """(name, linear P3, its opacity, layer, opacity)"""
    for c in list(range(0, 33)) + list(range(40, 256, 8)) + [251, 252, 253, 254, 255]:
        yield (f"grey {c}", srgb(c, c, c), 1, *NOTHING)
    for name, space in (("sRGB", srgb), ("P3", p3)):
        for full in (255, 128, 32):
            for hue, on in HUES:
                yield (f"{name} {hue} {full}", space(*(full * k for k in on)), 1, *NOTHING)
    for name, codes in (("skin", (224, 172, 140)), ("leaf", (86, 125, 70)), ("sky", (98, 122, 157))):
        yield (f"sRGB {name}", srgb(*codes), 1, *NOTHING)
    for light in (1.1, 1.5, 2.0):  # above white: an 8-bit target ends it
        yield (f"white x {light}", [light] * 3, 1, *NOTHING)
    yield ("P3 orange x 1.5", [1.5 * v for v in p3(255, 128, 0)], 1, *NOTHING)
    for layer, over in LAYERS:
        for c in (0, 32, 128, 255):
            yield (f"{layer} over grey {c}", srgb(c, c, c), 1, *over)
        yield (f"{layer} over P3 green", p3(0, 255, 0), 1, *over)
    for a in (0.0, 0.1, 0.25, 0.5, 0.75, 0.9):  # the window itself lets the backdrop through
        yield (f"glass {a:g} of white", [1, 1, 1], a, *NOTHING)
        yield (f"glass {a:g} of black", [0, 0, 0], a, *NOTHING)


def seen(colour, a, layer, b):
    """Linear P3 on the display: each "over" is of the light."""
    window = [l * b + (1 - b) * c * a for c, l in zip(colour, layer)]
    alpha = b + (1 - b) * a
    return [w + (1 - alpha) * d for w, d in zip(window, BACKDROP)]


def tsv():
    print("# SPDX-License-Identifier: GPL-2.0-or-later OR LGPL-3.0-or-later")
    print("# tools/colour-chart/chart.py tsv: name, the patch and the layer over it (linear P3, premultiplied), the bytes")
    for name, colour, a, layer, b in patches():
        numbers = [c * a for c in colour] + [a] + [c * b for c in layer] + [b]
        print("\t".join([name] + [f"{n:.9g}" for n in numbers] + [str(byte(v)) for v in seen(colour, a, layer, b)]))


def shown(codes):
    """The sRGB codes of the colour a display shows for P3's codes taken as sRGB's, against the one meant."""
    meant = [round(255 * encode(v)) if v >= 0 else -round(255 * encode(-v)) for v in
             apply(P3_TO_SRGB, [decode(c / 255) for c in codes])]
    return meant


def wrong():
    print("| Drawn | visionOS's bytes (P3) | the colour meant, in sRGB's codes | shown where they are taken for sRGB |")
    print("| --- | --- | --- | --- |")
    rows = [(f"sRGB {hue}", srgb(*(255 * k for k in on))) for hue, on in HUES]
    rows += [(f"sRGB {n}", srgb(*c)) for n, c in
             (("skin", (224, 172, 140)), ("leaf", (86, 125, 70)), ("sky", (98, 122, 157)), ("grey", (128, 128, 128)))]
    for name, linear in rows:
        codes = [byte(v) for v in linear]
        print(f"| {name} | {', '.join(map(str, codes))} | {', '.join(map(str, shown(codes)))} | {', '.join(map(str, codes))} |")


def html():
    """The colours beside each other, with the bytes to be read back under them. CSS blends the codes, not the light, so the
    half-transparent ones are greys, whose codes are the same in both spaces."""
    def cell(css, label, over=None):
        inner = f'<i style="background:{over}"></i>' if over else ""
        return f'<div class="c"><b style="background:{css}">{inner}</b><span>{label}</span></div>'
    out = []
    greys = [0, 4, 8, 16, 32, 64, 96, 128, 160, 192, 224, 240, 248, 255]
    out.append([cell(f"rgb({c} {c} {c})", f"{c}") for c in greys])
    for title, space, css in (("sRGB", srgb, "srgb"), ("P3", p3, "display-p3")):
        out.append([cell(f"color({css} {' '.join(map(str, on))})",
                         f"{title} {hue}<br>{', '.join(str(byte(v)) for v in space(*(255 * k for k in on)))}") for hue, on in HUES])
    out.append([cell(f"rgb({c} {c} {c})", f"white {round(100 * a)}% over {c}<br>{round(c * (1 - a) + 255 * a)}",
                     f"rgb(255 255 255 / {a})") for c, a in ((0, .5), (0, .2), (128, .5), (255, .5))])
    ramp = "linear-gradient(to right, rgb(0 0 0), rgb(255 255 255))"
    print(f"""<!doctype html>
<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Made by tools/colour-chart/chart.py html. Under each colour: the bytes visionOS's display picture must hold. -->
<meta charset="utf-8"><meta name="viewport" content="width=device-width"><title>Pision colour chart</title>
<style>body{{margin:16px;background:rgb(128 128 128);color:#fff;font:13px system-ui}}.r{{display:flex;margin-bottom:10px}}
.c{{width:92px;margin-right:6px}}.c b{{display:block;height:70px;position:relative}}.c i{{position:absolute;inset:0}}
.g{{height:60px;background:{ramp}}}</style>""")
    for row in out:
        print('<div class="r">' + "".join(row) + "</div>")
    print('<div class="g"></div>')


if __name__ == "__main__":
    ways = {"tsv": tsv, "html": html, "wrong": wrong}
    if len(sys.argv) != 2 or sys.argv[1] not in ways:
        sys.exit(__doc__)
    ways[sys.argv[1]]()

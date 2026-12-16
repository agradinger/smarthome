"""Erzeugt gehaeuse-skizze.svg (3 Blätter) für die BalkonLampe.

Aufruf:  python tools/skizze.py
Alle Maße in mm; jede Ansicht hat ihre eigene Abbildung mm -> px.
"""

from pathlib import Path

OUT = Path(__file__).resolve().parent.parent / "gehaeuse-skizze.svg"
W, H = 1500, 2700
P = []


def add(s):
    P.append(s)


def n(v):
    return f"{v:.2f}".rstrip("0").rstrip(".")


def at(kw):
    out = []
    for k, v in kw.items():
        k = {"cls": "class", "sw": "stroke-width", "fo": "fill-opacity",
             "da": "stroke-dasharray", "anchor": "text-anchor", "fw": "font-weight",
             "fs": "font-size", "op": "opacity"}.get(k, k.replace("_", "-"))
        out.append(f'{k}="{v}"')
    return " ".join(out)


def rect(x1, y1, x2, y2, **kw):
    x, y = min(x1, x2), min(y1, y2)
    add(f'<rect x="{n(x)}" y="{n(y)}" width="{n(abs(x2 - x1))}" height="{n(abs(y2 - y1))}" {at(kw)}/>')


def line(x1, y1, x2, y2, **kw):
    add(f'<line x1="{n(x1)}" y1="{n(y1)}" x2="{n(x2)}" y2="{n(y2)}" {at(kw)}/>')


def circle(cx, cy, r, **kw):
    add(f'<circle cx="{n(cx)}" cy="{n(cy)}" r="{n(r)}" {at(kw)}/>')


def path(d, **kw):
    add(f'<path d="{d}" {at(kw)}/>')


def text(x, y, s, cls="lbl", anchor="start", **kw):
    add(f'<text x="{n(x)}" y="{n(y)}" class="{cls}" text-anchor="{anchor}" {at(kw)}>{s}</text>')


def poly(pts, close=True):
    d = "M" + " L".join(f"{n(x)},{n(y)}" for x, y in pts)
    return d + (" Z" if close else "")


def rrect_d(x1, y1, x2, y2, r):
    x1, x2 = min(x1, x2), max(x1, x2)
    y1, y2 = min(y1, y2), max(y1, y2)
    return (f"M{n(x1 + r)},{n(y1)} H{n(x2 - r)} A{n(r)},{n(r)} 0 0 1 {n(x2)},{n(y1 + r)} "
            f"V{n(y2 - r)} A{n(r)},{n(r)} 0 0 1 {n(x2 - r)},{n(y2)} H{n(x1 + r)} "
            f"A{n(r)},{n(r)} 0 0 1 {n(x1)},{n(y2 - r)} V{n(y1 + r)} A{n(r)},{n(r)} 0 0 1 {n(x1 + r)},{n(y1)} Z")


def dim_h(x1, x2, y, label, ext=None, lx=None):
    if ext is not None:
        for x in (x1, x2):
            line(x, ext, x, y + (5 if ext < y else -5), cls="d")
    line(x1, y, x2, y, cls="dm")
    text((x1 + x2) / 2 if lx is None else lx, y - 5, label, "dt", "middle")


def dim_v(y1, y2, x, label, ext=None, right=False):
    if ext is not None:
        for y in (y1, y2):
            line(ext, y, x + (5 if ext < x else -5), y, cls="d")
    line(x, y1, x, y2, cls="dm")
    cy = (y1 + y2) / 2
    if right:
        text(x + 6, cy + 4, label, "dt", "start")
    else:
        add(f'<text x="{n(x - 6)}" y="{n(cy)}" class="dt" text-anchor="middle" '
            f'transform="rotate(-90 {n(x - 6)} {n(cy)})">{label}</text>')


def leader(x1, y1, x2, y2, label, anchor="start", cls="lbl", dy=4):
    line(x1, y1, x2, y2, cls="ld")
    dx = 3 if anchor == "start" else (-3 if anchor == "end" else 0)
    ty = y2 + dy if anchor != "middle" else (y2 + 13 if y2 > y1 else y2 - 4)
    text(x2 + dx, ty, label, cls, anchor)


def knock(cx, cy, r, drilled=False):
    """Prägung: gestrichelter Kreis + Markierungsring; aufgebohrt = voll."""
    if drilled:
        circle(cx, cy, r, fill="#555", stroke="#111")
        circle(cx, cy, r * 0.45, fill="#888", stroke="#111")
    else:
        circle(cx, cy, r + 1.6, fill="none", stroke="#111", sw=0.9)
        circle(cx, cy, r, fill="none", stroke="#555", sw=0.9, da="4 3")
        circle(cx, cy, 2, fill="#111")


def wire(view, pts, cls):
    path(poly([view(x, y) for x, y in pts], close=False), cls=cls)


# ======================================================== Geometrie (mm)
MAT_L, MAT_W = 320, 80
PLATE_L, PLATE_W = 344, 88
CAV_L, CAV_W = 348, 92
BODY_L, BODY_W = 354, 98
FL_L, FL_W = 382, 126
POCK_L, POCK_W = 362, 106
DIFF_L, DIFF_W = 361, 105
OPEN_L, OPEN_W = 328, 88
SCREWS = ([(x, y) for x in (-93, 0, 93) for y in (-58, 58)]
          + [(x, y) for x in (-185, 185) for y in (-57, 57)] + [(-186, 0), (186, 0)])
STANDOFFS = [(x, y) for x in (-166, 166) for y in (-36, 36)]
MOUNTS = [(-FL_L / 6, 0), (FL_L / 6, 0)]   # Mittellinie, 1/3 und 2/3 der Länge
PILLARS = [(x, y) for x in (-45, 45) for y in (-32, 32)]
PSU_L, PSU_W = 190, 52
# Höhen z (0 = Decke)
Z_PSU0, Z_PSU1 = 7, 44
PLATE_GAP = 11            # Luft über den Klemmbügeln (wie im Fusion-Skript)
Z_BAR1 = Z_PSU1 + 4
Z_PLATE = Z_BAR1 + PLATE_GAP
Z_LED = Z_PLATE + 4
Z_DIFF = Z_LED + 20
Z_FRONT = Z_DIFF + 3
Z_FLANGE = Z_FRONT - 8
Z_BEZEL = Z_FRONT + 4
Z_GLAND = 16              # Prägungen nahe der Decke (wie im Fusion-Skript)
FL, FR, DF, BZ = Z_FLANGE, Z_FRONT, Z_DIFF, Z_BEZEL
fmt = lambda v: f"{v:g}".replace(".", ",")

# ======================================================== Kopf
add(f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" viewBox="0 0 {W} {H}" '
    f'font-family="Segoe UI, Arial, sans-serif">')
add("""<defs>
  <pattern id="h45" width="6" height="6" patternUnits="userSpaceOnUse" patternTransform="rotate(45)"><rect width="6" height="6" fill="#f2f2f2"/><line x1="0" y1="0" x2="0" y2="6" stroke="#444" stroke-width="0.8"/></pattern>
  <pattern id="h135" width="6" height="6" patternUnits="userSpaceOnUse" patternTransform="rotate(-45)"><rect width="6" height="6" fill="#f2f2f2"/><line x1="0" y1="0" x2="0" y2="6" stroke="#444" stroke-width="0.8"/></pattern>
  <pattern id="ceil" width="8" height="8" patternUnits="userSpaceOnUse" patternTransform="rotate(-45)"><line x1="0" y1="0" x2="0" y2="8" stroke="#777" stroke-width="1"/></pattern>
  <pattern id="metal" width="4" height="4" patternUnits="userSpaceOnUse" patternTransform="rotate(45)"><rect width="4" height="4" fill="#d8dde3"/><line x1="0" y1="0" x2="0" y2="4" stroke="#667" stroke-width="0.6"/></pattern>
  <pattern id="led" width="20" height="20" patternUnits="userSpaceOnUse" x="100" y="130"><rect width="20" height="20" fill="#f4f7fb" stroke="#dfe5ee" stroke-width="0.6"/><rect x="5" y="5" width="10" height="10" fill="#fff" stroke="#c8d0dc" stroke-width="0.6"/></pattern>
  <marker id="ar" viewBox="0 0 10 10" refX="10" refY="5" markerWidth="7" markerHeight="7" orient="auto-start-reverse"><path d="M0,1 L10,5 L0,9 z" fill="#1f4e8c"/></marker>
  <style>
    .o{fill:none;stroke:#111;stroke-width:1.6}
    .t{fill:none;stroke:#111;stroke-width:0.8}
    .hid{fill:none;stroke:#555;stroke-width:0.9;stroke-dasharray:6 4}
    .cl{fill:none;stroke:#b33;stroke-width:0.7;stroke-dasharray:14 3 2 3}
    .d{fill:none;stroke:#1f4e8c;stroke-width:0.8}
    .dm{fill:none;stroke:#1f4e8c;stroke-width:0.8;marker-start:url(#ar);marker-end:url(#ar)}
    .dt{fill:#1f4e8c;font-size:13px}
    .lbl{fill:#111;font-size:12px}
    .ttl{fill:#111;font-size:16px;font-weight:600}
    .sm{fill:#333;font-size:11px}
    .ld{fill:none;stroke:#111;stroke-width:0.7}
    .wr{fill:none;stroke:#d62828;stroke-width:2.2;stroke-linecap:round;stroke-linejoin:round}
    .wb{fill:none;stroke:#111;stroke-width:2.2;stroke-linecap:round;stroke-linejoin:round}
    .wg{fill:none;stroke:#2a9d3a;stroke-width:2.2;stroke-linecap:round;stroke-linejoin:round}
    .wbr{fill:none;stroke:#8b5a2b;stroke-width:2.2;stroke-linecap:round;stroke-linejoin:round}
    .wbl{fill:none;stroke:#1f5fbf;stroke-width:2.2;stroke-linecap:round;stroke-linejoin:round}
    .wy{fill:none;stroke:#e9c46a;stroke-width:2.6;stroke-linecap:round;stroke-linejoin:round}
    .wgy{fill:none;stroke:#2a9d3a;stroke-width:2.6;stroke-dasharray:4 4;stroke-linejoin:round}
    .cab{fill:none;stroke:#777;stroke-width:6;stroke-linecap:round;stroke-linejoin:round}
  </style>
</defs>""")
add('<rect width="1500" height="2700" fill="#fff"/>')


def title_block(x, y, w, h, title, rows):
    rect(x, y, x + w, y + h, fill="#fff", stroke="#111", sw=1.6)
    hh = h / (len(rows) + 1)
    line(x, y + hh, x + w, y + hh, stroke="#111")
    add(f'<text x="{n(x + 16)}" y="{n(y + hh * 0.68)}" font-size="22" font-weight="700" fill="#111">{title}</text>')
    for i, row in enumerate(rows):
        yy = y + hh * (i + 1)
        if i:
            line(x, yy, x + w, yy, stroke="#111")
        line(x + w / 2, yy, x + w / 2, yy + hh, stroke="#111")
        for j, (k, v) in enumerate(row):
            xx = x + 16 + j * w / 2
            text(xx, yy + hh * 0.36, k, "sm")
            text(xx, yy + hh * 0.78, v, "lbl")


# ======================================================== BLATT 1
rect(10, 10, 1490, 1000, fill="none", stroke="#111", sw=2)

# ---------- Ansicht Lichtseite
def F(x, y):
    return 420 + 2 * x, 210 - 2 * y


def frect(x1, y1, x2, y2, **kw):
    a, b = F(x1, y1), F(x2, y2)
    rect(a[0], a[1], b[0], b[1], **kw)


text(420, 24, "Ansicht Lichtseite (von unten)", "ttl", "middle")
frect(-MAT_L / 2, -MAT_W / 2, MAT_L / 2, MAT_W / 2, fill="url(#led)")
frect(-DIFF_L / 2, -DIFF_W / 2, DIFF_L / 2, DIFF_W / 2, cls="hid", rx=3)
frect(-PSU_L / 2, -PSU_W / 2, PSU_L / 2, PSU_W / 2, cls="hid")
for x, y in MOUNTS:          # Schlüssellöcher (verdeckt), Einhängen bei x - 10
    path(rrect_d(*F(x - 18, y + 8), *F(x + 8, y - 8), 16), cls="hid")
    circle(*F(x - 10, y), 10, fill="none", stroke="#555", sw=0.9)
    circle(*F(x, y), 4.5, fill="none", stroke="#555", sw=0.9)
o1, o2 = F(-FL_L / 2, FL_W / 2), F(FL_L / 2, -FL_W / 2)
i1, i2 = F(-OPEN_L / 2, OPEN_W / 2), F(OPEN_L / 2, -OPEN_W / 2)
path(rrect_d(*o1, *o2, 16) + " " + rrect_d(*i1, *i2, 6), fill="#2b2b2b", fo=0.12,
     fill_rule="evenodd", stroke="#111", sw=1.6)
for x, y in SCREWS:
    circle(*F(x, y), 3.4, fill="#fff", stroke="#111", sw=1)
line(24, 210, 816, 210, cls="cl")
line(420, 76, 420, 344, cls="cl")
for y0, y1 in ((68, 80), (340, 352)):
    line(420, y0, 420, y1, stroke="#111", sw=2.4)
path("M420,72 h18", cls="ld", marker_end="url(#ar)")
path("M420,348 h18", cls="ld", marker_end="url(#ar)")
text(442, 77, "A", "ttl")
text(442, 353, "A", "ttl")
dim_h(38, 802, 380, "382", ext=340)
dim_h(92, 748, 62, "Öffnung 328", ext=120, lx=650)
dim_h(100, 740, 44, "LED-Feld 320", ext=128, lx=650)
dim_v(84, 336, 22, "126", ext=34)
leader(48, 94, 30, 50, "12× Ø3,4", "start", "sm", dy=-4)
leader(300, 190, 250, 405, "⑳ Netzteil (verdeckt)", "middle")
leader(*F(FL_L / 6, -8), 540, 405, "⑪ 2× Schlüsselloch, Deckenschrauben Abstand 127,3 (Detail C)", "middle")
leader(*F(179, -48), 720, 425, "③ Diffusor (verdeckt)", "middle")

# ---------- Schnitt A-A (x = 0), Decke oben
def A(y, z):
    return 1150 + 2.6 * y, 82 + 2.6 * z


text(1150, 40, "Schnitt A–A (1,3×)", "ttl", "middle")
a1, a2 = A(-70, -4), A(70, 0)
rect(a1[0], a1[1], a2[0], a2[1], fill="url(#ceil)")
line(*A(-70, 0), *A(70, 0), stroke="#111", sw=1.6)
text(A(-70, 0)[0] - 6, 84, "Decke", "lbl", "end")
hp = [(-49, 0), (49, 0), (49, FL), (63, FL), (63, FR), (53, FR), (53, DF), (46, DF), (46, 3),
      (-46, 3), (-46, DF), (-53, DF), (-53, FR), (-63, FR), (-63, FL), (-49, FL)]
path(poly([A(y, z) for y, z in hp]), fill="url(#h45)", stroke="#111", sw=1.4)
for s in (-1, 1):
    g1, g2 = A(s * 47.75, DF - 2.3), A(s * 51.25, DF)
    rect(g1[0], g1[1], g2[0], g2[1], fill="#fff", stroke="#111", sw=0.8)
    h1, h2 = A(s * 56.75, FL + 1), A(s * 59.25, FR)
    rect(h1[0], h1[1], h2[0], h2[1], fill="#fff", stroke="#111", sw=0.8)
    circle(*A(s * 49.5, DF - 1.1), 4, fill="#333")
    p1, p2 = A(s * 31.5, 3), A(s * 40.5, Z_PLATE)
    rect(p1[0], p1[1], p2[0], p2[1], cls="t")
    q1, q2 = A(s * 28, 3), A(s * 36, Z_PSU1)
    rect(q1[0], q1[1], q2[0], q2[1], cls="t")
for s_ in (-1, 1):
    k1, k2 = A(s_ * 46, Z_GLAND - 8.1), A(s_ * 48.2, Z_GLAND + 8.1)
    rect(k1[0], k1[1], k2[0], k2[1], fill="#fff", stroke="#111", sw=0.8)
leader(*A(48, Z_GLAND), 1400, 150, "Prägung", "start", "sm")
b1, b2 = A(-40, Z_PSU1), A(40, Z_BAR1)
rect(b1[0], b1[1], b2[0], b2[1], fill="#ddd", stroke="#111", sw=0.8)
s1, s2 = A(-26, Z_PSU0), A(26, Z_PSU1)
rect(s1[0], s1[1], s2[0], s2[1], fill="#6c757d", stroke="#111", sw=1)
text(1150, A(0, 27)[1], "⑳", "lbl", "middle", fill="#fff")
m1, m2 = A(-44, Z_PLATE), A(44, Z_PLATE + 2)
rect(m1[0], m1[1], m2[0], m2[1], fill="url(#metal)", stroke="#111", sw=0.8)
m1, m2 = A(-40, Z_PLATE + 2), A(40, Z_LED)
rect(m1[0], m1[1], m2[0], m2[1], fill="#3c8d4f", stroke="#111", sw=0.8)
d1, d2 = A(-52.5, Z_DIFF), A(52.5, Z_FRONT)
rect(d1[0], d1[1], d2[0], d2[1], fill="#dbe9f7", stroke="#111", sw=0.9)
for s in (-1, 1):
    for ya, yb in ((44, 56.3), (59.7, 63)):
        e1, e2 = A(s * ya, Z_FRONT), A(s * yb, Z_BEZEL)
        rect(e1[0], e1[1], e2[0], e2[1], fill="url(#h135)", stroke="#111", sw=1.1)
    e1, e2 = A(s * 56.5, FL + 2), A(s * 59.5, BZ)
    rect(e1[0], e1[1], e2[0], e2[1], fill="#bbb", stroke="#111", sw=0.6)
    e1, e2 = A(s * 55.25, BZ), A(s * 60.75, BZ + 3)
    rect(e1[0], e1[1], e2[0], e2[1], fill="#bbb", stroke="#111", sw=0.6)
line(1150, 66, 1150, A(0, BZ + 5)[1], cls="cl")
circle(*A(53, DF), 30, fill="none", stroke="#111", sw=0.9, da="4 3")
text(A(53, DF)[0] + 30, A(53, DF)[1] - 24, "B", "ttl")
dim_v(A(0, 0)[1], A(0, BZ)[1], 1385, fmt(BZ), ext=1345, right=True)
dim_v(A(0, Z_LED)[1], A(0, Z_DIFF)[1], A(-30, 0)[0], "20", right=True)
dim_v(A(0, 0)[1], A(0, Z_PLATE)[1], 965, fmt(Z_PLATE), ext=1003)
leader(*A(-12, 20), 905, 140, "⑳ Netzteil", "end")
leader(*A(-30, Z_PSU1 + 2), 905, 180, "㉒ Klemmbügel", "end")
leader(*A(-36, Z_PLATE + 1), 905, 215, "④ Alu 2", "end")
leader(*A(-22, Z_PLATE + 3), 905, 245, "⑤ Matrix flexibel", "end")
leader(*A(-20, DF + 1.5), 905, 290, "③ Diffusor 3", "end")

# ---------- Detail B (4:1)
def D(y, z):
    return 1210 + 8 * (y - 42), 380 + 8 * (z - (FL - 8))


text(1310, 352, "Detail B (4:1)", "ttl", "middle")
dp = [(46, FL - 8), (49, FL - 8), (49, FL), (63, FL), (63, FR), (53, FR), (53, DF), (46, DF)]
path(poly([D(y, z) for y, z in dp]), fill="url(#h45)", stroke="#111", sw=1.4)
g1, g2 = D(47.75, DF - 2.3), D(51.25, DF)
rect(g1[0], g1[1], g2[0], g2[1], fill="#fff", stroke="#111", sw=1)
add(f'<ellipse cx="{n(D(49.5, DF - 1.15)[0])}" cy="{n(D(49.5, DF - 1.15)[1])}" rx="12" ry="9" fill="#444"/>')
h1, h2 = D(56.75, FL + 1), D(59.25, FR)
rect(h1[0], h1[1], h2[0], h2[1], fill="#fff", stroke="#111", sw=1)
d1, d2 = D(42, Z_DIFF), D(52.5, Z_FRONT)
rect(d1[0], d1[1], d2[0], d2[1], fill="#dbe9f7", stroke="#111", sw=1)
for ya, yb in ((44, 56.3), (59.7, 63)):
    e1, e2 = D(ya, Z_FRONT), D(yb, Z_BEZEL)
    rect(e1[0], e1[1], e2[0], e2[1], fill="url(#h135)", stroke="#111", sw=1.1)
e1, e2 = D(56.5, FL + 2), D(59.5, BZ)
rect(e1[0], e1[1], e2[0], e2[1], fill="#bbb", stroke="#111", sw=0.9)
for z in range(int(FL + 3), int(BZ), 2):
    line(e1[0], D(0, z)[1], e2[0], D(0, z + 1)[1], stroke="#666", sw=0.8)
e1, e2 = D(55.25, BZ), D(60.75, BZ + 3)
rect(e1[0], e1[1], e2[0], e2[1], fill="#bbb", stroke="#111", sw=0.9)
rect(D(57.2, 0)[0], D(0, BZ + 1)[1], D(58.8, 0)[0], D(0, BZ + 3)[1], fill="#888")
path(f"M{n(D(46, FL - 8)[0])},{n(D(46, FL - 8)[1])} l6,-6 l6,6 l6,-6 l6,6", fill="none", stroke="#111", sw=0.8)
dim_v(D(0, FL)[1], D(0, FR)[1], 1400, "8", ext=1380, right=True)
dim_v(D(0, FR)[1], D(0, BZ)[1], 1400, "4", ext=1380, right=True)
leader(*D(48, DF - 1.5), 1218, 420, "⑥ Ø3", "start", "sm", dy=-3)
leader(*D(44, DF + 1.5), 1212, 470, "③", "start", "sm", dy=-3)
leader(*D(60.5, BZ + 1.5), 1425, 585, "⑦", "start", "sm")
leader(*D(50, BZ - 2), 1240, 590, "②", "start", "sm")
leader(*D(55, FL - 2), 1425, 470, "①", "start", "sm")
text(1310, 610, "Nut 3,5 × 2,3 · Tasche 3 tief · Vorbohrung Ø2,5 × 7", "sm", "middle")

# ---------- Seitenansicht Kabelseite (von hinten, gespiegelt)
def S(x, z):
    return 420 - 2 * x, 480 + 2 * z


text(420, 455, "Seitenansicht (montiert)", "ttl", "middle")
c1, c2 = S(200, -6), S(-200, 0)
rect(c1[0], c1[1], c2[0], c2[1], fill="url(#ceil)")
line(*S(200, 0), *S(-200, 0), stroke="#111", sw=1.6)
text(100, 474, "Decke", "lbl")
for (xa, za, xb, zb) in ((-177, 0, 177, FL), (-191, FL, 191, FR), (-191, FR, 191, BZ)):
    a_, b_ = S(xa, za), S(xb, zb)
    rect(a_[0], a_[1], b_[0], b_[1], cls="o", fill="#fafafa")
for x in (-185, -93, 0, 93, 185):
    a_, b_ = S(x - 2.75, BZ), S(x + 2.75, BZ + 3)
    rect(a_[0], a_[1], b_[0], b_[1], fill="#bbb", stroke="#111", sw=0.6)
gx_, gz_ = S(0, Z_GLAND)
knock(gx_, gz_, 16.2)
leader(gx_ - 12, gz_ + 12, 330, 600, "Prägung Ø16,2 mittig – bei Bedarf aufbohren", "end", "sm")
dim_v(S(0, 0)[1], S(0, BZ)[1], 32, fmt(BZ), ext=S(191, 0)[0] - 4)
dim_h(S(177, 0)[0], gx_, S(0, BZ)[1] + 22, "177", ext=gz_ + 22)
dim_v(S(0, 0)[1], gz_, 800, fmt(Z_GLAND), ext=gx_ + 22, right=True)
dim_h(S(191, 0)[0], S(-191, 0)[0], S(0, BZ)[1] + 44, "382", ext=S(0, BZ)[1] + 10)

# ---------- Stirnseite links
def E(y, z):
    return 990 + 2 * y, 400 + 2 * z


text(990, 380, "Stirnseite links", "ttl", "middle")
c1, c2 = E(-70, -5), E(70, 0)
rect(c1[0], c1[1], c2[0], c2[1], fill="url(#ceil)")
line(*E(-70, 0), *E(70, 0), stroke="#111", sw=1.6)
for (ya, za, yb, zb) in ((-49, 0, 49, FL), (-63, FL, 63, FR), (-63, FR, 63, BZ)):
    a_, b_ = E(ya, za), E(yb, zb)
    rect(a_[0], a_[1], b_[0], b_[1], cls="o", fill="#fafafa")
vx, vy = E(0, Z_GLAND)
knock(vx, vy, 16.2)
line(E(-60, Z_GLAND)[0], vy, E(60, Z_GLAND)[0], vy, cls="cl")
line(vx, E(0, -3)[1], vx, E(0, FL + 3)[1], cls="cl")
dim_v(E(0, 0)[1], vy, 872, fmt(Z_GLAND), ext=E(-49, 0)[0])
leader(vx + 12, vy + 12, 1010, 505, "Prägung Ø16,2 mittig", "start", "sm")
text(990, 600, "Stirnseite rechts gleich", "sm", "middle")

# ---------- Detail C: Schlüsselloch (4:1), u = längs (Schiebeweg), 0 = Endstellung der Schraube
def T(u, v):
    return 1090 + 4 * u, 712 - 4 * v


def C(u, z):
    return 1330 + 4 * u, 690 + 4 * z


text(1230, 640, "Detail C – Schlüsselloch (4:1)", "ttl", "middle")
path(rrect_d(*T(-18, 8), *T(8, -8), 32), cls="hid")
path(rrect_d(*T(-15, 5), *T(5, -5), 20), cls="hid")
ui = -10 + (25 - 2.25 ** 2) ** 0.5
a_, b_, c_, d_ = T(ui, 2.25), T(0, 2.25), T(0, -2.25), T(ui, -2.25)
path(f"M{n(a_[0])},{n(a_[1])} L{n(b_[0])},{n(b_[1])} A9,9 0 0 1 {n(c_[0])},{n(c_[1])} "
     f"L{n(d_[0])},{n(d_[1])} A20,20 0 1 1 {n(a_[0])},{n(a_[1])} Z", fill="#fff", stroke="#111", sw=1.2)
circle(*T(0, 0), 2, fill="#111")
line(*T(-22, 0), *T(12, 0), cls="cl")
dim_h(T(-10, 0)[0], T(0, 0)[0], 676, "10", ext=T(0, 5)[1])
text(T(-4, 0)[0], 782, "Ø10 · Schlitz 4,5", "sm", "middle")
path(f"M{n(T(4, -11)[0])},{n(T(4, -11)[1])} h-36", cls="ld", marker_end="url(#ar)")
text(T(6, -11)[0], T(6, -11)[1] + 4, "Lampe schieben", "sm")
c1, c2 = C(-26, -6), C(16, 0)
rect(c1[0], c1[1], c2[0], c2[1], fill="url(#ceil)")
line(*C(-26, 0), *C(16, 0), stroke="#111", sw=1.4)
sec = [(-24, 0), (-15, 0), (-15, 5.5), (5, 5.5), (5, 2), (2.25, 2), (2.25, 0), (14, 0), (14, 3), (8, 3),
       (8, 7), (-18, 7), (-18, 3), (-24, 3)]
path(poly([C(u, z) for u, z in sec]), fill="url(#h45)", stroke="#111", sw=1.2)
h1, h2 = C(-2, -6), C(2, 2)
rect(h1[0], h1[1], h2[0], h2[1], fill="#bbb", stroke="#111", sw=0.8)
h1, h2 = C(-4, 2), C(4, 4.8)
rect(h1[0], h1[1], h2[0], h2[1], fill="#bbb", stroke="#111", sw=0.8)
dim_v(C(0, 0)[1], C(0, 2)[1], C(18, 0)[0], "2", ext=C(14, 0)[0], right=True)
dim_v(C(0, 2)[1], C(0, 5.5)[1], C(18, 0)[0] + 22, "5,5", ext=C(5, 0)[0], right=True)
text(1330, 760, "Schnitt längs · Restwand innen 1,5", "sm", "middle")


# ---------- Hinweise + Schriftfeld
notes = [
    "1. Deckenmontage, Lichtseite nach unten, Netzteil ⑳ innen. Wand 3 mm, Radien 6 / 8, ISO 2768-m, Maße in mm.",
    "2. Je eine Prägung Ø16,2 mittig an allen 4 Seiten (0,8 mm Restwand): eine für ⑨, eine für ⑩ mit Stufenbohrer öffnen.",
    "3. Matrix 8×32 ist flexibel: mit Wärmeleitkleber ㉓ auf Alu-Platte ④ kleben (Lötpunkte in den Fenstern), flach beschweren, 24 h aushärten. Anschlüsse oben: Einspeisung Mitte, JST an den Enden.",
    "4. Alle Schrauben direkt ins Harz (M3 selbstschneidend, Senkkopf, Senkung 90° Ø6,3, Vorbohrung Ø2,5) – keine Einsätze. Netzteil mit 2 Bügeln ㉒.",
    "5. Decke: 2 Schlüssellöcher (Detail C, nach innen geschlossen). Lampe fertig montiert einhängen und 10 mm schieben.",
    "6. Vor dem Öffnen Netzstecker ziehen. 230-V-Klemmen nur WAGO 221 (fingersicher). Abstand LED → Diffusor 20.",
]
text(40, 735, "Hinweise", "ttl")
for i, s in enumerate(notes):
    text(40, 760 + 20 * i, s)
title_block(900, 820, 580, 165, "BalkonLampe – Gehäuse",
            [[("Benennung", "Deckenleuchte 8×32 LED"), ("Material", "9000HE Resin (JLC3DP), UV-Klarlack")],
             [("Maßstab", "Ansichten 2 px/mm, Schnitt 1,3×, Detail 4:1"), ("Datum / Blatt", "04.12.2026 · 1/3")]])

# ======================================================== BLATT 2
rect(10, 1010, 1490, 1910, fill="none", stroke="#111", sw=2)


def I(x, y):
    return 560 + 2.5 * x, 1260 - 2.5 * y


def irect(x1, y1, x2, y2, **kw):
    a_, b_ = I(x1, y1), I(x2, y2)
    rect(a_[0], a_[1], b_[0], b_[1], **kw)


text(560, 1050, "Innenansicht – Blende, Diffusor, Platte abgenommen", "ttl", "middle")
path(rrect_d(*I(-191, 63), *I(191, -63), 20), fill="#f4f4f4", stroke="#111", sw=1.4)
path(rrect_d(*I(-181, 53), *I(181, -53), 5), fill="none", stroke="#111", sw=0.8)
path(rrect_d(*I(-179.25, 51.25), *I(179.25, -51.25), 9), fill="none", stroke="#888", sw=0.6)
path(rrect_d(*I(-175.75, 47.75), *I(175.75, -47.75), 2), fill="none", stroke="#888", sw=0.6)
path(rrect_d(*I(-174, 46), *I(174, -46), 7.5), fill="#e3e3e3", stroke="#111", sw=1.4)
for x, y in SCREWS:
    circle(*I(x, y), 5, fill="#d9b84a", stroke="#111", sw=0.6)
# Platte: Kerben 12 × 6 an den Stirnseiten, 6 Fenster 24 × 24 für die Lötpunkte der Matrix
plate = [(-172, 44), (172, 44), (172, 6), (166, 6), (166, -6), (172, -6), (172, -44),
         (-172, -44), (-172, -6), (-166, -6), (-166, 6), (-172, 6)]
path(poly([I(x, y) for x, y in plate]), cls="hid")
for xw in (-121, 0, 121):
    for yw in (20, -20):
        irect(xw - 12, yw - 12, xw + 12, yw + 12, cls="hid")
for x, y in STANDOFFS:
    circle(*I(x, y), 11.25, fill="#cfcfcf", stroke="#111", sw=0.8)
    circle(*I(x, y), 5, fill="#d9b84a", stroke="#111", sw=0.6)
# Netzteil + Klemmbügel
irect(-PSU_L / 2, -PSU_W / 2, PSU_L / 2, PSU_W / 2, fill="#6c757d", stroke="#111", rx=4)
for x, y in MOUNTS:
    path(rrect_d(*I(x - 18, y + 8), *I(x + 8, y - 8), 20), fill="none", stroke="#ddd", sw=0.9, da="5 4")
text(560, I(0, 4)[1], "⑳ MeanWell LPV-100-5", "lbl", "middle", fill="#fff", fw=600)
text(560, I(0, -5)[1], "5 V · 12 A · 190×52×37 mm", "sm", "middle", fill="#fff")
for xb in (-45, 45):
    irect(xb - 5, -40, xb + 5, 40, fill="#3a3a3a", fo=0.9, stroke="#111", sw=0.6)
for x, y in PILLARS:
    circle(*I(x, y), 10, fill="#cfcfcf", stroke="#111", sw=0.6)
    circle(*I(x, y), 6.5, fill="#999", stroke="#111", sw=0.6)
# 230-V-Bereich (Beispiel: 230 V durch die linke Stirnseite, Belüftung rechts)
irect(-174, -11, -169, 11, fill="#333")
irect(169, -8, 174, 8, fill="#333")
irect(-197, -9, -177, 9, cls="hid")
irect(177, -7, 192, 7, cls="hid")
path(poly([I(-197, 0), (40, I(0, 0)[1]), (40, 1100)], close=False), cls="cab")
text(46, 1110, "K3 230 V", "sm")
for y0, lab in ((20, "L"), (4, "N"), (-12, "PE")):
    irect(-150, y0, -131.4, y0 + 13, fill="#e8eef2", stroke="#555", rx=2)
    irect(-148, y0 + 1.5, -133.4, y0 + 5.5, fill="#f28c28")
    irect(-148, y0 + 7.5, -133.4, y0 + 11.5, fill="#f28c28")
    text(*I(-130, y0 + 10), lab, "sm")
wire(I, [(-169, 0), (-155, 0)], "cab")
wire(I, [(-155, 1.5), (-153, 1.5), (-153, 26.5), (-150, 26.5)], "wbr")
wire(I, [(-155, 0), (-151.5, 0), (-151.5, 10.5), (-150, 10.5)], "wbl")
wire(I, [(-155, -1.5), (-150, -1.5)], "wy")
wire(I, [(-155, -1.5), (-150, -1.5)], "wgy")
wire(I, [(-95, 0), (-108, 0)], "cab")
wire(I, [(-108, 1.5), (-115, 1.5), (-115, 26.5), (-131.4, 26.5)], "wbr")
wire(I, [(-108, -1.5), (-120, -1.5), (-120, 10.5), (-131.4, 10.5)], "wbl")
for (xk, yk) in ((0, 47.5), (0, -47.5), (175.5, 0)):
    cx_, cy_ = I(xk, yk)
    w_, h_ = (40.5, 6) if abs(yk) > 40 else (6, 40.5)
    rect(cx_ - w_ / 2, cy_ - h_ / 2, cx_ + w_ / 2, cy_ + h_ / 2, fill="#fff", stroke="#111", sw=0.8, da="3 2")
irect(-173.5, -15, -108, 36, fill="none", stroke="#d62828", sw=1.2, da="6 4")
text(*I(-136.5, -21), "230-V-Bereich", "sm", "middle", fill="#d62828")
# 5-V-Bereich
wire(I, [(95, 0), (99, 0)], "cab")
for y0 in (8, -26.6):
    irect(130, y0, 161.1, y0 + 18.6, fill="#e8eef2", stroke="#555", rx=2)
    for i in range(5):
        irect(131 + 6.1 * i, y0 + 2, 135.6 + 6.1 * i, y0 + 16.6, fill="#f28c28")
irect(96, 14, 117, 31.8, fill="#2f3e46", rx=1)
irect(98, 16, 115, 29.8, fill="#c0c7cc")
irect(96, -40, 126, -24, fill="#1b6b3a", stroke="#111", sw=0.6)
text(*I(111, -33.5), "74AHCT125", "sm", "middle", fill="#fff", fs=9)
irect(127, -33.2, 135, -30.8, fill="#e9d3a0", stroke="#111", sw=0.6)
irect(8, 28, 24, 38, fill="#1d4e89", rx=1.5)
irect(8, 28, 10.5, 38, fill="#9ec5ff")
wire(I, [(99, 1.5), (124, 1.5), (124, 17), (130, 17)], "wr")
wire(I, [(99, -1.5), (121, -1.5), (121, -17), (130, -17)], "wb")
wire(I, [(117, 24), (130, 24)], "wr")
wire(I, [(117, 22), (127.5, 22), (127.5, -20), (130, -20)], "wb")
wire(I, [(140, 26.6), (140, 40), (2, 40), (2, 25)], "wr")
wire(I, [(130, -23), (128.8, -23), (128.8, 43), (-2, 43), (-2, 25)], "wb")
wire(I, [(16, 38), (16, 40)], "wr")
wire(I, [(10, 38), (10, 41), (-2, 41)], "wb")
wire(I, [(126, -32), (127, -32)], "wg")
wire(I, [(135, -32), (165, -32), (165, 33), (131, 33), (131, 25)], "wg")
wire(I, [(130, -24), (131, -24)], "wb")
wire(I, [(161.1, -12), (167, -12), (167, 30.5), (133, 30.5), (133, 25)], "wb")
for dx, cls in ((0, "wg"), (3, "wr"), (6, "wb")):
    a_, b_ = I(99 + dx, 14), I(96, -27 - dx * 1.2)
    add(f'<path d="M{n(a_[0])},{n(a_[1])} C{n(a_[0] - 30)},{n(a_[1] + 40)} {n(b_[0] - 40)},{n(b_[1] - 40)} {n(b_[0])},{n(b_[1])}" class="{cls}"/>')
# Beschriftung rechts
for (x, y, ty, s) in ((132, 25, 1080, "⑤ JST-Eingang: DIN + GND (Fenster)"), (104, 30, 1110, "⑫ XIAO ESP32-S3"),
                      (122, 24, 1140, "W11/W12 → 5V-Pin"), (158, 20, 1180, "⑰ WAGO +5V"),
                      (171, -6, 1220, "⑩ Belüftung M16 (Beispiel)"), (158, -20, 1260, "⑰ WAGO GND"), (111, -38, 1340, "⑬ Pegelwandler (optional)"),
                      (131, -32, 1380, "⑭ 330 Ω (optional)")):
    leader(*I(x, y), 1052, ty, s)
leader(*I(-141, 33), 200, 1090, "⑲ WAGO L / N / PE", "middle")
leader(*I(-175, 8), 90, 1450, "⑨ M16 (Beispiel)", "middle")
leader(*I(45, -34), 640, 1470, "㉒ Klemmbügel auf Säulen", "middle")
leader(*I(0, -47.5), 240, 1470, "Prägungen mittig: nur benötigte aufbohren", "middle")
leader(*I(-FL_L / 6, -8), 380, 1450, "⑪ Schlüsselloch unter dem Netzteil", "middle")
leader(*I(0, 25), 520, 1080, "⑤ Einspeisung Mitte (Fenster)", "middle")
leader(*I(16, 33), 650, 1080, "⑮ Elko", "middle")

# ---------- Verdrahtungsplan
ox, oy = 40, 1530
def V(x, y):
    return ox + x, oy + y


text(*V(0, 0), "Verdrahtung", "ttl")
rect(*V(150, 14), *V(830, 350), fill="none", stroke="#777", sw=1, da="8 4")
text(*V(160, 30), "im Gehäuse", "sm")
rect(*V(0, 30), *V(110, 74), fill="#fff", stroke="#111")
text(*V(55, 48), "230 V Steckdose", "lbl", "middle")
text(*V(55, 64), "IP44", "sm", "middle")
rect(*V(146, 30), *V(154, 92), fill="#555")
text(*V(150, 106), "⑨", "sm", "middle")
text(*V(55, 92), "K3 3×1,0", "sm", "middle")
path(poly([V(110, 44), V(200, 44)], close=False), cls="wbr")
path(poly([V(110, 56), V(180, 56), V(180, 64), V(200, 64)], close=False), cls="wbl")
path(poly([V(110, 68), V(170, 68), V(170, 84), V(200, 84)], close=False), cls="wy")
path(poly([V(110, 68), V(170, 68), V(170, 84), V(200, 84)], close=False), cls="wgy")
for yy, lab in ((36, "⑲ L"), (56, "⑲ N"), (76, "⑲ PE")):
    rect(*V(200, yy), *V(240, yy + 16), fill="#f6d2b0", stroke="#111")
    text(*V(220, yy + 12), lab, "sm", "middle")
text(*V(200, 106), "PE nur isoliert", "sm")
rect(*V(290, 30), *V(410, 110), fill="#e9ecef", stroke="#111")
text(*V(350, 60), "⑳ LPV-100-5", "lbl", "middle", fw=600)
text(*V(350, 76), "230 V → 5 V 12 A", "sm", "middle")
path(poly([V(240, 44), V(290, 44)], close=False), cls="wbr")
path(poly([V(240, 64), V(290, 64)], close=False), cls="wbl")
text(*V(265, 26), "230 V", "sm", "middle", fill="#d62828")
path(poly([V(410, 50), V(700, 50)], close=False), cls="wr")
path(poly([V(410, 90), V(700, 90)], close=False), cls="wb")
text(*V(540, 44), "⑰ +5V", "sm", "middle")
text(*V(540, 104), "⑰ GND", "sm", "middle")
rect(*V(700, 30), *V(820, 150), fill="#e6f2e8", stroke="#111")
text(*V(760, 24), "⑤ Matrix 8×32", "lbl", "middle")
for yy, lab in ((54, "+5V Mitte"), (94, "GND Mitte"), (114, "DIN (JST)"), (139, "GND (JST)")):
    text(*V(706, yy), lab, "sm")
path(poly([V(662, 90), V(662, 135), V(700, 135)], close=False), cls="wb")
text(*V(706, 172), "JST-Ausgang am anderen Ende:", "sm")
text(*V(706, 186), "isolieren, nicht anschließen", "sm")
path(f"M{n(V(685, 50)[0])},{n(V(685, 50)[1])} V{n(V(0, 66)[1])} M{n(V(685, 74)[0])},{n(V(685, 74)[1])} V{n(V(0, 90)[1])}",
     stroke="#111", sw=1.2)
line(*V(677, 66), *V(693, 66), stroke="#111", sw=2)
path(f"M{n(V(677, 75)[0])},{n(V(677, 75)[1])} Q{n(V(685, 70)[0])},{n(V(685, 70)[1])} {n(V(693, 75)[0])},{n(V(693, 75)[1])}",
     fill="none", stroke="#111", sw=2)
text(*V(612, 34), "⑮ 1000 µF", "sm", "middle")
path(poly([V(478, 50), V(478, 150)], close=False), cls="wr")
path(poly([V(492, 90), V(492, 150)], close=False), cls="wb")
text(*V(466, 138), "an 5V-Pin / GND-Pin", "sm", "end")
rect(*V(440, 150), *V(530, 225), fill="#dfe7f3", stroke="#111")
text(*V(485, 186), "⑫ XIAO", "lbl", "middle")
text(*V(485, 201), "ESP32-S3", "sm", "middle")
for yy, lab in ((169, "5V"), (189, "GND"), (209, "D0")):
    text(*V(526, yy), lab, "sm", "end")
rect(*V(560, 150), *V(630, 225), fill="#e6efe8", stroke="#111")
text(*V(595, 144), "⑬ Modul (optional)", "sm", "middle")
for yy, lab in ((169, "VCC"), (189, "GND"), (209, "A1")):
    text(*V(564, yy), lab, "sm")
text(*V(626, 169), "Y1", "sm", "end")
path(poly([V(530, 165), V(560, 165)], close=False), cls="wr")
path(poly([V(530, 185), V(560, 185)], close=False), cls="wb")
path(poly([V(530, 205), V(560, 205)], close=False), cls="wg")
text(*V(545, 238), "㉑ Dupont", "sm", "middle")
path(poly([V(630, 165), V(640, 165), V(640, 110), V(668, 110)], close=False), cls="wg")
rect(*V(668, 104), *V(692, 116), fill="#fff", stroke="#111")
path(poly([V(692, 110), V(700, 110)], close=False), cls="wg")
text(*V(636, 104), "⑭ 330 Ω (opt.)", "sm", "end")
for (x, y) in ((662, 90), (685, 50), (685, 90), (478, 50), (492, 90)):
    circle(*V(x, y), 2.5, fill="#111")
for i, s in enumerate(("OE des Moduls auf GND, falls nicht schon auf der Platine",
                       "Firmware: GPIO1 (D0), SK6812 RGBW, 256 LEDs",
                       "ABL 10 A in der Firmware – Netzteil kann 12 A")):
    text(*V(170, 280 + 18 * i), s, "sm")

# ---------- Montage + Sicherheit
text(1032, 1478, "Montage", "ttl")
text(1110, 1478, "0. Prägungen für ⑨ und ⑩ mit Stufenbohrer öffnen.", "sm")
for i, s in enumerate(("1. Firmware per USB flashen (Netzteil getrennt), mit der Matrix testen.",
                       "2. Am Tisch: Netzteil auflegen, 2 Klemmbügel ㉒.",
                       "3. 230-V-Kabel durch ⑨ an ⑲; Netzteiladern kürzen.",
                       "4. 5-V-Seite verdrahten, XIAO + Modul aufkleben ⑯.",
                       "5. Matrix (auf ④) anschließen, Platte festschrauben.",
                       "6. Dichtschnur, Diffusor, Blende.",
                       "7. Decke: 2× ⑪ im Abstand 127,3, Köpfe 2,5 mm vorstehen.",
                       "8. Lampe einhängen, 10 mm schieben, Stecker rein.")):
    text(1032, 1500 + 17 * i, s, "sm")
text(1032, 1650, "Sicherheit", "ttl")
for i, s in enumerate(("230 V nur im linken Bereich, nur WAGO 221.",
                       "PE nur isoliert in eigener Klemme (Netzteil SK II).",
                       "Vor dem Öffnen immer Stecker ziehen.")):
    text(1032, 1672 + 17 * i, s, "sm")
title_block(900, 1745, 580, 150, "BalkonLampe – Innenaufbau",
            [[("Benennung", "Elektronik, Verdrahtung"), ("Ausführung", "Netzteil im Gehäuse")],
             [("Maßstab", "Innenansicht 2,5 px/mm"), ("Datum / Blatt", "04.12.2026 · 2/3")]])

# ======================================================== BLATT 3
rect(10, 1920, 1490, 2690, fill="none", stroke="#111", sw=2)
cab = [
    ("W1", "Schukostecker", "durch ⑨ (gewählte Prägung)", "K3 3×1,0", "–", "nach Bedarf"),
    ("W2", "K3 braun (L)", "⑲ WAGO L", "K3-Ader", "braun", "5 cm"),
    ("W3", "K3 blau (N)", "⑲ WAGO N", "K3-Ader", "blau", "5 cm"),
    ("W4", "K3 grün-gelb (PE)", "⑲ WAGO PE (nur isoliert)", "K3-Ader", "grün-gelb", "5 cm"),
    ("W5", "⑳ AC braun", "⑲ WAGO L", "werkseitig", "braun", "kürzen"),
    ("W6", "⑳ AC blau", "⑲ WAGO N", "werkseitig", "blau", "kürzen"),
    ("W7", "⑳ DC rot", "⑰ WAGO +5V, Port 1", "werkseitig", "rot", "kürzen"),
    ("W8", "⑳ DC schwarz", "⑰ WAGO GND, Port 1", "werkseitig", "schwarz", "kürzen"),
    ("W9", "⑰ +5V, Port 2", "⑤ Einspeisung Mitte rot", "K1 1,5 mm²", "rot", "25 cm"),
    ("W10", "⑰ GND, Port 2", "⑤ Einspeisung Mitte schwarz", "K1 1,5 mm²", "schwarz", "25 cm"),
    ("W11", "⑰ +5V, Port 3", "⑫ XIAO 5V-Pin (angelötet)", "K2 0,25 mm²", "rot", "15 cm"),
    ("W12", "⑰ GND, Port 3", "⑫ XIAO GND-Pin (angelötet)", "K2 0,25 mm²", "schwarz", "15 cm"),
    ("W13", "⑫ XIAO D0", "⑬ Modul A1", "㉑ Dupont", "grün", "10 cm"),
    ("W14", "⑫ XIAO 5V", "⑬ Modul VCC", "㉑ Dupont", "rot", "10 cm"),
    ("W15", "⑫ XIAO GND", "⑬ Modul GND", "㉑ Dupont", "schwarz", "10 cm"),
    ("W16", "⑬ Y1 bzw. XIAO D0 (→ ⑭)", "⑤ JST-Eingang DIN", "K2 0,25 mm²", "grün", "15 cm"),
    ("W17", "⑰ GND, Port 4", "⑤ JST-Eingang GND", "K2 0,25 mm²", "schwarz", "20 cm"),
    ("—", "⑤ JST-Eingang +5V", "isolieren (Strom kommt über Mitte)", "", "", ""),
    ("—", "⑤ JST-Ausgang (anderes Ende)", "isolieren, nicht anschließen", "", "", ""),
    ("W18", "⑮ Elko + / −", "an W9 / W10 an der Einspeisung", "Beinchen", "Streifen = GND", "–"),
]
cw = [0, 44, 230, 460, 580, 700, 800]
text(40, 1958, "Kabelliste", "ttl")
RH = 24
CH = 28 + RH * len(cab) + 8
rect(40, 1970, 840, 1970 + CH, fill="none", stroke="#111", sw=1.2)
line(40, 1998, 840, 1998, stroke="#111")
for x in cw[1:-1]:
    line(40 + x, 1970, 40 + x, 1970 + CH, stroke="#111", sw=0.6)
for j, hd in enumerate(("Nr", "Von", "Nach", "Leitung", "Farbe", "Länge")):
    text(46 + cw[j], 1989, hd, "lbl", fw=600)
for i, r in enumerate(cab):
    for j, v in enumerate(r):
        text(46 + cw[j], 2018 + RH * i, v)
for i, s in enumerate((
        "WAGO 221: 11 mm abisolieren. Lötstellen mit Schrumpfschlauch. +5V immer rot, GND immer schwarz.",
        "Netzteil: Adern auf Länge kürzen. Kurzschluss- und Überlastschutz hat das Netzteil eingebaut.",
        "Matrix: Eingang = JST mit Pfeil weg vom Stecker (auf der Platine prüfen). JST abschneiden oder Gegenstück nehmen.",
        "⑬ und ⑭ optional: erst ohne testen (D0 direkt an DIN, W13–W15 entfallen). Wenn es flackert: 74AHCT125 (kein TXS0108E/BSS138) + 330 Ω.",
        "XIAO: Dupont mit Heißkleber sichern. Strom über 5V-Pin – kein USB zum PC, solange das Netzteil versorgt (zum Flashen trennen).",
        "Kabel im Gehäuse mit Kabelbinder-Sockeln führen, Kabel oben entlang zur Einspeisung in der Mitte.")):
    text(40, 1970 + CH + 22 + 17 * i, s, "sm")

rows = [
    ("①", "1", "Gehäuse mit Flansch", "9000HE Resin, UV-Klarlack"),
    ("②", "1", "Blende 382×126×4", "9000HE Resin, UV-Klarlack"),
    ("③", "1", "Diffusor 361×105×3", "PMMA opal, Zuschnitt"),
    ("④", "1", "Trägerplatte 344×88×2, 4× Ø3,4, 6 Fenster", "Alu 2 mm, JLCCNC (DXF)"),
    ("⑤", "1", "LED-Matrix 8×32 SK6812 RGBW, flexibel", "320×80, Einspeisung Mitte"),
    ("⑥", "1", "Dichtschnur Ø3, 1 m", "Silikon"),
    ("⑦", "16", "Schraube M3×10 (Blende, Bügel)", "selbstschneidend, Senkkopf"),
    ("⑧", "4", "Schraube M3×8 (Platte)", "selbstschneidend, Senkkopf"),
    ("⑨", "1", "Kabelverschraubung M16", "IP68, Kabel Ø4,5–10"),
    ("⑩", "1", "Druckausgleichselement M16", "IP68, Membran"),
    ("⑪", "2", "Linsenkopfschraube 4×40 + Betondübel 6", "A2, Kopf ≤ Ø8, Bohrung Ø6 × 40"),
    ("⑫", "1", "Seeed XIAO ESP32-S3", "mit Stiftleisten"),
    ("⑬", "1", "Pegelwandler-Modul 74AHCT125", "optional, fertig bestückt"),
    ("⑭", "1", "Widerstand 330 Ω", "optional, 0,25 W"),
    ("⑮", "1", "Elko 1000 µF", "≥ 10 V"),
    ("⑯", "1", "Montageband doppelseitig", "für XIAO + Modul"),
    ("⑰", "2", "WAGO 221-415", "5-polig, 5 V"),
    ("⑲", "3", "WAGO 221-412", "2-polig, 230 V"),
    ("⑳", "1", "Netzteil MeanWell LPV-100-5", "5 V 12 A, im Gehäuse"),
    ("㉑", "3", "Dupont-Kabel Buchse–Buchse", "10 cm"),
    ("㉒", "2", "Klemmbügel 80×10×4 + Gummi", "9000HE Resin"),
    ("㉓", "1", "Wärmeleitkleber Silikon 2 W/mK, 100 g", "aushärtend, neutral vernetzend"),
    ("K1", "1,5 m", "Litze 1,5 mm² rot + schwarz", "H07V-K"),
    ("K2", "0,5 m", "Litze 0,25 mm² grün + rot + schwarz", "Daten, XIAO 5V/GND"),
    ("K3", "–", "Gummikabel 3×1,0 + Schukostecker", "H07RN-F"),
]
sx, sy, SR = 860, 1958, 22
text(sx, sy, "Stückliste", "ttl")
SH = 28 + SR * len(rows) + 6
rect(sx, sy + 12, sx + 620, sy + 12 + SH, fill="none", stroke="#111", sw=1.2)
line(sx, sy + 40, sx + 620, sy + 40, stroke="#111")
for x in (34, 84, 380):
    line(sx + x, sy + 12, sx + x, sy + 12 + SH, stroke="#111", sw=0.6)
line(sx, sy + 40 + SR * 22 + 3, sx + 620, sy + 40 + SR * 22 + 3, stroke="#111", sw=0.6)
for x, hd in ((6, "Pos"), (40, "Stk"), (90, "Benennung"), (386, "Material / Norm")):
    text(sx + x, sy + 31, hd, "lbl", fw=600)
for i, (a1, b1, c1, d1) in enumerate(rows):
    y = sy + 58 + SR * i
    text(sx + 8, y, a1)
    text(sx + 40, y, b1)
    text(sx + 90, y, c1)
    text(sx + 386, y, d1)
title_block(860, 2600, 620, 80, "BalkonLampe – Verkabelung",
            [[("Inhalt", "Kabelliste, Stückliste"), ("Datum / Blatt", "04.12.2026 · 3/3")]])

add("</svg>")
OUT.write_text("\n".join(P), encoding="utf-8")
print(OUT)

"""BalkonLampe – Gehäuse für Fusion (Matrix 8×32, Netzteil innen).

Baut ein neues Design mit diesen Komponenten:
Gehäuse, Blende, Diffusor, Alu-Platte, Matrix (Dummy), Netzteil (Dummy), Klemmbügel ×2.
Deckenmontage: Rückwand liegt an der Decke, Lampe wird fertig montiert in 2 Schlüssellöcher eingehängt. Kabel- und Belüftungslöcher sind Prägungen
an allen Seiten (0,8 mm Restwand) – nur die benötigten aufbohren. Die 2 Schlüssellöcher sitzen in den
Füßen, auf denen das Netzteil liegt, und sind nach innen geschlossen. Die Matrix ist flexibel und wird vollflächig
auf die Alu-Platte geklebt. Maße wie in gehaeuse-skizze.svg, alle Werte in mm.

Start in Fusion: Shift+S > BalkonLampeGehaeuse > Ausführen, oder von außen per Add-in FusionRemote (Skill "fusion"):
python tools/fusion_run.py (danach wiederholt der Knopf "Letztes Skript erneut ausführen" den Lauf).
"""

import os
import traceback

import adsk.core
import adsk.fusion

# ---------------------------------------------------------------- Parameter (mm)
MAT_L, MAT_W, MAT_T = 320.0, 80.0, 2.0
PLATE_L, PLATE_W, PLATE_T, PLATE_R = 344.0, 88.0, 2.0, 1.0
PLATE_HOLE = 3.4
# Fenster für die Lötpunkte der Matrix (Einspeisung Mitte, JST ~40 mm vom Ende, 16–27 mm vom Rand,
# passt für WS2812B und SK6812 RGBW):
# (x-Mitte, y-Mitte, Breite, Höhe). Beide Hälften, damit die Matrix in jeder Lage passt.
# Lötpunkte und Kabel liegen darin, die Matrix klebt flach, ein JST-Stecker passt durch.
WINDOWS = [(x, s * 20.0, 24.0, 24.0) for x in (-121.0, 0.0, 121.0) for s in (1, -1)]
# Kerben an den Stirnseiten: (Kante, Lage der Mitte, Breite, Tiefe)
NOTCHES = [("links", 0.0, 12.0, 6.0), ("rechts", 0.0, 12.0, 6.0)]
WALL = 3.0
CAV_L, CAV_W, CAV_R = 348.0, 92.0, 3.0
BODY_L, BODY_W, BODY_R = CAV_L + 2 * WALL, CAV_W + 2 * WALL, 6.0
FL_L, FL_W, FL_R, FL_T = 382.0, 126.0, 8.0, 8.0
POCK_L, POCK_W, POCK_R, POCK_D = 362.0, 106.0, 2.0, 3.0
DIFF_L, DIFF_W, DIFF_R = 361.0, 105.0, 1.5
GROOVE_L, GROOVE_W, GROOVE_B, GROOVE_D = 355.0, 99.0, 3.5, 2.3   # Mittellinie, Breite, Tiefe
# Blendenschrauben, überall ≥ 5 mm vom Rand. Ecken diagonal eingerückt wegen Radius FL_R.
SCREWS = ([(x, y) for x in (-93.0, 0.0, 93.0) for y in (-58.0, 58.0)]
          + [(x, y) for x in (-185.0, 185.0) for y in (-57.0, 57.0)] + [(-186.0, 0.0), (186.0, 0.0)])
INSERT_HOLE, INSERT_DEPTH = 2.5, 7.0     # Vorbohrung für Kunststoffschrauben 3 mm (keine Einsätze)
BEZEL_T, OPEN_L, OPEN_W, OPEN_R, BEZEL_HOLE = 4.0, 328.0, 88.0, 3.0, 3.4
CS_D = 6.3                 # Senkung 90° für M3-Senkkopf (Blende, Klemmbügel, Platte)
LED_GAP = 20.0
PLATE_GAP = 11.0           # Luft über den Klemmbügeln bis zur Alu-Platte (Montageplatz)
# Plattenschrauben neben der Matrix (Matrix endet bei ±160, Platte bei ±172)
STANDOFFS = [(x, y) for x in (-166.0, 166.0) for y in (-36.0, 36.0)]
STANDOFF_D = 9.0
MOUNTS = [(-FL_L / 6.0, 0.0), (FL_L / 6.0, 0.0)]   # Mittellinie, bei 1/3 und 2/3 der Länge
MOUNT_BOSS_D, MOUNT_BOSS_H = 16.0, 4.0
# Schlüssellöcher von außen (Deckenseite), nach innen geschlossen. MOUNTS = Lage der Deckenschrauben
# (Endstellung). Einhängen bei x - KH_SLIDE, dann die Lampe 10 mm schieben. Schraube 4 mm Linsenkopf (Kopf ≤ Ø8).
KH_SLIDE, KH_HEAD, KH_SHANK = 10.0, 10.0, 4.5   # Schiebeweg, Ø Einführung = Breite Kopfkanal, Schlitz
KH_LIP, KH_DEPTH = 2.0, 5.5                     # Steg unter dem Kopf, Tiefe Kopfkanal (Restwand 1,5)
PSU_L, PSU_W, PSU_H = 190.0, 52.0, 37.0     # MeanWell LPV-100-5 laut Datenblatt
PILLARS = [(x, y) for x in (-45.0, 45.0) for y in (-32.0, 32.0)]   # 2 mm neben dem Netzteil
PILLAR_D = 8.0
BAR_L, BAR_W, BAR_T = 80.0, 10.0, 4.0
# Prägungen zum Aufbohren, je eine mittig auf jeder Seite: (Wand quer zu Achse, Seite, Lage, Ø)
# Eine für die 230-V-Kabelverschraubung M16, eine für den Druckausgleich M16.
KNOCKOUTS = [("y", +1, 0.0, 16.2), ("y", -1, 0.0, 16.2), ("x", -1, 0.0, 16.2), ("x", +1, 0.0, 16.2)]
KO_SKIN = 0.8              # Restwand außen
KO_MARK_W, KO_MARK_D, KO_DOT = 0.8, 0.4, 2.0   # Markierungsring + Ankörnung außen

# Höhen z: 0 = Decke / Rückseite
Z_PSU0 = WALL + MOUNT_BOSS_H               # 7   Netzteil liegt auf den Füßen
Z_PSU1 = Z_PSU0 + PSU_H                    # 44
Z_PLATE = Z_PSU1 + BAR_T + PLATE_GAP       # 59
Z_MATRIX = Z_PLATE + PLATE_T               # 61
Z_LED = Z_MATRIX + MAT_T                   # 63
Z_DIFF = Z_LED + LED_GAP                   # 83
Z_FRONT = Z_DIFF + POCK_D                  # 86
Z_FLANGE = Z_FRONT - FL_T                  # 78
Z_GLAND = 16.0                             # nahe der Decke: Mutter innen (Ø24) frei über dem Boden, Sechskant außen frei

# STL/STEP für JLC3DP landen hier (leer lassen = kein Export)
EXPORT_DIR = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "export"))

NEW = adsk.fusion.FeatureOperations.NewBodyFeatureOperation
JOIN = adsk.fusion.FeatureOperations.JoinFeatureOperation
CUT = adsk.fusion.FeatureOperations.CutFeatureOperation


# ---------------------------------------------------------------- Hilfen
def mm(v):
    return v / 10.0  # Fusion rechnet intern in cm


def val(v_mm):
    return adsk.core.ValueInput.createByReal(mm(v_mm))


def sketch_at(comp, z, name):
    """Skizze auf einer zur XY-Ebene parallelen Ebene in Höhe z."""
    if abs(z) < 1e-9:
        plane = comp.xYConstructionPlane
    else:
        inp = comp.constructionPlanes.createInput()
        inp.setByOffset(comp.xYConstructionPlane, val(z))
        plane = comp.constructionPlanes.add(inp)
        plane.isLightBulbOn = False
    sk = comp.sketches.add(plane)
    sk.name = name
    sk.isVisible = False
    return sk, z


def pt(skz, x, y):
    sk, z = skz
    return sk.modelToSketchSpace(adsk.core.Point3D.create(mm(x), mm(y), mm(z)))


def rrect(skz, L, W, r, cx=0.0, cy=0.0):
    """Rechteck L×W um (cx, cy) mit Eckradius r."""
    sk = skz[0]
    lines = sk.sketchCurves.sketchLines.addTwoPointRectangle(
        pt(skz, cx - L / 2, cy - W / 2), pt(skz, cx + L / 2, cy + W / 2))
    if r <= 0:
        return
    ls = [lines.item(i) for i in range(lines.count)]
    corners = []
    for i in range(4):
        a, b = ls[i], ls[(i + 1) % 4]
        for pa in (a.startSketchPoint, a.endSketchPoint):
            for pb in (b.startSketchPoint, b.endSketchPoint):
                if pa.geometry.distanceTo(pb.geometry) < 1e-7:
                    corners.append((a, b, pa.geometry.copy()))
    for a, b, c in corners:
        sk.sketchCurves.sketchArcs.addFillet(a, c, b, c, mm(r))


def circles(skz, pts, d):
    for x, y in pts:
        skz[0].sketchCurves.sketchCircles.addByCenterRadius(pt(skz, x, y), mm(d / 2.0))


def profiles(sk):
    return [sk.profiles.item(i) for i in range(sk.profiles.count)]


def all_profiles(sk):
    coll = adsk.core.ObjectCollection.create()
    for p in profiles(sk):
        coll.add(p)
    return coll


def obround(skz, x1, x2, y, w):
    """Langloch von (x1, y) bis (x2, y), Breite w – aus 2 Kreisen und einem Rechteck."""
    circles(skz, [(x1, y), (x2, y)], w)
    skz[0].sketchCurves.sketchLines.addTwoPointRectangle(pt(skz, x1, y - w / 2.0), pt(skz, x2, y + w / 2.0))


def most_loops(sk):
    return max(profiles(sk), key=lambda p: p.profileLoops.count)


def extrude(comp, prof, dist_mm, op):
    return comp.features.extrudeFeatures.addSimple(prof, val(dist_mm), op)


def new_component(root, name):
    occ = root.occurrences.addNewComponent(adsk.core.Matrix3D.create())
    occ.component.name = name
    return occ.component


def wall_face(body, axis, side, half):
    """Größte ebene Wandfläche quer zu axis ('x'/'y') auf Seite side (-1/+1) bei |Lage| = half."""
    best = None
    for f in body.faces:
        if f.geometry.surfaceType != adsk.core.SurfaceTypes.PlaneSurfaceType:
            continue
        ok, nrm = f.evaluator.getNormalAtPoint(f.pointOnFace)
        comp_n = nrm.x if axis == "x" else nrm.y
        comp_c = f.centroid.x if axis == "x" else f.centroid.y
        if ok and abs(comp_n) > 0.99 and abs(comp_c - side * mm(half)) < mm(0.1):
            if best is None or f.area > best.area:
                best = f
    return best


def wall_sketch(c, face, name, a, axis):
    sk = c.sketches.addWithoutEdges(face)
    sk.name = name
    sk.isVisible = False
    if axis == "x":
        p = adsk.core.Point3D.create(face.centroid.x, mm(a), mm(Z_GLAND))
    else:
        p = adsk.core.Point3D.create(mm(a), face.centroid.y, mm(Z_GLAND))
    return sk, sk.modelToSketchSpace(p)


def symmetric_cut(c, prof, full_mm):
    ext = c.features.extrudeFeatures
    inp = ext.createInput(prof, CUT)
    inp.setSymmetricExtent(val(full_mm), True)
    ext.add(inp)


def knockout(c, body, axis, side, a, d, name):
    """Prägung: innen bis auf KO_SKIN ausgespart, außen Markierungsring + Ankörnung."""
    half_in = (CAV_L if axis == "x" else CAV_W) / 2.0
    half_out = (BODY_L if axis == "x" else BODY_W) / 2.0
    sk, ctr = wall_sketch(c, wall_face(body, axis, side, half_in), name + "_innen", a, axis)
    sk.sketchCurves.sketchCircles.addByCenterRadius(ctr, mm(d / 2.0))
    symmetric_cut(c, sk.profiles.item(0), 2 * (WALL - KO_SKIN))
    sk, ctr = wall_sketch(c, wall_face(body, axis, side, half_out), name + "_ring", a, axis)
    sk.sketchCurves.sketchCircles.addByCenterRadius(ctr, mm(d / 2.0))
    sk.sketchCurves.sketchCircles.addByCenterRadius(ctr, mm(d / 2.0 + KO_MARK_W))
    ring = [p for p in profiles(sk) if p.profileLoops.count == 2][0]
    symmetric_cut(c, ring, 2 * KO_MARK_D)
    sk, ctr = wall_sketch(c, wall_face(body, axis, side, half_out), name + "_koerner", a, axis)
    sk.sketchCurves.sketchCircles.addByCenterRadius(ctr, mm(KO_DOT / 2.0))
    symmetric_cut(c, sk.profiles.item(0), 2 * KO_MARK_D)


# ---------------------------------------------------------------- Bauteile
def build_housing(c):
    s = sketch_at(c, 0, "Grundkoerper"); rrect(s, BODY_L, BODY_W, BODY_R)
    extrude(c, s[0].profiles.item(0), Z_FRONT, NEW)
    s = sketch_at(c, Z_FLANGE, "Flansch"); rrect(s, FL_L, FL_W, FL_R)
    extrude(c, s[0].profiles.item(0), FL_T, JOIN)
    body = c.bRepBodies.item(0)
    body.name = "Gehaeuse"

    s = sketch_at(c, Z_FRONT, "Innenraum"); rrect(s, CAV_L, CAV_W, CAV_R)
    extrude(c, s[0].profiles.item(0), -(Z_FRONT - WALL), CUT)

    s = sketch_at(c, Z_FRONT, "Tasche"); rrect(s, POCK_L, POCK_W, POCK_R)
    extrude(c, s[0].profiles.item(0), -POCK_D, CUT)

    s = sketch_at(c, Z_DIFF, "Dichtnut")
    rrect(s, GROOVE_L + GROOVE_B, GROOVE_W + GROOVE_B, POCK_R + GROOVE_B / 2)
    rrect(s, GROOVE_L - GROOVE_B, GROOVE_W - GROOVE_B, 0.5)
    ring = [p for p in profiles(s[0]) if p.profileLoops.count == 2][0]
    extrude(c, ring, -GROOVE_D, CUT)

    s = sketch_at(c, Z_FRONT, "Einsaetze_Flansch"); circles(s, SCREWS, INSERT_HOLE)
    extrude(c, all_profiles(s[0]), -INSERT_DEPTH, CUT)

    # Säulen für die Alu-Platte
    s = sketch_at(c, WALL, "Plattensaeulen"); circles(s, STANDOFFS, STANDOFF_D)
    extrude(c, all_profiles(s[0]), Z_PLATE - WALL, JOIN)
    s = sketch_at(c, Z_PLATE, "Plattensaeulen_Bohrung"); circles(s, STANDOFFS, INSERT_HOLE)
    extrude(c, all_profiles(s[0]), -INSERT_DEPTH, CUT)

    # Säulen für die Klemmbügel des Netzteils
    s = sketch_at(c, WALL - 1.0, "Buegelsaeulen"); circles(s, PILLARS, PILLAR_D)
    extrude(c, all_profiles(s[0]), Z_PSU1 - WALL + 1.0, JOIN)
    s = sketch_at(c, Z_PSU1, "Buegelsaeulen_Bohrung"); circles(s, PILLARS, INSERT_HOLE)
    extrude(c, all_profiles(s[0]), -INSERT_DEPTH, CUT)

    # Füße für das Netzteil = Deckenbefestigung mit Schlüssellöchern (von außen, nach innen geschlossen)
    s = sketch_at(c, WALL - 1.0, "Fuesse")
    for x, y in MOUNTS:
        obround(s, x - KH_SLIDE, x, y, MOUNT_BOSS_D)
    extrude(c, all_profiles(s[0]), MOUNT_BOSS_H + 1.0, JOIN)
    s = sketch_at(c, 0.0, "Schluesselloch_Schlitz")
    for x, y in MOUNTS:
        obround(s, x - KH_SLIDE, x, y, KH_SHANK)
        circles(s, [(x - KH_SLIDE, y)], KH_HEAD)
    extrude(c, all_profiles(s[0]), KH_DEPTH, CUT)
    s = sketch_at(c, KH_LIP, "Schluesselloch_Kopfkanal")
    for x, y in MOUNTS:
        obround(s, x - KH_SLIDE, x, y, KH_HEAD)
    extrude(c, all_profiles(s[0]), KH_DEPTH - KH_LIP, CUT)

    # Prägungen für Kabelverschraubung (M16) und Druckausgleich (M12) an allen Seiten
    for i, (axis, side, a, d) in enumerate(KNOCKOUTS):
        knockout(c, body, axis, side, a, d, "Praegung_%d" % (i + 1))
    return body


def countersink(c, body, d_hole, d_cs=CS_D):
    """Senkt alle Bohrungen Ø d_hole auf der Oberseite (größtes z) des Körpers an, 90°."""
    z_top = body.boundingBox.maxPoint.z
    edges = adsk.core.ObjectCollection.create()
    for e in body.edges:
        g = e.geometry
        if (g.curveType == adsk.core.Curve3DTypes.Circle3DCurveType
                and abs(g.radius - mm(d_hole / 2.0)) < 1e-4 and abs(g.center.z - z_top) < 1e-4):
            edges.add(e)
    if edges.count == 0:
        raise RuntimeError("Keine Bohrungen zum Ansenken an " + body.name)
    chamfers = c.features.chamferFeatures
    dist = val((d_cs - d_hole) / 2.0)
    try:
        inp = chamfers.createInput2()
        inp.chamferEdgeSets.addEqualDistanceChamferEdgeSet(edges, dist, False)
    except AttributeError:          # ältere Fusion-Versionen
        inp = chamfers.createInput(edges, False)
        inp.setToEqualDistance(dist)
    chamfers.add(inp)


def build_bezel(c):
    s = sketch_at(c, Z_FRONT, "Blende")
    rrect(s, FL_L, FL_W, FL_R)
    rrect(s, OPEN_L, OPEN_W, OPEN_R)
    circles(s, SCREWS, BEZEL_HOLE)
    b = extrude(c, most_loops(s[0]), BEZEL_T, NEW).bodies.item(0)
    b.name = "Blende"
    countersink(c, b, BEZEL_HOLE)
    return b


def build_diffuser(c):
    s = sketch_at(c, Z_DIFF, "Diffusor"); rrect(s, DIFF_L, DIFF_W, DIFF_R)
    b = extrude(c, s[0].profiles.item(0), POCK_D, NEW).bodies.item(0)
    b.name = "Diffusor"
    try:
        b.opacity = 0.4
    except Exception:
        pass


def build_plate(c):
    s = sketch_at(c, Z_PLATE, "Platte")
    rrect(s, PLATE_L, PLATE_W, PLATE_R)
    circles(s, STANDOFFS, PLATE_HOLE)
    body = extrude(c, most_loops(s[0]), PLATE_T, NEW).bodies.item(0)
    body.name = "Alu-Platte"
    s = sketch_at(c, Z_PLATE + PLATE_T, "Platte_Kerben")
    hl, hw = PLATE_L / 2.0, PLATE_W / 2.0
    for edge, a, nw, nd in NOTCHES:
        w = nw / 2.0
        p1, p2 = {"oben": ((a - w, hw - nd), (a + w, hw + 1.0)),
                  "unten": ((a - w, -hw - 1.0), (a + w, -hw + nd)),
                  "rechts": ((hl - nd, a - w), (hl + 1.0, a + w)),
                  "links": ((-hl - 1.0, a - w), (-hl + nd, a + w))}[edge]
        s[0].sketchCurves.sketchLines.addTwoPointRectangle(pt(s, *p1), pt(s, *p2))
    for x, y, ww, wh in WINDOWS:
        s[0].sketchCurves.sketchLines.addTwoPointRectangle(
            pt(s, x - ww / 2, y - wh / 2), pt(s, x + ww / 2, y + wh / 2))
    extrude(c, all_profiles(s[0]), -PLATE_T, CUT)
    countersink(c, body, PLATE_HOLE)
    return body


def export_plate(c, body):
    """Alu-Platte für JLCCNC: STEP und DXF (Kontur der Oberseite)."""
    if not EXPORT_DIR:
        return ""
    os.makedirs(EXPORT_DIR, exist_ok=True)
    em = c.parentDesign.exportManager
    em.execute(em.createSTEPExportOptions(os.path.join(EXPORT_DIR, "Alu-Platte.step"), c))
    top = max((f for f in body.faces if f.geometry.surfaceType == adsk.core.SurfaceTypes.PlaneSurfaceType),
              key=lambda f: (round(f.area, 3), f.pointOnFace.z))
    sk = c.sketches.add(top)       # übernimmt Außenkontur, Kerben und Bohrungen
    sk.name = "Platte_DXF"
    sk.saveAsDXF(os.path.join(EXPORT_DIR, "Alu-Platte.dxf"))
    return "\nAlu-Platte.step / .dxf für JLCCNC (2 mm AlMg3)"


def build_matrix(c):
    s = sketch_at(c, Z_MATRIX, "Matrix"); rrect(s, MAT_L, MAT_W, 0)
    extrude(c, s[0].profiles.item(0), MAT_T, NEW).bodies.item(0).name = "Matrix 8x32"


def build_psu(c):
    s = sketch_at(c, Z_PSU0, "Netzteil"); rrect(s, PSU_L, PSU_W, 2.0)
    extrude(c, s[0].profiles.item(0), PSU_H, NEW).bodies.item(0).name = "LPV-100-5"


def build_bar(c, xb):
    """Ein Klemmbügel je Komponente – sonst sieht JLC im STEP einen Zusammenbau."""
    s = sketch_at(c, Z_PSU1, "Klemmbuegel")
    sk = s[0]
    sk.sketchCurves.sketchLines.addTwoPointRectangle(
        pt(s, xb - BAR_W / 2, -BAR_L / 2), pt(s, xb + BAR_W / 2, BAR_L / 2))
    circles(s, [(xb, y) for x, y in PILLARS if x == xb], BEZEL_HOLE)
    b = extrude(c, most_loops(sk), BAR_T, NEW).bodies.item(0)
    b.name = "Klemmbuegel"
    countersink(c, b, BEZEL_HOLE)
    return b


def export(design, items):
    if not EXPORT_DIR:
        return ""
    os.makedirs(EXPORT_DIR, exist_ok=True)
    em = design.exportManager
    for name, comp, body in items:
        stl = em.createSTLExportOptions(body, os.path.join(EXPORT_DIR, name + ".stl"))
        stl.meshRefinement = adsk.fusion.MeshRefinementSettings.MeshRefinementHigh
        em.execute(stl)
        em.execute(em.createSTEPExportOptions(os.path.join(EXPORT_DIR, name + ".step"), comp))
    return "\nExport: " + EXPORT_DIR + "\n(Klemmbügel 2× drucken)"


# ---------------------------------------------------------------- Start
def build():
    """Baut das Modell und exportiert. Gibt (ok, msg) zurück, zeigt nie eine MessageBox."""
    app = adsk.core.Application.get()
    try:
        app.documents.add(adsk.core.DocumentTypes.FusionDesignDocumentType)
        design = adsk.fusion.Design.cast(app.activeProduct)
        design.designType = adsk.fusion.DesignTypes.ParametricDesignType
        design.fusionUnitsManager.distanceDisplayUnits = adsk.fusion.DistanceUnits.MillimeterDistanceUnits
        root = design.rootComponent

        c_housing = new_component(root, "Gehaeuse")
        housing = build_housing(c_housing)       # zuerst: Schnitte treffen nur das Gehäuse
        c_bezel = new_component(root, "Blende")
        bezel = build_bezel(c_bezel)
        build_diffuser(new_component(root, "Diffusor"))
        c_plate = new_component(root, "Alu-Platte")
        plate = build_plate(c_plate)
        build_matrix(new_component(root, "Matrix"))
        build_psu(new_component(root, "Netzteil"))
        c_bar = new_component(root, "Klemmbuegel")
        bar = build_bar(c_bar, -45.0)
        build_bar(new_component(root, "Klemmbuegel_2"), 45.0)

        app.activeViewport.fit()
        msg = "BalkonLampe-Gehäuse (8×32) fertig."
        try:
            msg += export(design, [("Gehaeuse", c_housing, housing), ("Blende", c_bezel, bezel),
                                   ("Klemmbuegel", c_bar, bar)])
            msg += export_plate(c_plate, plate)
        except Exception:
            msg += "\nExport fehlgeschlagen:\n" + traceback.format_exc()
        return True, msg
    except Exception:
        return False, "Fehler:\n" + traceback.format_exc()


def run(context):
    _, msg = build()
    adsk.core.Application.get().userInterface.messageBox(msg)

"""3D parts of the overlays, rendered once with Blender and shipped as PNG in data/design.

  /Applications/Blender.app/Contents/MacOS/Blender -b --factory-startup --python tools/design/render-3d.py -- data/design

Ring (front view, orthographic, same framing for all parts so the plugin can put them together):
  ring-spur.png    track (full circle, translucent)
  ring-bogen.png   arc (full circle); the plugin clips it to the progress
  ring-kappe.png   round end of the arc (sphere in the image centre); drawn at both ends of the arc
  ring-nabe.png    hub of the logo
Sun lights only, so a cap looks the same wherever it sits on the ring.

Spool (3/4 view) at five fill levels 0..4 (empty .. full):
  spule-rahmen-N.png    flanges and core; where the winding is in front, transparent
  spule-wicklung-N.png  winding only, light grey; the plugin multiplies it with the filament color (N = 1..4)
The two layers add up exactly (draw with "plus lighter"), so there is no seam between them.

Geometry and materials follow the FilMaNH videos (blender/studio.py there), colors from the app theme.
"""
import math
import sys
from pathlib import Path

import bmesh
import bpy
from mathutils import Vector

ZIEL = Path(sys.argv[sys.argv.index("--") + 1] if "--" in sys.argv else "data/design").resolve()
ZIEL.mkdir(parents=True, exist_ok=True)

AKZENT = "#7c9cff"
RING_R = 0.41        # centre line of the ring
RING_T = 0.09        # tube radius of the arc
RING_GROESSE = 512   # px; the image spans ORTHO units
ORTHO = 1.12
SPULE_GROESSE = 384


def lin(hexfarbe, a=1.0):
    h = hexfarbe.lstrip("#")
    c = [int(h[i:i + 2], 16) / 255 for i in (0, 2, 4)]
    c = [x / 12.92 if x <= 0.04045 else ((x + 0.055) / 1.055) ** 2.4 for x in c]
    return (*c, a)


def szene(groesse):
    bpy.ops.wm.read_factory_settings(use_empty=True)
    sc = bpy.context.scene
    sc.render.engine = "BLENDER_EEVEE"
    sc.render.resolution_x = sc.render.resolution_y = groesse
    sc.render.resolution_percentage = 100
    sc.render.film_transparent = True
    sc.render.image_settings.file_format = "PNG"
    sc.render.image_settings.color_mode = "RGBA"
    sc.render.image_settings.compression = 100
    ee = sc.eevee
    ee.taa_render_samples = 64
    ee.use_raytracing = True
    ee.use_shadows = True
    sc.view_settings.view_transform = "AgX"
    for look in ("AgX - Punchy", "Punchy"):
        try:
            sc.view_settings.look = look
            break
        except Exception:
            continue
    welt = bpy.data.worlds.new("Welt")
    sc.world = welt
    welt.use_nodes = True
    hg = welt.node_tree.nodes["Background"]
    hg.inputs["Color"].default_value = lin("#06070b")
    hg.inputs["Strength"].default_value = 1.0
    return sc


def material(name, farbe, rau=0.5, coat=0.0, leucht=None, leuchtkraft=0.0, alpha=1.0):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    p = m.node_tree.nodes["Principled BSDF"]
    p.inputs["Base Color"].default_value = lin(farbe)
    p.inputs["Roughness"].default_value = rau
    if coat:
        p.inputs["Coat Weight"].default_value = coat
        p.inputs["Coat Roughness"].default_value = 0.08
    if leucht:
        p.inputs["Emission Color"].default_value = lin(leucht)
        p.inputs["Emission Strength"].default_value = leuchtkraft
    if alpha < 1:
        p.inputs["Alpha"].default_value = alpha
        m.surface_render_method = "BLENDED"
    return m


def rillen(m, periode, staerke=0.9):
    """Fine grooves across Z (object space): the filament winding."""
    n, l = m.node_tree.nodes, m.node_tree.links
    p = n["Principled BSDF"]
    tc = n.new("ShaderNodeTexCoord")
    sep = n.new("ShaderNodeSeparateXYZ")
    teil = n.new("ShaderNodeMath"); teil.operation = "DIVIDE"; teil.inputs[1].default_value = periode
    fr = n.new("ShaderNodeMath"); fr.operation = "FRACT"
    ab = n.new("ShaderNodeMath"); ab.operation = "SUBTRACT"; ab.inputs[1].default_value = 0.5
    be = n.new("ShaderNodeMath"); be.operation = "ABSOLUTE"
    bump = n.new("ShaderNodeBump")
    bump.inputs["Strength"].default_value = staerke
    bump.inputs["Distance"].default_value = periode * 0.35
    l.new(tc.outputs["Object"], sep.inputs[0])
    l.new(sep.outputs["Z"], teil.inputs[0])
    l.new(teil.outputs[0], fr.inputs[0])
    l.new(fr.outputs[0], ab.inputs[0])
    l.new(ab.outputs[0], be.inputs[0])
    l.new(be.outputs[0], bump.inputs["Height"])
    l.new(bump.outputs["Normal"], p.inputs["Normal"])


def objekt(name, mesh, mat=None, ort=(0, 0, 0), dreh=(0, 0, 0)):
    o = bpy.data.objects.new(name, mesh)
    bpy.context.scene.collection.objects.link(o)
    o.location = ort
    o.rotation_euler = dreh
    if mat:
        o.data.materials.append(mat)
    return o


def glatt(o, winkel=35):
    try:
        o.data.shade_smooth_by_angle(angle=math.radians(winkel))
    except Exception:
        for f in o.data.polygons:
            f.use_smooth = True


def bevel(o, breite, segmente=3):
    mod = o.modifiers.new("Fase", "BEVEL")
    mod.width = breite
    mod.segments = segmente
    mod.limit_method = "ANGLE"


def richte(o, ziel):
    o.rotation_euler = (Vector(ziel) - o.location).to_track_quat("-Z", "Y").to_euler()


def sonne(name, farbe, kraft, richtung, winkel=12):
    d = bpy.data.lights.new(name, "SUN")
    d.color = lin(farbe)[:3]
    d.energy = kraft
    d.angle = math.radians(winkel)
    o = bpy.data.objects.new(name, d)
    bpy.context.scene.collection.objects.link(o)
    o.location = richtung
    richte(o, (0, 0, 0))


def flaeche(name, farbe, kraft, ort, groesse):
    d = bpy.data.lights.new(name, "AREA")
    d.color = lin(farbe)[:3]
    d.energy = kraft
    d.size = groesse
    o = bpy.data.objects.new(name, d)
    bpy.context.scene.collection.objects.link(o)
    o.location = ort
    richte(o, (0, 0, 0))


def rohr(name, r_innen, r_aussen, laenge, segmente=128):
    me = bpy.data.meshes.new(name)
    bm = bmesh.new()
    ringe = []
    for r, z in ((r_aussen, -laenge / 2), (r_aussen, laenge / 2), (r_innen, laenge / 2), (r_innen, -laenge / 2)):
        ringe.append([bm.verts.new((r * math.cos(2 * math.pi * i / segmente), r * math.sin(2 * math.pi * i / segmente), z)) for i in range(segmente)])
    for a in range(4):
        b = (a + 1) % 4
        for i in range(segmente):
            j = (i + 1) % segmente
            bm.faces.new((ringe[a][i], ringe[a][j], ringe[b][j], ringe[b][i]))
    bm.normal_update()
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    bm.to_mesh(me)
    bm.free()
    return me


def zylinder(name, r, laenge, segmente=96):
    me = bpy.data.meshes.new(name)
    bm = bmesh.new()
    bmesh.ops.create_cone(bm, cap_ends=True, segments=segmente, radius1=r, radius2=r, depth=laenge)
    bm.to_mesh(me)
    bm.free()
    return me


def kugel(name, r, seg=64):
    me = bpy.data.meshes.new(name)
    bm = bmesh.new()
    bmesh.ops.create_uvsphere(bm, u_segments=seg, v_segments=seg // 2, radius=r)
    bm.to_mesh(me)
    bm.free()
    return me


def torus(name, R, r, seg=192, rseg=40):
    me = bpy.data.meshes.new(name)
    bm = bmesh.new()
    ringe = []
    for i in range(seg):
        a = 2 * math.pi * i / seg
        ring = []
        for j in range(rseg):
            b = 2 * math.pi * j / rseg
            ring.append(bm.verts.new(((R + r * math.cos(b)) * math.cos(a), (R + r * math.cos(b)) * math.sin(a), r * math.sin(b))))
        ringe.append(ring)
    for i in range(seg):
        for j in range(rseg):
            bm.faces.new((ringe[i][j], ringe[(i + 1) % seg][j], ringe[(i + 1) % seg][(j + 1) % rseg], ringe[i][(j + 1) % rseg]))
    bm.to_mesh(me)
    bm.free()
    return me


def render(name):
    sc = bpy.context.scene
    sc.render.filepath = str(ZIEL / name)
    bpy.ops.render.render(write_still=True)
    print("geschrieben:", name)


# ───────────────────────────────────────────────────────── Ring

def ring_teile():
    """One scene per part; the camera looks from -Y, the ring lies in the XZ plane."""
    teile = {
        "ring-spur.png": lambda: objekt("Spur", torus("Spur", RING_R, RING_T * 0.92), material("Spur", "#ffffff", rau=0.28, coat=0.8, alpha=0.2), dreh=(math.pi / 2, 0, 0)),
        "ring-bogen.png": lambda: objekt("Bogen", torus("Bogen", RING_R, RING_T), material("Bogen", "#4f74f0", rau=0.25, coat=0.5, leucht=AKZENT, leuchtkraft=0.12), dreh=(math.pi / 2, 0, 0)),
        "ring-kappe.png": lambda: objekt("Kappe", kugel("Kappe", RING_T), material("Kappe", "#4f74f0", rau=0.25, coat=0.5, leucht=AKZENT, leuchtkraft=0.12)),
        "ring-nabe.png": lambda: objekt("Nabe", torus("Nabe", 0.07, 0.03, 96, 24), material("Nabe", "#f3f3f6", rau=0.35, coat=0.5), dreh=(math.pi / 2, 0, 0)),
    }
    for name, bau in teile.items():
        sc = szene(RING_GROESSE)
        o = bau()
        glatt(o, 80)
        cd = bpy.data.cameras.new("Kamera")
        cd.type = "ORTHO"
        cd.ortho_scale = ORTHO
        cam = bpy.data.objects.new("Kamera", cd)
        sc.collection.objects.link(cam)
        sc.camera = cam
        cam.location = (0, -3, 0)
        richte(cam, (0, 0, 0))
        sonne("Haupt", "#fff4e8", 4.2, (-1.2, -2.0, 1.6), 14)
        sonne("Kante", AKZENT, 2.2, (1.6, 0.9, 1.0), 10)
        sonne("Fuell", "#cfd8ff", 1.3, (1.3, -1.8, -0.6), 20)
        render(name)


# ───────────────────────────────────────────────────────── Spool

SPULE_R = 0.1
SPULE_B = 0.067
KERN_R = 0.042


def spule(fuell):
    """Spool with its axis along local Z; returns (frame parts, winding or None)."""
    t = 0.0028
    mf = material("Flansch", "#2a2d34", rau=0.3, coat=0.3)
    rahmen = []
    for s in (-1, 1):
        fl = objekt(f"Flansch{s}", rohr("Flansch", 0.0275, SPULE_R, t), mf, ort=(0, 0, s * (SPULE_B / 2 - t / 2)))
        for i in range(5):
            a = 2 * math.pi * i / 5 + 0.3
            loch = objekt(f"Loch{s}{i}", zylinder("Loch", 0.016, 0.02), None, ort=(0.068 * math.cos(a), 0.068 * math.sin(a), 0))
            loch.parent = fl
            loch.hide_render = True
            loch.hide_viewport = True
            b = fl.modifiers.new(f"Fenster{i}", "BOOLEAN")
            b.operation = "DIFFERENCE"
            b.object = loch
            b.solver = "EXACT"
        bevel(fl, 0.0008, 2)
        glatt(fl)
        rahmen.append(fl)
    kern = objekt("Kern", rohr("Kern", 0.0275, KERN_R, SPULE_B - 2 * t), mf)
    glatt(kern)
    rahmen.append(kern)
    wicklung = None
    if fuell > 0.005:
        r = KERN_R + fuell * (SPULE_R - 0.006 - KERN_R)
        mw = material("Filament", "#d9dadc", rau=0.34)
        rillen(mw, 0.00175)
        wicklung = objekt("Wicklung", rohr("Wicklung", KERN_R - 0.001, r, SPULE_B - 2 * t - 0.0006), mw)
        bevel(wicklung, 0.0016, 3)
        glatt(wicklung)
    return rahmen, wicklung


def spulen():
    for stufe in range(5):
        fuell = stufe / 4
        for teil in ("rahmen", "wicklung"):
            if teil == "wicklung" and stufe == 0:
                continue
            sc = szene(SPULE_GROESSE)
            wurzel = bpy.data.objects.new("Spule", None)
            sc.collection.objects.link(wurzel)
            wurzel.rotation_euler = (math.radians(90), 0, math.radians(-50))
            rahmen, wicklung = spule(fuell)
            for o in rahmen + ([wicklung] if wicklung else []):
                if o.parent is None:
                    o.parent = wurzel
            # The other layer stays in the picture as a hole (holdout), so both layers add up exactly
            for o in rahmen:
                o.is_holdout = teil == "wicklung"
            if wicklung:
                wicklung.is_holdout = teil == "rahmen"
            cd = bpy.data.cameras.new("Kamera")
            cd.lens = 70
            cam = bpy.data.objects.new("Kamera", cd)
            sc.collection.objects.link(cam)
            sc.camera = cam
            abst = 0.42
            cam.location = (abst * 0.35, -abst, abst * 0.32)
            richte(cam, (0, 0, 0))
            flaeche("Haupt", "#fff4e8", 60, (-0.5, -0.67, 0.76), abst)
            flaeche("Kante", AKZENT, 40, (0.76, 0.5, 0.42), abst * 0.6)
            flaeche("Fuell", "#ffffff", 12, (0.67, -0.76, -0.17), abst)
            render(f"spule-{teil}-{stufe}.png")


ring_teile()
spulen()

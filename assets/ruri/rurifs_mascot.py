"""rurifs イメージキャラクター「ディスクを抱えたラッコ」(Blender 5.2 向け)

GUI:  テキストエディタで開いて実行
CLI:  blender -b -P rurifs_mascot.py -- --render
      (カレントディレクトリに背景が透明な rurifs_mascot.png を出力)
"""
import colorsys
import math
import os
import random
import sys

import bmesh
import bpy
from mathutils import Vector

FUR_COLOR = "6E5F55"    # 体の毛 (灰色がかった茶色)
HEAD_COLOR = "CBC2B6"   # 頭の毛 (白っぽい)
CREAM_COLOR = "E2DBD0"  # 顔・口まわり
PAW_COLOR = "453A34"    # 手足・しっぽ
DARK_COLOR = "2A1C1A"   # 目・鼻・口
PINK_COLOR = "FF9AA8"   # ほっぺ・耳の内側
BLUE_COLOR = "2FA8FF"   # 青いレーザーの光

FUR_AMOUNT = 1.0        # 毛の量 (重いときは 0.5 などに下げる)

HEAD_SCALE = 0.80       # 頭の大きさ (1.0 で元のサイズ)
HEAD_WIDTH = 0.88       # 頭の横幅 (小さくすると細くなる)
HEAD_PARTS = {"Head", "Face", "Muzzle", "Ear", "EarInner", "Eye", "Shine", "ShineSmall",
              "Cheek", "Whisker", "Nose", "Mouth", "Tuft",
              "HeadFur", "EarFur", "FaceFur", "MuzzleFur"}

# 体の毛色 (下の濃い色 → 上の白っぽい色)
SHADES = ("6E5F55", "877970", "A89D92", "CBC2B6")

COLLECTION_NAME = "RurifsMascot"
FACE_SHAPES = []  # 顔の表面を作る楕円体 (中心, 半径)


def reset_collection():
    for name in (COLLECTION_NAME, "BlurayfsMascot"):  # 旧名のモデルも削除する
        old = bpy.data.collections.get(name)
        if old:
            for obj in list(old.objects):
                bpy.data.objects.remove(obj, do_unlink=True)
            bpy.data.collections.remove(old)
    col = bpy.data.collections.new(COLLECTION_NAME)
    bpy.context.scene.collection.children.link(col)
    return col


def srgb_to_linear(c):
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def material(name, hex_color, roughness=0.7, glow=0.0, metallic=0.0):
    rgba = [srgb_to_linear(int(hex_color[i:i + 2], 16) / 255) for i in (0, 2, 4)] + [1.0]
    name = "Mascot_" + name
    mat = bpy.data.materials.get(name) or bpy.data.materials.new(name)
    if mat.node_tree is None:
        mat.use_nodes = True
    mat.diffuse_color = rgba
    bsdf = next(n for n in mat.node_tree.nodes if n.type == "BSDF_PRINCIPLED")
    bsdf.inputs["Base Color"].default_value = rgba
    bsdf.inputs["Roughness"].default_value = roughness
    bsdf.inputs["Metallic"].default_value = metallic
    bsdf.inputs["Emission Color"].default_value = rgba
    bsdf.inputs["Emission Strength"].default_value = glow
    return mat


def link(col, name, data, mat=None):
    obj = bpy.data.objects.new(name, data)
    col.objects.link(obj)
    if mat:
        data.materials.append(mat)
    return obj


def sphere(col, name, loc, size, mat, rot=(0, 0, 0)):
    bm = bmesh.new()
    bmesh.ops.create_uvsphere(bm, u_segments=48, v_segments=24, radius=1.0)
    mesh = bpy.data.meshes.new(name)
    bm.to_mesh(mesh)
    bm.free()
    for poly in mesh.polygons:
        poly.use_smooth = True
    obj = link(col, name, mesh, mat)
    obj.location, obj.scale, obj.rotation_euler = loc, size, rot
    return obj


def tube(col, name, points, radius, mat, tapers=None):
    curve = bpy.data.curves.new(name, "CURVE")
    curve.dimensions = "3D"
    curve.bevel_depth = radius
    curve.bevel_resolution = 8
    curve.use_fill_caps = True
    spline = curve.splines.new("BEZIER")
    spline.bezier_points.add(len(points) - 1)
    for bp, co, taper in zip(spline.bezier_points, points, tapers or [1.0] * len(points)):
        bp.co, bp.radius = co, taper
        bp.handle_left_type = bp.handle_right_type = "AUTO"
    return link(col, name, curve, mat)


def face_surface(x, z, offset=0.0):
    """顔の一番手前の表面の位置と、外向きの方向"""
    hits = []
    for (c, r) in FACE_SHAPES:
        k = 1 - ((x - c[0]) / r[0]) ** 2 - ((z - c[2]) / r[2]) ** 2
        if k > 0:
            y = c[1] - r[1] * math.sqrt(k)
            normal = Vector(((x - c[0]) / r[0] ** 2, (y - c[1]) / r[1] ** 2,
                             (z - c[2]) / r[2] ** 2)).normalized()
            hits.append((y, normal))
    y, normal = min(hits, key=lambda h: h[0])
    return Vector((x, y, z)) + normal * offset, normal


def on_face(col, name, x, z, size, mat, offset=0.0):
    loc, normal = face_surface(x, z, offset)
    return sphere(col, name, loc, size, mat, normal.to_track_quat("-Y", "Z").to_euler())


def face_shape(col, name, center, size, mat):
    FACE_SHAPES.append((center, size))
    return sphere(col, name, center, size, mat)


def disc(col, name, center, inner, outer, mat, segments=96):
    """穴のあいた円盤。角度によって色が変わる"""
    half = 0.022
    verts, colors = [], []
    for i in range(segments):
        a = 2 * math.pi * i / segments
        hue = 0.58 + 0.2 * math.sin(2 * a + 0.6)
        for r, y, sat in ((inner, -half, 0.25), (outer, -half, 0.65),
                          (outer, half, 0.65), (inner, half, 0.25)):
            verts.append((r * math.cos(a), y, r * math.sin(a)))
            rgb = colorsys.hsv_to_rgb(hue, sat, 0.95)
            colors.append([srgb_to_linear(v) for v in rgb] + [1.0])
    faces = []
    for i in range(segments):
        p, q = i * 4, (i + 1) % segments * 4
        for k in range(4):
            faces.append((p + k, p + (k + 1) % 4, q + (k + 1) % 4, q + k))
    mesh = bpy.data.meshes.new(name)
    mesh.from_pydata(verts, [], faces)
    attr = mesh.color_attributes.new("disc_color", "FLOAT_COLOR", "POINT")
    for item, color in zip(attr.data, colors):
        item.color = color
    obj = link(col, name, mesh, mat)
    obj.location = center
    return obj


def disc_material():
    mat = material("Disc", "BFD8FF", 0.2, glow=0.15, metallic=0.35)
    nodes, links = mat.node_tree.nodes, mat.node_tree.links
    attr = nodes.new("ShaderNodeAttribute")
    attr.attribute_name = "disc_color"
    bsdf = next(n for n in nodes if n.type == "BSDF_PRINCIPLED")
    for socket in ("Base Color", "Emission Color"):
        links.new(attr.outputs["Color"], bsdf.inputs[socket])
    return mat


def nose(col, mat):
    """大きな逆三角形の鼻 (球の上側を広げ、下側をすぼめる)"""
    obj = on_face(col, "Nose", 0, 2.2, (0.165, 0.095, 0.115), mat, 0.04)
    for v in obj.data.vertices:
        v.co.x *= 1.0 + 0.5 * v.co.z


def whiskers(col, mat):
    """白くて太めのひげをたくさん"""
    random.seed(11)
    for s in (-1, 1):
        for row, z in enumerate((2.13, 2.07, 2.01)):
            for i in range(5):
                x = 0.1 + 0.055 * i
                start = face_surface(s * x, z + random.uniform(-0.015, 0.015))[0]
                length = 0.17 + 0.04 * i + random.uniform(0.0, 0.06)
                middle = start + Vector((s * length * 0.6, -0.11, -0.02 * row))
                end = start + Vector((s * length, -0.07, -length * (0.25 + 0.2 * row)))
                tube(col, "Whisker", [start, middle, end], 0.007, mat, [1.0, 0.75, 0.25])


def build(col):
    fur = material("Fur", FUR_COLOR, 0.8)
    head = material("HeadSkin", HEAD_COLOR, 0.8)
    cream = material("Cream", CREAM_COLOR, 0.8)
    paw = material("Paw", PAW_COLOR, 0.8)
    dark = material("Dark", DARK_COLOR, 0.2)
    pink = material("Pink", "D9A9A6")
    white = material("White", "FFFFFF", 0.2, glow=0.4)
    whisker = material("Whisker", "F4F1EA", 0.4)
    silver = material("Silver", "D9E2EC", 0.25, metallic=0.6)

    # 体と太い首
    sphere(col, "Body", (0, 0, 1.05), (0.75, 0.62, 0.95), fur)
    sphere(col, "Neck", (0, 0.04, 1.7), (0.61, 0.53, 0.55), fur)
    sphere(col, "Belly", (0, -0.3, 1.0), (0.56, 0.38, 0.72), fur)

    # 横に広い頭と顔
    face_shape(col, "Head", (0, -0.02, 2.32), (1.0, 0.82, 0.75), head)
    face_shape(col, "Face", (0, -0.28, 2.18), (0.78, 0.6, 0.56), cream)
    # 左右にぷっくりした口まわり
    muzzles = [(face_surface(s * 0.17, 2.06)[0], (0.25, 0.17, 0.19)) for s in (-1, 1)]
    for loc, size in muzzles:
        face_shape(col, "Muzzle", tuple(loc), size, cream)

    for s in (-1, 1):
        # ほとんど目立たない小さな耳
        sphere(col, "Ear", (s * 0.93, -0.08, 2.52), (0.11, 0.08, 0.1), head)
        sphere(col, "EarInner", (s * 0.95, -0.15, 2.52), (0.045, 0.025, 0.04), paw)
        # 離れぎみの小さな目
        on_face(col, "Eye", s * 0.4, 2.35, (0.08, 0.05, 0.085), dark, 0.022)
        on_face(col, "Shine", s * 0.4 - 0.025, 2.378, (0.027, 0.013, 0.029), white, 0.068)
        on_face(col, "ShineSmall", s * 0.4 + 0.027, 2.322, (0.012, 0.007, 0.012), white, 0.066)
        # 控えめなほっぺ
        on_face(col, "Cheek", s * 0.6, 2.14, (0.1, 0.02, 0.055), pink, 0.01)

    nose(col, dark)
    mouth = ((-0.11, 1.935), (-0.055, 1.89), (0, 1.955), (0.055, 1.89), (0.11, 1.935))
    tube(col, "Mouth", [face_surface(x, z, 0.014)[0] for x, z in mouth], 0.012, dark)
    tube(col, "Mouth", [face_surface(0, z, 0.02)[0] for z in (2.09, 2.02, 1.955)], 0.01, dark)
    whiskers(col, whisker)

    # 大事に抱えたディスク
    center = (0, -0.8, 1.13)
    disc(col, "Disc", center, 0.17, 0.6, disc_material())
    disc(col, "DiscHub", center, 0.08, 0.172, silver)

    for s in (-1, 1):
        # 腕とミトンのような手
        hand = (s * 0.55, -0.84, 1.08)
        tube(col, "Arm", [(s * 0.56, -0.12, 1.5), (s * 0.78, -0.45, 1.22), hand], 0.16, fur)
        sphere(col, "Hand", hand, (0.19, 0.14, 0.18), paw)
        # 大きな後ろ足
        sphere(col, "Foot", (s * 0.42, -0.4, 0.14), (0.3, 0.48, 0.13), paw)

    # 太くて平たいしっぽ
    sphere(col, "Tail", (0.95, 0.15, 0.16), (0.8, 0.4, 0.13), paw, (0, 0, math.radians(-22)))


# 部位ごとの毛: (束の数, 長さ, 太さ, 色)   色 "mix" は高さで濃淡をつける
FUR_PARTS = {
    "Head": (3600, 0.075, 0.009, "mix"),
    "Face": (1800, 0.035, 0.007, "cream"),
    "Muzzle": (250, 0.02, 0.005, "cream"),
    "Neck": (1500, 0.065, 0.01, "mix"),
    "Body": (2800, 0.09, 0.012, "mix"),
    "Belly": (600, 0.08, 0.01, "mix"),
    "Arm": (450, 0.08, 0.01, "mix"),
    "Hand": (130, 0.028, 0.007, "paw"),
    "Foot": (220, 0.035, 0.008, "paw"),
    "Tail": (900, 0.07, 0.01, "paw"),
    "Ear": (80, 0.03, 0.007, "mix"),
}
STRANDS = 5  # 1つの束の毛の本数
# 目・鼻・口・ほっぺが隠れないようにする場所 (x, z, 半径)
BARE_SPOTS = ((-0.4, 2.35, 0.09), (0.4, 2.35, 0.09), (0.0, 2.21, 0.15),
              (-0.6, 2.14, 0.065), (0.6, 2.14, 0.065),
              (0.0, 2.04, 0.045), (0.0, 1.975, 0.045),
              (-0.09, 1.92, 0.05), (-0.035, 1.91, 0.05), (0.035, 1.91, 0.05), (0.09, 1.92, 0.05))


def is_bare(p):
    return p.y < -0.3 and any((p.x - x) ** 2 + (p.z - z) ** 2 < r * r for x, z, r in BARE_SPOTS)


def add_fur(col):
    """体の表面に、束になった毛を植える"""
    random.seed(3)
    mats = [material("Shade%d" % i, color, 0.85) for i, color in enumerate(SHADES)]
    mats += [material("CreamFur", CREAM_COLOR, 0.85), material("PawFur", PAW_COLOR, 0.85)]
    bpy.context.view_layer.update()
    depsgraph = bpy.context.evaluated_depsgraph_get()

    for obj in list(col.objects):
        part = obj.name.split(".")[0]
        if part not in FUR_PARTS:
            continue
        count, length, width, color = FUR_PARTS[part]
        evaluated = obj.evaluated_get(depsgraph)
        mesh = evaluated.to_mesh()
        mesh.calc_loop_triangles()
        coords = [evaluated.matrix_world @ v.co for v in mesh.vertices]
        tris = [[coords[i] for i in t.vertices] for t in mesh.loop_triangles]
        evaluated.to_mesh_clear()
        areas = [(b - a).cross(c - a).length for a, b, c in tris]

        verts, faces, indices = [], [], []
        for a, b, c in random.choices(tris, weights=areas, k=int(count * FUR_AMOUNT)):
            u, v = random.random(), random.random()
            if u + v > 1:
                u, v = 1 - u, 1 - v
            center = a + (b - a) * u + (c - a) * v
            if is_bare(center):
                continue
            normal = (b - a).cross(c - a).normalized()
            jitter = Vector([random.uniform(-0.25, 0.25) for _ in range(3)])
            direction = (normal * 0.6 + Vector((0, 0, -0.7)) + jitter).normalized()
            if direction.dot(normal) < 0.3:  # 体にもぐらないように起こす
                direction = (direction + normal * 0.6).normalized()
            tip = center + direction * length * random.uniform(0.75, 1.3)

            if color == "cream":
                tone = 4
            elif color == "paw":
                tone = 5
            else:  # 高いところほど白っぽい
                t = (center.z - 0.9) / 1.2 + random.uniform(-0.2, 0.2)
                tone = round(min(1.0, max(0.0, t)) * 3)

            side = normal.orthogonal().normalized()
            other = normal.cross(side)
            for k in range(STRANDS):
                angle = 2 * math.pi * k / STRANDS
                spread = side * math.cos(angle) + other * math.sin(angle)
                root = center + spread * width * 1.6
                n = len(verts)
                verts += [root + side * width * 0.7,
                          root - side * width * 0.35 + other * width * 0.6,
                          root - side * width * 0.35 - other * width * 0.6,
                          tip + spread * width * 0.5]  # 先を寄せて束にする
                faces += [(n, n + 1, n + 3), (n + 1, n + 2, n + 3), (n + 2, n, n + 3)]
                indices += [tone] * 3

        fur_mesh = bpy.data.meshes.new(part + "Fur")
        fur_mesh.from_pydata(verts, [], faces)
        for mat in mats:
            fur_mesh.materials.append(mat)
        fur_mesh.polygons.foreach_set("material_index", indices)
        link(col, part + "Fur", fur_mesh)


def resize_head(col):
    """首の位置を中心に、頭の部品をまとめて拡大縮小する"""
    pivot = Vector((0.0, 0.0, 1.75))
    for obj in col.objects:
        if obj.name.split(".")[0] in HEAD_PARTS:
            obj.location = pivot + (obj.location - pivot) * HEAD_SCALE
            obj.scale = obj.scale * HEAD_SCALE
            obj.location.x *= HEAD_WIDTH
            obj.scale.x *= HEAD_WIDTH


def setup_stage(col):
    scene = bpy.context.scene

    cam = bpy.data.cameras.new("MascotCamera")
    cam.lens = 75
    cam_obj = link(col, "MascotCamera", cam)
    cam_obj.location = (-1.8, -11, 2.7)
    cam_obj.rotation_euler = (Vector((0, 0, 1.6)) - cam_obj.location).to_track_quat("-Z", "Y").to_euler()
    scene.camera = cam_obj

    for name, energy, rot in (("KeyLight", 2.2, (48, 0, -35)),
                              ("FillLight", 0.7, (68, 0, 45)),
                              ("RimLight", 2.0, (50, 0, 160))):
        light = bpy.data.lights.new(name, "SUN")
        light.energy, light.angle = energy, math.radians(30)
        link(col, name, light).rotation_euler = [math.radians(v) for v in rot]

    world = scene.world or bpy.data.worlds.new("MascotWorld")
    scene.world = world
    if world.node_tree is None:
        world.use_nodes = True
    bg = next((n for n in world.node_tree.nodes if n.type == "BACKGROUND"), None)
    if bg:
        bg.inputs["Color"].default_value = (0.75, 0.82, 0.95, 1.0)
        bg.inputs["Strength"].default_value = 0.6

    scene.render.resolution_x = scene.render.resolution_y = 1200
    scene.render.film_transparent = True  # 背景を透明に (README に貼りやすい)
    scene.view_settings.view_transform = "Standard"


def main():
    if bpy.app.background:
        bpy.ops.wm.read_factory_settings(use_empty=True)
    FACE_SHAPES.clear()
    col = reset_collection()
    build(col)
    add_fur(col)
    resize_head(col)
    setup_stage(col)

    if "--render" in sys.argv:
        scene = bpy.context.scene
        if bpy.app.background:  # GPU が無い環境でも動くように
            scene.render.engine = "CYCLES"
            scene.cycles.samples = 64
        scene.render.image_settings.file_format = "PNG"
        scene.render.image_settings.color_mode = "RGBA"
        scene.render.filepath = os.path.abspath("rurifs_mascot.png")
        bpy.ops.render.render(write_still=True)
    print("rurifs mascot created")


if __name__ == "__main__":  # 動画スクリプトから読み込むときは実行しない
    main()

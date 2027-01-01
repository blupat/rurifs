"""るりの30秒紹介動画 (Blender 5.2 向け)
rurifs_mascot.py を同じフォルダに置くか、blend ファイル内に一緒に読み込んで使います。

確認用の静止画:  blender -b -P rurifs_movie.py -- --preview
動画を書き出し:  blender -b -P rurifs_movie.py -- --render
GUI:            実行して、スペースキーで再生 / Ctrl+F12 で書き出し
"""
import math
import os
import random
import sys

import bmesh
import bpy
from mathutils import Matrix, Vector

FPS = 30
SECONDS = 30
TITLE = "rurifs"
TAGLINE = "Keeping the art of disc writing alive."
TAGLINE_FONT = ""  # 好きなフォントを使うときは .ttf / .otf の場所を書く
SCRIPT_FONTS = (   # 上から順に探す
    "/usr/share/fonts/opentype/urw-base35/Z003-MediumItalic.otf",  # Linux
    "C:/Windows/Fonts/segoesc.ttf",                                # Windows
    "/System/Library/Fonts/Supplemental/SnellRoundhand.ttc",       # macOS
)

HERE = os.path.dirname(os.path.abspath(__file__))
if not os.path.isdir(HERE):  # blend ファイルに埋め込んで実行した場合
    HERE = bpy.path.abspath("//") or os.getcwd()


def load_mascot():
    path = os.path.join(HERE, "rurifs_mascot.py")
    text = bpy.data.texts.get("rurifs_mascot.py")
    if text:  # blend ファイル内のスクリプトを優先
        source = text.as_string()
    else:
        with open(path, encoding="utf-8") as f:
            source = f.read()
    ns = {"__name__": "ruri_mascot", "__file__": path}
    exec(compile(source, path, "exec"), ns)
    return ns


def track(t, keys):
    """時刻 t の値を、キーの間をなめらかに補間して返す"""
    if t <= keys[0][0]:
        return keys[0][1]
    for (t0, v0), (t1, v1) in zip(keys, keys[1:]):
        if t <= t1:
            k = (t - t0) / (t1 - t0)
            k = k * k * (3 - 2 * k)
            if isinstance(v0, tuple):
                return tuple(a + (b - a) * k for a, b in zip(v0, v1))
            return v0 + (v1 - v0) * k
    return keys[-1][1]


def empty(col, name, location, parent=None):
    obj = bpy.data.objects.new(name, None)
    col.objects.link(obj)
    obj.location = location
    obj.parent = parent
    return obj


def make_rig(ns, col):
    """体全体・頭・ディスクを、別々に動かせるようにまとめる"""
    parts = [o for o in col.objects if o.type not in {"CAMERA", "LIGHT"}]
    pivot = Vector((0.0, 0.0, 1.75))
    disc_center = Vector((0.0, -0.8, 1.13))
    root = empty(col, "RuriRoot", (0, 0, 0))
    head = empty(col, "HeadCtl", pivot, root)
    disc = empty(col, "DiscCtl", disc_center, root)
    for obj in parts:
        name = obj.name.split(".")[0]
        if name in ns["HEAD_PARTS"]:
            obj.parent, obj.matrix_parent_inverse = head, Matrix.Translation(-pivot)
        elif name in {"Disc", "DiscHub"}:
            obj.parent, obj.matrix_parent_inverse = disc, Matrix.Translation(-disc_center)
        else:
            obj.parent = root
    eyes = [(o, o.scale.copy(), o.name.split(".")[0])
            for o in parts if o.name.split(".")[0] in {"Eye", "Shine", "ShineSmall"}]
    return root, head, disc, eyes


def make_hands(col):
    """手と腕が、ディスクと一緒に上下できるようにする (肩の付け根は動かさない)"""
    weight = lambda co: min(1.0, max(0.0, (-co.y - 0.12) / 0.72))  # 肩 0 → 手 1
    keys, hands = [], []
    for obj in list(col.objects):
        name = obj.name.split(".")[0]
        if name in {"Hand", "HandFur"}:
            hands.append((obj, obj.location.copy()))
        elif name in {"Arm", "ArmFur"}:
            obj.shape_key_add(name="Basis", from_mix=False)
            down = obj.shape_key_add(name="Down", from_mix=False)
            for point in down.data:
                w = weight(point.co)
                point.co.z -= w
                if hasattr(point, "handle_left"):  # 腕の曲線
                    point.handle_left.z -= weight(point.handle_left)
                    point.handle_right.z -= weight(point.handle_right)
            keys.append(down)
    return keys, hands


def flat_mesh(col, name, verts, faces, mat):
    mesh = bpy.data.meshes.new(name)
    mesh.from_pydata(verts, [], faces)
    mesh.materials.append(mat)
    obj = bpy.data.objects.new(name, mesh)
    col.objects.link(obj)
    return obj


def make_sea(ns, col):
    water = ns["material"]("Sea", "3FA9C9", 0.18)
    nodes, links = water.node_tree.nodes, water.node_tree.links
    bsdf = next(n for n in nodes if n.type == "BSDF_PRINCIPLED")
    coord = nodes.new("ShaderNodeTexCoord")
    mapping = nodes.new("ShaderNodeMapping")
    noise = nodes.new("ShaderNodeTexNoise")
    noise.inputs["Scale"].default_value = 1.3
    bump = nodes.new("ShaderNodeBump")
    bump.inputs["Strength"].default_value = 0.35
    bump.inputs["Distance"].default_value = 0.5
    links.new(coord.outputs["Object"], mapping.inputs["Vector"])
    links.new(mapping.outputs["Vector"], noise.inputs["Vector"])
    links.new(noise.outputs["Fac"], bump.inputs["Height"])
    links.new(bump.outputs["Normal"], bsdf.inputs["Normal"])
    flat_mesh(col, "SeaPlane", [(-200, -200, 0), (200, -200, 0), (200, 200, 0), (-200, 200, 0)],
              [(0, 1, 2, 3)], water)

    # 波を流す
    for frame, offset in ((1, (0, 0, 0)), (FPS * SECONDS, (6, 4, 2))):
        mapping.inputs["Location"].default_value = offset
        mapping.inputs["Location"].keyframe_insert("default_value", frame=frame)

    # 空 (下が白っぽい水色、上が青)
    world = bpy.context.scene.world
    nodes, links = world.node_tree.nodes, world.node_tree.links
    bg = next(n for n in nodes if n.type == "BACKGROUND")
    coord = nodes.new("ShaderNodeTexCoord")
    xyz = nodes.new("ShaderNodeSeparateXYZ")
    ramp = nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].position = 0.0
    ramp.color_ramp.elements[0].color = (0.75, 0.88, 0.95, 1)
    ramp.color_ramp.elements[1].position = 0.45
    ramp.color_ramp.elements[1].color = (0.18, 0.42, 0.8, 1)
    links.new(coord.outputs["Generated"], xyz.inputs["Vector"])
    links.new(xyz.outputs["Z"], ramp.inputs["Fac"])
    links.new(ramp.outputs["Color"], bg.inputs["Color"])


def make_ripples(ns, col):
    foam = ns["material"]("Foam", "EAF8FF", 0.4, glow=0.2)
    rings = []
    for i in range(3):
        points = [(math.cos(a * math.pi / 12), math.sin(a * math.pi / 12), 0.01) for a in range(24)]
        ring = ns["tube"](col, "Ripple", points, 0.012, foam)
        ring.data.splines[0].use_cyclic_u = True
        rings.append(ring)
    return rings


def make_sparkles(ns, col):
    gold = ns["material"]("Sparkle", "FFF3A0", 0.3, glow=2.5)
    sparkles = []
    spots = ((-0.85, 1.35), (0.9, 1.15), (-0.7, 0.3), (0.75, 0.35), (0.15, 1.6))
    for x, z in spots:
        verts = []
        for i in range(8):
            r = 0.16 if i % 2 == 0 else 0.035
            verts.append((r * math.sin(i * math.pi / 4), 0.0, r * math.cos(i * math.pi / 4)))
        star = flat_mesh(col, "SparkleStar", verts, [list(range(8))], gold)
        star.location = (x, -1.15, z)
        sparkles.append(star)
    return sparkles


def make_text(ns, col, body, size, z, mat):
    curve = bpy.data.curves.new(body, "FONT")
    curve.body, curve.size, curve.extrude = body, size, 0.02
    curve.align_x, curve.align_y = "CENTER", "CENTER"
    obj = ns["link"](col, "Title", curve, mat)
    obj.location = (0, 0, z)
    obj.rotation_euler = (math.radians(90), 0, 0)
    return obj


def make_rock(ns, col):
    """上が平らな岩"""
    random.seed(5)
    bm = bmesh.new()
    bmesh.ops.create_icosphere(bm, subdivisions=3, radius=1.0)
    for v in bm.verts:
        if v.co.z > 0.6:
            v.co.z = 0.6  # 座る面を平らに
        else:
            v.co *= random.uniform(0.93, 1.07)
    mesh = bpy.data.meshes.new("Rock")
    bm.to_mesh(mesh)
    bm.free()
    rock = ns["link"](col, "Rock", mesh, ns["material"]("Rock", "6F737A", 0.9))
    rock.scale = (2.1, 1.4, 1.0)
    return rock


def animate(rig, hands, rings, sparkles, titles, cam, rock):
    root, head, disc, eyes = rig
    rad = math.radians
    low, up, lie = (0, 0, -0.45), (0, 0, -0.45), (0, -1.2, 0.02)
    top = (0, 0, 0.22)  # 岩に乗って水の上に出た高さ

    for frame in range(1, FPS * SECONDS + 1):
        t = (frame - 1) / FPS
        key = lambda obj, path: obj.keyframe_insert(path, frame=frame)

        # 体: 立ち泳ぎ → 仰向け → 起き上がって一回転
        bob = 0.05 * math.sin(2 * math.pi * t / 2.4)
        base = track(t, [(14, low), (16, lie), (21, lie), (23, up), (23.3, up), (27, top)])
        rise = track(t, [(23.3, 0.0), (27, 1.0)])
        bob *= 1 - rise  # 岩に乗ったら揺れを止める
        root.location = (base[0], base[1], base[2] + bob)
        root.rotation_euler = (
            rad(track(t, [(14, 0), (16, -75), (21, -75), (23, 0)])),
            rad(track(t, [(16, 0), (17, 6), (19, -6), (21, 0)])),
            rad(track(t, [(23, 0), (27, 360)])))

        # 頭: おじぎ → 首かしげ → 仰向けでこちらを見る
        nod = track(t, [(1.0, 0), (1.8, 22), (2.8, 0), (14, 0), (16, 20), (21, 20), (23, 0)])
        roll = track(t, [(3.0, 0), (4.0, 17), (5.0, 17), (6.0, -14), (7.0, 0),
                         (17, 0), (18.5, 12), (20, -12), (21, 0), (27.5, 0), (28.5, 12)])
        head.rotation_euler = (rad(nod), rad(roll), 0)

        # ディスク: くるくる回る
        turns = track(t, [(7.5, 0.0), (13.5, 4.0), (16, 4.0), (21, 5.0)])
        disc.rotation_euler = (0, turns * 2 * math.pi, 0)
        # 仰向けとお辞儀の間はディスクを下げる (数字を大きくするともっと下がる)
        lying = track(t, [(14, 0.0), (15.5, 1.0), (21, 1.0), (23, 0.0)])
        bow = track(t, [(1.0, 0.0), (1.8, 1.0), (2.8, 0.0)])
        drop = 0.2 * lying + 0.2 * bow  # ディスクと手を下げる量
        disc.location = (0, -0.8, 1.13 - drop)
        arm_keys, hand_parts = hands
        for down in arm_keys:
            down.value = drop
            down.keyframe_insert("value", frame=frame)
        for obj, start in hand_parts:
            obj.location = (start.x, start.y, start.z - drop)
            key(obj, "location")
        key(disc, "location")
        for obj in (root, head, disc):
            key(obj, "rotation_euler")
        key(root, "location")

        # 岩 (23秒までは深い所に隠しておく)
        rock.location = (0, 0, root.location.z - 0.6 if t >= 23 else -3.0)
        key(rock, "location")

        # まばたき
        closed = any(abs(t - b) < 0.09 for b in (2.0, 5.2, 9.5, 13.0, 18.0, 20.3, 28.0, 29.2))
        for obj, scale, name in eyes:
            if not closed:
                obj.scale = scale
            elif name == "Eye":
                obj.scale = (scale[0], scale[1], scale[2] * 0.15)
            else:
                obj.scale = (0, 0, 0)
            key(obj, "scale")

        # 波紋
        for i, ring in enumerate(rings):
            phase = (t / 2.7 + i / 3) % 1.0
            size = (1.0 + 1.5 * phase) * (1 + 0.9 * rise)  # 波紋は岩の外側へ
            ring.scale = (size, size, 1.0 - phase)
            ring.location = (0, 0, 0)
            key(ring, "scale")

        # キラキラ
        power = track(t, [(8.0, 0.0), (8.8, 1.0), (13.0, 1.0), (13.8, 0.0)])
        for i, star in enumerate(sparkles):
            s = power * max(0.0, math.sin(2 * math.pi * (t * 0.9 + i * 0.23)))
            star.scale = (s, s, s)
            key(star, "scale")

        # タイトル
        for obj in titles:
            s = track(t, [(27.0, 0.0), (28.0, 1.0)])
            obj.scale = (s, s, s)
            key(obj, "scale")

        # カメラ
        position = Vector(track(t, [
            (6.5, (0, -8.5, 2.2)), (8.0, (1.4, -6.5, 1.9)), (13.5, (-1.0, -6.5, 1.9)),
            (16, (-6.0, -6.5, 5.0)), (21, (-4.0, -7.5, 4.5)), (23, (0, -10, 2.8)),
            (27, (0, -10, 2.8)), (28, (0, -11, 2.8))]))
        target = Vector(track(t, [
            (6.5, (0, 0, 1.3)), (8.0, (0, -0.4, 1.0)), (13.5, (0, -0.4, 1.0)),
            (16, (0, 0, 0.3)), (21, (0, 0, 0.3)), (23, (0, 0, 1.2)),
            (27, (0, 0, 1.6)), (28, (0, 0, 1.9))]))
        cam.location = position
        cam.rotation_euler = (target - position).to_track_quat("-Z", "Y").to_euler()
        key(cam, "location")
        key(cam, "rotation_euler")


def apply_script_font(obj):
    """筆記体風のフォントにする。見つからなければ斜体にする"""
    for path in (TAGLINE_FONT, *SCRIPT_FONTS):
        if path and os.path.isfile(path):
            obj.data.font = bpy.data.fonts.load(path, check_existing=True)
            print("tagline font:", path)
            return
    obj.data.shear = 0.3
    print("script font not found; using slanted default font")


def build_scene():
    ns = load_mascot()
    ns["FACE_SHAPES"].clear()
    col = ns["reset_collection"]()
    ns["build"](col)
    ns["add_fur"](col)
    ns["resize_head"](col)
    ns["setup_stage"](col)
    rig = make_rig(ns, col)
    hands = make_hands(col)
    make_sea(ns, col)
    rings = make_ripples(ns, col)
    sparkles = make_sparkles(ns, col)
    white = ns["material"]("TitleWhite", "FFFFFF", 0.4, glow=0.6)
    ruri = ns["material"]("TitleRuri", "1E50A2", 0.5)   # 瑠璃色
    navy = ns["material"]("TitleNavy", "0E2F5A", 0.5)
    titles = [make_text(ns, col, TITLE, 0.82, 3.68, ruri),
              make_text(ns, col, TAGLINE, 0.29, 3.18, navy)]
    apply_script_font(titles[1])
    # タイトルの白いふち取り (空の色に埋もれないように、少し後ろに重ねる)
    rim = make_text(ns, col, TITLE, 0.82, 3.68, white)
    rim.data.offset = 0.018  # ふちの太さ
    rim.location.y = 0.05
    titles.append(rim)

    cam = bpy.data.objects["MascotCamera"] if "MascotCamera" in col.objects else bpy.context.scene.camera
    cam.data.lens = 50

    scene = bpy.context.scene
    scene.frame_start, scene.frame_end = 1, FPS * SECONDS
    scene.render.fps = FPS
    scene.render.resolution_x, scene.render.resolution_y = 1920, 1080
    scene.render.film_transparent = False
    animate(rig, hands, rings, sparkles, titles, cam, make_rock(ns, col))
    scene.frame_set(1)


def set_output(video):
    scene = bpy.context.scene
    settings = scene.render.image_settings
    if hasattr(settings, "media_type"):
        settings.media_type = "VIDEO" if video else "IMAGE"
    if video:
        settings.file_format = "FFMPEG"
        scene.render.ffmpeg.format = "MPEG4"
        scene.render.ffmpeg.codec = "H264"
        scene.render.ffmpeg.constant_rate_factor = "HIGH"
        scene.render.filepath = os.path.join(HERE, "rurifs_ruri.mp4")
    else:
        settings.file_format = "PNG"


def main():
    if bpy.app.background:
        bpy.ops.wm.read_factory_settings(use_empty=True)
    build_scene()
    scene = bpy.context.scene

    if "--preview" in sys.argv:
        set_output(video=False)
        for second in (2, 11, 18, 25, 29):
            scene.frame_set(second * FPS)
            scene.render.filepath = os.path.join(HERE, "preview_%02ds.png" % second)
            bpy.ops.render.render(write_still=True)
    else:
        set_output(video=True)
        if "--render" in sys.argv:
            bpy.ops.render.render(animation=True)
    print("ruri movie ready")


main()

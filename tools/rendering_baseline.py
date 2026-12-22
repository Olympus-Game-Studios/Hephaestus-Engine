#!/usr/bin/env python3
"""Rendering baseline workloads and capture driver (Universal Rendering R0 / A1).

generate  Write a benchmark project with controlled scenes and fixed camera waypoints.
prepare   Import the YBot character and its walk clip into that project through a running editor (MCP),
          then regenerate the animated scene with skinned characters.
run       Drive a running editor or Development runtime over MCP: open each scene, hold each camera waypoint,
          collect renderer.profile summaries and captures, and write one JSON result file.

Only the Python standard library is used. See docs/universal-rendering/RENDERING_BASELINE_R0.md.
"""
import argparse
import json
import math
import random
import shutil
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
PROTOCOL = "2026-07-28"

# Camera waypoints in the editor viewport convention used by viewport.set_camera (yaw 0 looks along +X, -90 along -Z).
# Each Bench_* first view sits 1.5 m in front of the scene camera so its editor gizmo stays out of frame.
LOAD_LADDER = (100, 400, 1000, 5000, 10000, 25000, 50000)
# Scene lifecycle (S1): mixed workloads at the same sizes, and scenes whose every renderer uses its own mesh file.
MIXED_LADDER = LOAD_LADDER
UNIQUE_LADDER = (10, 100, 1000)

CAMERAS = {
    "Bench_Empty": [{"position": [0, 3, 8.5], "yawDeg": -90, "pitchDeg": -10, "fovDeg": 60}],
    "Bench_Static": [
        {"position": [0, 12, 28.5], "yawDeg": -90, "pitchDeg": -20, "fovDeg": 60},
        {"position": [25, 6, 0], "yawDeg": 180, "pitchDeg": -10, "fovDeg": 60},
    ],
    "Bench_Geometry": [
        {"position": [0, 40, 108.5], "yawDeg": -90, "pitchDeg": -20, "fovDeg": 60},
        {"position": [0, 3, 0], "yawDeg": -135, "pitchDeg": 0, "fovDeg": 60},
    ],
    "Bench_Lighting": [
        {"position": [0, 10, 24.5], "yawDeg": -90, "pitchDeg": -20, "fovDeg": 60},
        {"position": [-20, 4, -20], "yawDeg": 45, "pitchDeg": -5, "fovDeg": 60},
    ],
    "Bench_Animated": [{"position": [0, 6, 20.5], "yawDeg": -90, "pitchDeg": -12, "fovDeg": 60}],
    "MultiMaterialRuntimeTest": [{"position": [0, 3, 8], "yawDeg": -90, "pitchDeg": -11, "fovDeg": 60}],
    "EnvironmentReflectionTest": [{"position": [0, 2, 6], "yawDeg": -90, "pitchDeg": -8, "fovDeg": 60}],
}

# Visibility (S2): the load-ladder grid with waypoints that show all, about half, about a tenth and none of it,
# plus a large outdoor area and an indoor building. Visible fractions depend on the viewport aspect;
# renderer.profile reports the measured counts.
VISIBILITY_LADDER = (400, 1000, 5000, 10000, 25000, 50000)
MATERIAL_LADDER = (2000, 5000)
OUTDOOR_SIZES = (10000, 50000)
INDOOR_SIZES = (5000, 25000)


def grid_side(count, spacing=2.0):
    return (math.ceil(math.sqrt(count)) - 1) * spacing


def visibility_cameras(count):
    side = grid_side(count)
    top = max(side * 0.95, 4.0)
    return [
        {"name": "all", "position": [0, top, 0.01], "yawDeg": -90, "pitchDeg": -89, "fovDeg": 60},
        {"name": "half", "position": [0, top, side / 2], "yawDeg": -90, "pitchDeg": -89, "fovDeg": 60},
        {"name": "tenth", "position": [0, max(side * 0.2085, 2.0), 0.01], "yawDeg": -90, "pitchDeg": -89,
         "fovDeg": 60},
        {"name": "none", "position": [0, 30, 0], "yawDeg": -90, "pitchDeg": 60, "fovDeg": 60},
    ]


def outdoor_side(count):
    return math.sqrt(count) * 6.0


def outdoor_cameras(count):
    half = outdoor_side(count) / 2
    return [
        {"name": "eye", "position": [0, 1.8, 0], "yawDeg": -90, "pitchDeg": -2, "fovDeg": 60},
        {"name": "edge", "position": [half + 5, 6, half + 5], "yawDeg": -135, "pitchDeg": -8, "fovDeg": 60},
        {"name": "overview", "position": [0, half * 1.9, 0.01], "yawDeg": -90, "pitchDeg": -89, "fovDeg": 60},
    ]


INDOOR_ROOM = 8.0


def indoor_rooms(count):
    return max(2, int(math.ceil(math.sqrt(count / 25))))


def indoor_cameras(count):
    half = indoor_rooms(count) * INDOOR_ROOM / 2
    return [
        {"name": "room", "position": [-half + INDOOR_ROOM / 2, 1.7, -half + INDOOR_ROOM / 2], "yawDeg": 0,
         "pitchDeg": 0, "fovDeg": 60},
        {"name": "corner", "position": [-half + 1, 2.5, -half + 1], "yawDeg": 45, "pitchDeg": -3, "fovDeg": 60},
        {"name": "overview", "position": [0, half * 2.2, 0.01], "yawDeg": -90, "pitchDeg": -89, "fovDeg": 60},
    ]


for _count in VISIBILITY_LADDER:
    CAMERAS[f"Bench_Vis_{_count}"] = visibility_cameras(_count)
CAMERAS["Bench_VisNoShadow_25000"] = visibility_cameras(25000)
CAMERAS["Bench_SharedMaterials_25000"] = visibility_cameras(25000)
CAMERAS["Bench_MaterialAssets_5000"] = visibility_cameras(5000)
for _count in OUTDOOR_SIZES:
    CAMERAS[f"Bench_Outdoor_{_count}"] = outdoor_cameras(_count)
for _count in INDOOR_SIZES:
    CAMERAS[f"Bench_Indoor_{_count}"] = indoor_cameras(_count)
# Shadow culling (S4): many shadowed local lights over a large grid, and tall casters outside the view whose
# shadows fall into it (with alpha-cutout cards casting masked shadows).
CAMERAS["Bench_ShadowLights_10000"] = [
    {"name": "overview", "position": [0, 60, 0.01], "yawDeg": -90, "pitchDeg": -89, "fovDeg": 60},
    {"name": "street", "position": [-30, 2.0, 30], "yawDeg": -45, "pitchDeg": -6, "fovDeg": 60},
]
CAMERAS["Bench_ShadowTowers"] = [
    {"name": "courtyard", "position": [0, 6, 14], "yawDeg": -90, "pitchDeg": -35, "fovDeg": 60},
    {"name": "ground", "position": [0, 1.7, 0], "yawDeg": 30, "pitchDeg": -12, "fovDeg": 60},
]
# Transparency: the camera stands inside the grid so panes behind and beside it are culled.
CAMERAS["Bench_Transparent"] = [
    {"name": "inside", "position": [0, 2.5, 6], "yawDeg": -90, "pitchDeg": -10, "fovDeg": 60},
    {"name": "edge", "position": [22, 4, 22], "yawDeg": -135, "pitchDeg": -12, "fovDeg": 60},
]


def transform(position, rotation=(0.0, 0.0, 0.0), scale=(1.0, 1.0, 1.0)):
    return {"position": list(position), "rotation": list(rotation), "scale": list(scale)}


def mesh(source):
    return {"visible": True, "hideInGame": False, "meshSource": source, "meshImported": False,
            "backfaceCulling": True}


def material(albedo, metallic=0.0, roughness=0.5, emissive=(0, 0, 0), strength=1.0):
    return {"albedo": list(albedo), "metallic": metallic, "roughness": roughness, "ao": 1.0,
            "emissive": list(emissive), "emissiveStrength": strength}


class SceneBuilder:
    def __init__(self, name):
        self.name = name
        self.entities = []

    def add(self, name, components):
        self.entities.append({"id": len(self.entities) + 1, "name": name, "parent": None, "components": components})

    def sun(self, shadows=True):
        self.add("Sun", {"Transform": transform((0, 20, 0), (-0.9, 0.6, 0)),
                         "Light": {"type": "Directional", "color": [1.0, 0.97, 0.9], "intensity": 2.0,
                                   "direction": [-0.4, -0.8, -0.45], "shadow": {"castShadows": shadows}}})

    def camera(self, position, pitch=-0.25):
        self.add("MainCamera", {"Transform": transform(position, (pitch, 0, 0)),
                                "Camera": {"fov": 60.0, "nearPlane": 0.1, "farPlane": 1000.0,
                                           "projection": "Perspective", "isActive": True}})

    def floor(self, size):
        self.add("Floor", {"Transform": transform((0, -0.5, 0), scale=(size, 1, size)),
                           "MeshRenderer": mesh("builtin://cube"), "Material": material((0.45, 0.45, 0.45), 0, 0.8)})

    def write(self, path):
        scene = {"scene": {"name": self.name, "version": "1.0"},
                 "environment": {"skybox": "", "ambientColor": [0.12, 0.13, 0.16], "ambientIntensity": 0.4},
                 "blueprintInstances": [], "entities": self.entities}
        path.write_text(json.dumps(scene, indent=1), encoding="utf-8")


def grid(count, spacing):
    side = int(math.ceil(math.sqrt(count)))
    offset = (side - 1) * spacing / 2
    for i in range(count):
        yield i, (i % side) * spacing - offset, (i // side) * spacing - offset


def palette(i):
    return ((i * 37 % 100) / 100 * 0.7 + 0.2, (i * 59 % 100) / 100 * 0.7 + 0.2, (i * 83 % 100) / 100 * 0.7 + 0.2)


def generate(project, character=None, character_clip="Walk"):
    scenes = project / "assets" / "scenes"
    scenes.mkdir(parents=True, exist_ok=True)
    (project / "assets" / "scripts").mkdir(parents=True, exist_ok=True)
    if not (project / "project.heproject").exists():
        (project / "project.heproject").write_text(json.dumps({
            "formatVersion": 1, "name": "RenderingBaseline", "description": "Rendering R0 baseline workloads",
            "engineVersion": "1.0.0", "created": 0, "lastModified": 0, "isFavorite": False, "screenshot": "",
            "tags": ["benchmark"]}, indent=2), encoding="utf-8")
    shutil.copy2(REPO / "assets" / "tests" / "Spinner.lua", project / "assets" / "scripts" / "Spinner.lua")
    hdris = project / "assets" / "textures" / "hdris"
    hdris.mkdir(parents=True, exist_ok=True)
    shutil.copy2(REPO / "assets" / "textures" / "hdris" / "studio_garden_1k.hdr", hdris / "studio_garden_1k.hdr")
    for name in ("MultiMaterialRuntimeTest", "EnvironmentReflectionTest"):
        shutil.copy2(REPO / "assets" / "scenes" / f"{name}.hpscene", scenes / f"{name}.hpscene")

    empty = SceneBuilder("Bench_Empty")
    empty.sun()
    empty.camera((0, 3, 10))
    empty.write(scenes / "Bench_Empty.hpscene")

    static = SceneBuilder("Bench_Static")
    static.sun()
    static.camera((0, 12, 30))
    static.floor(60)
    for i, x, z in grid(400, 2.5):
        shape = "builtin://sphere" if i % 2 else "builtin://cube"
        static.add(f"Static_{i}", {"Transform": transform((x, 0.5, z)), "MeshRenderer": mesh(shape),
                                   "Material": material(palette(i), (i % 4) / 3, 0.2 + (i % 5) / 6)})
    static.write(scenes / "Bench_Static.hpscene")

    geometry = SceneBuilder("Bench_Geometry")
    geometry.sun()
    geometry.camera((0, 40, 110))
    geometry.floor(220)
    for i, x, z in grid(10000, 2.0):
        geometry.add(f"Sphere_{i}", {"Transform": transform((x, 0.5, z), scale=(0.9, 0.9, 0.9)),
                                     "MeshRenderer": mesh("builtin://sphere"), "Material": material(palette(i))})
    geometry.write(scenes / "Bench_Geometry.hpscene")

    # Load-scaling ladder: same entity shape as Bench_Geometry, sized for scene open/activation timing.
    for count in LOAD_LADDER:
        ladder = SceneBuilder(f"Bench_Load_{count}")
        ladder.sun()
        ladder.camera((0, 40, 110))
        for i, x, z in grid(count, 2.0):
            ladder.add(f"Sphere_{i}", {"Transform": transform((x, 0.5, z), scale=(0.9, 0.9, 0.9)),
                                       "MeshRenderer": mesh("builtin://sphere"), "Material": material(palette(i))})
        ladder.write(scenes / f"Bench_Load_{count}.hpscene")

    # Mixed lifecycle workload per block of 100 entities: 50 static meshes (sphere and cube) with materials,
    # 10 dynamic rigid bodies, 5 Lua spinners, 1 point light, 7 parent-child pairs and a 20-deep chain;
    # one animated character per 1,000 entities (up to 64) when a character asset is given.
    for count in MIXED_LADDER:
        mixed = SceneBuilder(f"Bench_Mixed_{count}")
        mixed.sun()
        mixed.camera((0, 40, 110))
        for i, x, z in grid(count, 2.0):
            k = i % 100
            components = {"Transform": transform((x, 0.5, z), scale=(0.9, 0.9, 0.9)),
                          "MeshRenderer": mesh("builtin://sphere" if i % 2 else "builtin://cube"),
                          "Material": material(palette(i), (i % 4) / 3, 0.2 + (i % 5) / 6)}
            if 50 <= k < 60:
                components["RigidBody"] = {"mass": 1.0, "motion": "Dynamic", "useGravity": True}
                components["PhysicsShape"] = {"type": "Box", "extents": [0.45, 0.45, 0.45]}
            elif 60 <= k < 65:
                components["LuaScript"] = {"scriptPath": "assets/scripts/Spinner.lua", "enabled": True,
                                           "variables": {}}
            elif k == 65:
                components = {"Transform": transform((x, 3.0, z)),
                              "Light": {"type": "Point", "color": list(palette(i)), "intensity": 4.0,
                                        "range": 6.0, "shadow": {"castShadows": False}}}
            mixed.add(f"Mixed_{i}", components)
            if 66 <= k < 80 and k % 2 == 1:
                mixed.entities[-1]["parent"] = mixed.entities[-2]["id"]
            elif k > 80:
                mixed.entities[-1]["parent"] = mixed.entities[-2]["id"]
        if character:
            for i, x, z in grid(min(64, count // 1000), 3.0):
                mixed.add(f"YBot_{i}", {"Transform": transform((x, 0, z + 8)),
                                        "Character": {"characterPath": character, "defaultAnimation": character_clip,
                                                      "playbackSpeed": 1.0, "runController": False}})
        mixed.write(scenes / f"Bench_Mixed_{count}.hpscene")

    # Unique assets: every renderer references its own small OBJ, so registration loads one file per entity.
    unique_dir = project / "assets" / "meshes" / "unique"
    unique_dir.mkdir(parents=True, exist_ok=True)
    for i in range(max(UNIQUE_LADDER)):
        path = unique_dir / f"U_{i}.obj"
        if not path.exists():
            h = 0.5 + (i % 17) / 10
            path.write_text("o U\n" + "".join(f"v {x} {y} {z}\n" for x in (-0.4, 0.4) for y in (0, h)
                                                for z in (-0.4, 0.4))
                            + "f 1 2 4 3\nf 5 7 8 6\nf 1 5 6 2\nf 3 4 8 7\nf 1 3 7 5\nf 2 6 8 4\n", encoding="utf-8")
    for count in UNIQUE_LADDER:
        unique = SceneBuilder(f"Bench_Unique_{count}")
        unique.sun()
        unique.camera((0, 20, 60))
        for i, x, z in grid(count, 2.0):
            source = mesh(f"assets/meshes/unique/U_{i}.obj")
            source["meshImported"] = True
            unique.add(f"Unique_{i}", {"Transform": transform((x, 0, z)), "MeshRenderer": source,
                                       "Material": material(palette(i))})
        unique.write(scenes / f"Bench_Unique_{count}.hpscene")

    # Visibility grid: the load-ladder layout with spheres and cubes; one variant without the sun shadow.
    for count, name, shadows in [(c, f"Bench_Vis_{c}", True) for c in VISIBILITY_LADDER] + \
                                [(25000, "Bench_VisNoShadow_25000", False)]:
        vis = SceneBuilder(name)
        vis.sun(shadows)
        vis.camera((0, 40, 110))
        for i, x, z in grid(count, 2.0):
            vis.add(f"Vis_{i}", {"Transform": transform((x, 0.5, z), (0, i * 0.37, 0), (0.9, 0.9, 0.9)),
                                 "MeshRenderer": mesh("builtin://sphere" if i % 2 else "builtin://cube"),
                                 "Material": material(palette(i), (i % 4) / 3, 0.2 + (i % 5) / 6)})
        vis.write(scenes / f"{name}.hpscene")

    # Transparency: opaque cubes with overlapping translucent panes in front of them (under 1024 main draws, so
    # every draw has its own material slot with culling on or off).
    transparent = SceneBuilder("Bench_Transparent")
    transparent.sun()
    transparent.camera((0, 2.5, 8))
    for i, x, z in grid(400, 2.0):
        transparent.add(f"Opaque_{i}", {"Transform": transform((x, 0.5, z), (0, i * 0.37, 0), (0.9, 0.9, 0.9)),
                                        "MeshRenderer": mesh("builtin://cube"), "Material": material(palette(i))})
        if i % 2 == 0:
            glass = material(palette(i + 3), 0, 0.1)
            glass.update({"opacity": 0.35, "blendMode": "alphaBlend"})
            transparent.add(f"Glass_{i}", {"Transform": transform((x + 0.4, 1.0, z + 0.9), (0, 0.3, 0), (1.6, 1.4, 0.05)),
                                           "MeshRenderer": mesh("builtin://cube"), "Material": glass})
    transparent.write(scenes / "Bench_Transparent.hpscene")

    # Material capacity: every cube has its own albedo, so the distinct-material count exceeds the old 1,024 slots.
    for count in MATERIAL_LADDER:
        unique_mat = SceneBuilder(f"Bench_Materials_{count}")
        unique_mat.sun()
        unique_mat.camera((0, 40, 110))
        for i, x, z in grid(count, 2.0):
            albedo = ((i % 20) / 19 * 0.8 + 0.1, (i // 20 % 20) / 19 * 0.8 + 0.1, (i // 400) / (count // 400) * 0.8 + 0.1)
            unique_mat.add(f"Mat_{i}", {"Transform": transform((x, 0.5, z), scale=(0.9, 0.9, 0.9)),
                                        "MeshRenderer": mesh("builtin://cube"), "Material": material(albedo)})
        unique_mat.write(scenes / f"Bench_Materials_{count}.hpscene")

    # Outdoor: a floor and scattered trees (trunk and canopy) and rotated, nonuniformly scaled rocks.
    for count in OUTDOOR_SIZES:
        rng = random.Random(count)
        side = outdoor_side(count)
        outdoor = SceneBuilder(f"Bench_Outdoor_{count}")
        outdoor.sun()
        outdoor.camera((0, 1.8, 0))
        outdoor.add("Ground", {"Transform": transform((0, -0.5, 0), scale=(side, 1, side)),
                               "MeshRenderer": mesh("builtin://cube"), "Material": material((0.3, 0.42, 0.25), 0, 0.9)})
        i = 0
        while i < count - 1:
            x, z = rng.uniform(-side / 2, side / 2), rng.uniform(-side / 2, side / 2)
            if rng.random() < 0.6 and i + 2 <= count - 1:
                h = rng.uniform(2.0, 6.0)
                outdoor.add(f"Trunk_{i}", {"Transform": transform((x, h / 2, z), scale=(0.3, h, 0.3)),
                                           "MeshRenderer": mesh("builtin://cube"),
                                           "Material": material((0.35, 0.25, 0.15), 0, 0.9)})
                r = rng.uniform(1.2, 2.5)
                outdoor.add(f"Canopy_{i + 1}", {"Transform": transform((x, h + r * 0.6, z), scale=(r * 2, r * 1.6, r * 2)),
                                                "MeshRenderer": mesh("builtin://sphere"),
                                                "Material": material((0.2, 0.45 + rng.random() * 0.2, 0.18), 0, 0.8)})
                i += 2
            else:
                s = (rng.uniform(0.4, 2.5), rng.uniform(0.3, 1.5), rng.uniform(0.4, 2.5))
                outdoor.add(f"Rock_{i}", {"Transform": transform((x, s[1] * 0.3, z),
                                                                 (rng.uniform(-0.4, 0.4), rng.uniform(0, 6.28),
                                                                  rng.uniform(-0.4, 0.4)), s),
                                          "MeshRenderer": mesh("builtin://cube"),
                                          "Material": material((0.5, 0.5, 0.52), 0, 0.85)})
                i += 1
        outdoor.write(scenes / f"Bench_Outdoor_{count}.hpscene")

    # Indoor: a single-storey building of 8 m rooms; each room has a floor, a ceiling, four walls with a doorway
    # (two segments each) and 15 props, 25 objects per room.
    for count in INDOOR_SIZES:
        rng = random.Random(count + 1)
        rooms = indoor_rooms(count)
        room, height, wall = INDOOR_ROOM, 3.0, 0.2
        origin = -rooms * room / 2
        indoor = SceneBuilder(f"Bench_Indoor_{count}")
        indoor.sun()
        indoor.camera((origin + room / 2, 1.7, origin + room / 2))
        gray, light = material((0.6, 0.58, 0.55), 0, 0.8), material((0.85, 0.85, 0.82), 0, 0.9)
        n = 0
        for rx in range(rooms):
            for rz in range(rooms):
                cx, cz = origin + (rx + 0.5) * room, origin + (rz + 0.5) * room
                indoor.add(f"Floor_{n}", {"Transform": transform((cx, -0.1, cz), scale=(room, 0.2, room)),
                                          "MeshRenderer": mesh("builtin://cube"), "Material": gray})
                indoor.add(f"Ceiling_{n}", {"Transform": transform((cx, height + 0.1, cz), scale=(room, 0.2, room)),
                                            "MeshRenderer": mesh("builtin://cube"), "Material": light})
                seg = (room - 1.2) / 2  # 1.2 m doorway in the middle of each wall
                for side_index, (dx, dz, along_x) in enumerate(((0, -1, True), (0, 1, True), (-1, 0, False), (1, 0, False))):
                    for k in (-1, 1):
                        offset = k * (seg / 2 + 0.6)
                        px = cx + dx * room / 2 + (offset if along_x else 0)
                        pz = cz + dz * room / 2 + (0 if along_x else offset)
                        scale = (seg, height, wall) if along_x else (wall, height, seg)
                        indoor.add(f"Wall_{n}_{side_index}_{k}", {"Transform": transform((px, height / 2, pz), scale=scale),
                                                                 "MeshRenderer": mesh("builtin://cube"), "Material": light})
                for p in range(15):
                    px, pz = cx + rng.uniform(-3.2, 3.2), cz + rng.uniform(-3.2, 3.2)
                    s = rng.uniform(0.3, 0.9)
                    indoor.add(f"Prop_{n}_{p}", {"Transform": transform((px, s / 2, pz), (0, rng.uniform(0, 6.28), 0),
                                                                        (s, s * rng.uniform(0.8, 2.0), s)),
                                                 "MeshRenderer": mesh("builtin://sphere" if p % 3 == 0 else "builtin://cube"),
                                                 "Material": material(palette(n * 15 + p))})
                n += 1
        indoor.write(scenes / f"Bench_Indoor_{count}.hpscene")

    generate_shadow_scenes(project)
    generate_material_scenes(project)

    lighting = SceneBuilder("Bench_Lighting")
    lighting.sun()
    lighting.camera((0, 10, 26))
    lighting.floor(60)
    for i, x, z in grid(200, 3.5):
        lighting.add(f"Prop_{i}", {"Transform": transform((x, 1.0, z), scale=(1, 2, 1)),
                                   "MeshRenderer": mesh("builtin://cube"), "Material": material(palette(i), 0, 0.4)})
    # Shader arrays hold 16 point and 16 spot lights; 4 point and 8 spot lights may cast shadows.
    for i, x, z in grid(16, 12.0):
        lighting.add(f"Point_{i}", {"Transform": transform((x, 3.0, z)),
                                    "Light": {"type": "Point", "color": list(palette(i * 3)), "intensity": 8.0,
                                              "range": 14.0, "shadow": {"castShadows": i < 4}}})
    for i, x, z in grid(16, 12.0):
        lighting.add(f"Spot_{i}", {"Transform": transform((x + 6, 6.0, z + 6)),
                                   "Light": {"type": "Spot", "color": list(palette(i * 7)), "intensity": 12.0,
                                             "range": 16.0, "direction": [0, -1, 0],
                                             "spotAngles": {"inner": 20.0, "outer": 32.0},
                                             "shadow": {"castShadows": i < 8}}})
    lighting.write(scenes / "Bench_Lighting.hpscene")

    animated = SceneBuilder("Bench_Animated")
    animated.sun()
    animated.camera((0, 6, 22))
    animated.floor(60)
    for i, x, z in grid(256, 2.2):
        animated.add(f"Spinner_{i}", {"Transform": transform((x, 1.0, z - 8)), "MeshRenderer": mesh("builtin://cube"),
                                      "Material": material(palette(i)),
                                      "LuaScript": {"scriptPath": "assets/scripts/Spinner.lua", "enabled": True,
                                                    "variables": {}}})
    if character:
        for i, x, z in grid(16, 3.0):
            animated.add(f"YBot_{i}", {"Transform": transform((x, 0, z + 8)),
                                       "Character": {"characterPath": character, "defaultAnimation": character_clip,
                                                     "playbackSpeed": 1.0, "runController": False}})
    animated.write(scenes / "Bench_Animated.hpscene")
    (project / "rendering_baseline_cameras.json").write_text(json.dumps(CAMERAS, indent=2), encoding="utf-8")
    print(f"Generated benchmark project at {project}")


def generate_shadow_scenes(project):
    scenes = project / "assets" / "scenes"
    textures = project / "assets" / "textures"
    textures.mkdir(parents=True, exist_ok=True)
    shutil.copy2(REPO / "assets" / "textures" / "sun.png", textures / "cutout.png")  # an icon with transparent holes

    # 10,000 props under a sun, 4 shadowed point lights (six faces each) and 8 shadowed spot lights.
    lights = SceneBuilder("Bench_ShadowLights_10000")
    lights.sun()
    lights.camera((0, 60, 0.01), pitch=-1.55)
    lights.floor(220)
    for i, x, z in grid(10000, 2.0):
        lights.add(f"Prop_{i}", {"Transform": transform((x, 0.6, z), (0, i * 0.37, 0), (0.8, 1.2, 0.8)),
                                 "MeshRenderer": mesh("builtin://sphere" if i % 3 == 0 else "builtin://cube"),
                                 "Material": material(palette(i), 0, 0.5)})
    for i, x, z in grid(4, 50.0):
        lights.add(f"Point_{i}", {"Transform": transform((x, 4.0, z)),
                                  "Light": {"type": "Point", "color": list(palette(i * 3)), "intensity": 10.0,
                                            "range": 18.0, "shadow": {"castShadows": True}}})
    for i, x, z in grid(8, 30.0):
        lights.add(f"Spot_{i}", {"Transform": transform((x + 15, 9.0, z + 15)),
                                 "Light": {"type": "Spot", "color": list(palette(i * 7)), "intensity": 14.0,
                                           "range": 22.0, "direction": [0.3, -1, 0.2],
                                           "spotAngles": {"inner": 25.0, "outer": 40.0},
                                           "shadow": {"castShadows": True}}})
    lights.write(scenes / "Bench_ShadowLights_10000.hpscene")

    # A courtyard ringed by 20 m towers outside the camera's view; their shadows reach the courtyard floor. Cutout
    # cards (masked material) stand between the towers and cast alpha-tested shadows.
    towers = SceneBuilder("Bench_ShadowTowers")
    towers.sun()
    towers.camera((0, 6, 16), pitch=-0.6)
    towers.floor(200)
    rng = random.Random(7)
    for i in range(400):
        angle = i / 400 * 6.283185
        radius = 25 + rng.uniform(0, 45)
        x, z = math.cos(angle) * radius, math.sin(angle) * radius
        h = rng.uniform(12, 24)
        towers.add(f"Tower_{i}", {"Transform": transform((x, h / 2, z), (0, angle, 0), (1.2, h, 1.2)),
                                  "MeshRenderer": mesh("builtin://cube"), "Material": material(palette(i), 0, 0.7)})
    cutout = material((0.9, 0.9, 0.9), 0, 0.6)
    cutout.update({"blendMode": "masked", "opacityMask": 0.5, "useAlbedoTexture": True,
                   "albedoTexturePath": "assets/textures/cutout.png"})
    for i in range(60):
        angle = i / 60 * 6.283185
        x, z = math.cos(angle) * 18, math.sin(angle) * 18
        towers.add(f"Card_{i}", {"Transform": transform((x, 3, z), (0, angle, 0), (0.05, 6, 6)),
                                 "MeshRenderer": mesh("builtin://cube"), "Material": cutout})
    towers.write(scenes / "Bench_ShadowTowers.hpscene")


def generate_material_scenes(project):
    """Objects sharing .hematerial assets by path (no per-entity copies): one opaque textured, one masked cutout."""
    materials = project / "assets" / "materials"
    materials.mkdir(parents=True, exist_ok=True)
    for k in range(8):
        data = {"albedo": list(palette(k * 11)), "metallic": (k % 4) / 3, "roughness": 0.25 + k / 12, "ao": 1.0,
                "emissive": [0, 0, 0], "emissiveStrength": 1.0, "opacity": 1.0, "opacityMask": 0.5,
                "blendMode": "opaque"}
        if k == 6:
            data.update({"useAlbedoTexture": True, "albedoTexturePath": "assets/textures/cutout.png"})
        if k == 7:
            data.update({"blendMode": "masked", "useAlbedoTexture": True,
                         "albedoTexturePath": "assets/textures/cutout.png"})
        (materials / f"Shared_{k}.hematerial").write_text(json.dumps(data, indent=1), encoding="utf-8")
    shared = SceneBuilder("Bench_SharedMaterials_25000")
    shared.sun()
    shared.camera((0, 40, 110))
    for i, x, z in grid(25000, 2.0):
        renderer = mesh("builtin://sphere" if i % 2 else "builtin://cube")
        renderer["appliedMaterialPaths"] = [f"assets/materials/Shared_{i % 8}.hematerial"]
        shared.add(f"Shared_{i}", {"Transform": transform((x, 0.5, z), scale=(0.9, 0.9, 0.9)), "MeshRenderer": renderer})
    shared.write(project / "assets" / "scenes" / "Bench_SharedMaterials_25000.hpscene")
    generate_material_asset_scene(project)


def generate_material_asset_scene(project, count=5000):
    """Thousands of distinct .hematerial files on disk, one per object, assigned by path (A4.3)."""
    folder = project / "assets" / "materials" / "many"
    folder.mkdir(parents=True, exist_ok=True)
    scene = SceneBuilder(f"Bench_MaterialAssets_{count}")
    scene.sun()
    scene.camera((0, 40, 110))
    for i, x, z in grid(count, 2.0):
        data = {"albedo": list(palette(i)), "metallic": (i % 5) / 4, "roughness": 0.2 + (i % 9) / 11}
        if i % 10 == 3:
            data.update({"useAlbedoTexture": True, "albedoTexturePath": "assets/textures/cutout.png"})
        (folder / f"M_{i}.hematerial").write_text(json.dumps(data, indent=1), encoding="utf-8")
        renderer = mesh("builtin://sphere" if i % 2 else "builtin://cube")
        renderer["appliedMaterialPaths"] = [f"assets/materials/many/M_{i}.hematerial"]
        scene.add(f"Asset_{i}", {"Transform": transform((x, 0.5, z), scale=(0.9, 0.9, 0.9)), "MeshRenderer": renderer})
    scene.write(project / "assets" / "scenes" / f"Bench_MaterialAssets_{count}.hpscene")


class Mcp:
    def __init__(self, url, timeout=60):
        self.url, self.timeout, self.next_id = url, timeout, 1

    def call(self, name, arguments=None):
        body = {"jsonrpc": "2.0", "id": self.next_id, "method": "tools/call",
                "params": {"name": name, "arguments": arguments or {},
                           "_meta": {"io.modelcontextprotocol/protocolVersion": PROTOCOL,
                                     "io.modelcontextprotocol/clientCapabilities": {}}}}
        self.next_id += 1
        request = urllib.request.Request(self.url, data=json.dumps(body).encode("utf-8"), method="POST", headers={
            "Content-Type": "application/json", "Accept": "application/json, text/event-stream",
            "MCP-Protocol-Version": PROTOCOL, "Mcp-Method": "tools/call", "Mcp-Name": name})
        try:
            with urllib.request.urlopen(request, timeout=self.timeout) as response:
                reply = json.loads(response.read().decode("utf-8"))
        except urllib.error.HTTPError as error:
            reply = json.loads(error.read().decode("utf-8") or "{}")
        if "error" in reply:
            raise RuntimeError(f"{name}: {reply['error'].get('message')}")
        result = reply["result"]
        if result.get("isError"):
            raise RuntimeError(f"{name}: {result['content'][0]['text']}")
        return result.get("structuredContent", {})


def cost_delta(before, after):
    out = {}
    for key, value in after.get("costs", {}).items():
        if isinstance(value, dict):
            prior = before.get("costs", {}).get(key, {})
            out[key] = {"count": value["count"] - prior.get("count", 0),
                        "totalMs": round(value["totalMs"] - prior.get("totalMs", 0.0), 3)}
    return out


def run(args):
    mcp = Mcp(args.url)
    stats = mcp.call("renderer.get_stats", {"detailed": True})
    results = {"label": args.label, "started": time.strftime("%Y-%m-%dT%H:%M:%S"), "device": stats.get("device"),
               "swapchain": stats.get("swapchain"), "gpuTiming": stats.get("gpuTiming"),
               "startupCosts": stats.get("costs"), "memoryAtStart": stats.get("memory"), "scenes": []}
    for scene in (args.scenes.split(",") if args.scenes else []):
        entry = {"scene": scene}
        before = mcp.call("renderer.get_stats")
        if not args.runtime:
            start = time.perf_counter()
            path = f"assets/scenes/{scene}.hpscene"
            try:
                mcp.call("scene.open", {"path": path})
            except RuntimeError as error:
                if "timed out" not in str(error):
                    raise
                # The editor keeps loading past the MCP deadline; wait until the scene is current.
                while True:
                    try:
                        if mcp.call("scene.get_current").get("path") == path:
                            break
                    except RuntimeError as busy:
                        if "timed out" not in str(busy):
                            raise
            entry["sceneOpenMs"] = round((time.perf_counter() - start) * 1000.0, 1)
            # Uploads happen on the first frames that draw the scene; let them settle before reading costs.
            mcp.call("renderer.profile", {"frames": 30})
        entry["activationCosts"] = cost_delta(before, mcp.call("renderer.get_stats"))
        entry["views"] = []
        for index, waypoint in enumerate(CAMERAS.get(scene, [None])):
            if waypoint and not args.runtime and not args.play:
                mcp.call("viewport.set_camera", {k: v for k, v in waypoint.items() if k != "name"})
            view = {"waypoint": index, "name": (waypoint or {}).get("name", str(index)), "camera": waypoint}
            view["profile"] = mcp.call("renderer.profile", {"frames": args.frames, "warmupFrames": args.warmup})
            if args.capture:
                tool = "runtime.capture" if (args.runtime or args.play) else "viewport.capture"
                view["capture"] = mcp.call(tool).get("path")
            entry["views"].append(view)
            print(f"{scene}[{index}] cpu p50 {view['profile']['cpuFrameMs']['median']:.3f} ms, "
                  f"gpu p50 {view['profile']['gpuFrameMs']['median']:.3f} ms, "
                  f"draws {view['profile']['draws']['median']:.0f}")
        entry["memory"] = mcp.call("renderer.get_stats", {"detailed": True}).get("memory")
        results["scenes"].append(entry)
    if args.play:
        results["note"] = "Profiled during Play Mode with the scene's gameplay camera"
    Path(args.out).write_text(json.dumps(results, indent=2), encoding="utf-8")
    print(f"Wrote {args.out}")


def prepare(args):
    mcp = Mcp(args.url, timeout=120)
    source = REPO / "assets" / "Character" / "YBot"
    path = "assets/characters/YBot.hpcharacter"
    if not (Path(args.project) / path).exists():
        imported = mcp.call("character.import", {"source": str(source / "Y-Bot.fbx"), "name": "YBot",
                                                 "destination": "assets/characters", "createController": False})
        path = imported["character"]["path"]
    mcp.call("character.import_clips", {"path": path, "source": str(source / "Anims" / "YBot-Walking.fbx"),
                                        "clips": [{"sourceClip": "mixamo.com", "name": "Walk"}]})
    print(f"Imported {path}")
    generate(Path(args.project), character=path)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    g = sub.add_parser("generate")
    g.add_argument("--project", required=True)
    g.add_argument("--character", help="Project-relative .hpcharacter for the animated scene")
    p = sub.add_parser("prepare")
    p.add_argument("--project", required=True)
    p.add_argument("--url", default="http://127.0.0.1:8765/mcp")
    r = sub.add_parser("run")
    r.add_argument("--url", default="http://127.0.0.1:8765/mcp")
    r.add_argument("--scenes", default="Bench_Empty,Bench_Static,Bench_Geometry,Bench_Lighting,Bench_Animated,"
                                       "MultiMaterialRuntimeTest,EnvironmentReflectionTest")
    r.add_argument("--frames", type=int, default=600)
    r.add_argument("--warmup", type=int, default=120)
    r.add_argument("--label", default="editor")
    r.add_argument("--out", required=True)
    r.add_argument("--capture", action="store_true")
    r.add_argument("--play", action="store_true", help="Scenes are already in Play Mode; use runtime.capture")
    r.add_argument("--runtime", action="store_true", help="Packaged runtime: no scene.open or camera control")
    args = parser.parse_args()
    if args.command == "generate":
        generate(Path(args.project), args.character)
    elif args.command == "prepare":
        prepare(args)
    else:
        run(args)


if __name__ == "__main__":
    sys.exit(main())

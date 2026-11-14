"""Send static meshes, materials and textures from Unreal Editor to the open Hephaestus Engine project."""

import json
import os
import shutil
import socket
import tempfile
import time

import unreal

BRIDGE_PORT = 47830  # Plugins/UnrealBridge/Source/UnrealBridgePlugin.cpp kBridgePort
MANIFEST = "hephaestus-export.json"
SCHEMA = "HephaestusUnrealExport"
VERSION = 1
MAX_WALK_DEPTH = 8

MEL = unreal.MaterialEditingLibrary
CHANNELS = {"R": 0, "G": 1, "B": 2, "A": 3}
SLOTS = [
    ("baseColor", unreal.MaterialProperty.MP_BASE_COLOR),
    ("normal", unreal.MaterialProperty.MP_NORMAL),
    ("roughness", unreal.MaterialProperty.MP_ROUGHNESS),
    ("metallic", unreal.MaterialProperty.MP_METALLIC),
    ("ao", unreal.MaterialProperty.MP_AMBIENT_OCCLUSION),
    ("emissive", unreal.MaterialProperty.MP_EMISSIVE_COLOR),
    ("opacity", unreal.MaterialProperty.MP_OPACITY),
]


def package_path(asset):
    return asset.get_path_name().split(".")[0]


def output_name(result):
    """Out-parameter results come back as a value or a tuple depending on the signature."""
    if isinstance(result, tuple):
        return next((value for value in result if isinstance(value, str)), "")
    return result if isinstance(result, str) else ""


def has_source(texture):
    """UTexture::Blueprint_GetTextureSourceIdString fails exactly when Source.IsValid() is false."""
    result = texture.blueprint_get_texture_source_id_string()
    return bool(result[0]) if isinstance(result, tuple) else bool(result)


def prop(obj, name, default=None):
    try:
        return obj.get_editor_property(name)
    except Exception:
        return default


class Exporter:
    def __init__(self, folder):
        self.folder = folder
        self.textures = {}
        self.materials = {}
        self.meshes = {}
        self.warnings = []

    def file_for(self, asset_id, extension):
        return os.path.join(self.folder, *asset_id.strip("/").split("/")) + extension

    def run_export(self, asset, filename, options=None):
        os.makedirs(os.path.dirname(filename), exist_ok=True)
        task = unreal.AssetExportTask()
        task.object = asset
        task.filename = filename
        task.automated = True
        task.prompt = False
        task.replace_identical = True
        if options is not None:
            task.options = options
        return unreal.Exporter.run_asset_export_task(task) and os.path.isfile(filename)

    def add_texture(self, texture):
        if not isinstance(texture, unreal.Texture2D):
            if texture is not None:
                self.warnings.append(f"{package_path(texture)} is not a 2D texture, so it was skipped.")
            return None
        asset_id = package_path(texture)
        if asset_id in self.textures:
            return asset_id
        if not has_source(texture):
            # UTextureExporterGeneric asserts (and Unreal crashes) on a texture without source pixels.
            self.warnings.append(f"{asset_id} has no source image in Unreal (only its compressed GPU data), so it "
                                 "was skipped.")
            self.textures[asset_id] = None
            return None
        filename = self.file_for(asset_id, ".png")
        if not self.run_export(texture, filename):
            self.warnings.append(f"{asset_id} could not be exported as PNG (HDR textures are not supported yet).")
            self.textures[asset_id] = None
            return None
        normal = prop(texture, "compression_settings") == unreal.TextureCompressionSettings.TC_NORMALMAP
        self.textures[asset_id] = {
            "id": asset_id,
            "file": os.path.relpath(filename, self.folder).replace("\\", "/"),
            "normalMap": normal,
            "srgb": bool(prop(texture, "srgb", True)),
        }
        return asset_id

    # Values on the material's own graph, overridden by the instance where it sets them.
    def texture_value(self, instance, node):
        name = prop(node, "parameter_name")
        if instance is not None and name:
            value = MEL.get_material_instance_texture_parameter_value(instance, name)
            if value is not None:
                return value
        return prop(node, "texture")

    def scalar_value(self, instance, node):
        if isinstance(node, unreal.MaterialExpressionScalarParameter):
            if instance is not None:
                return MEL.get_material_instance_scalar_parameter_value(instance, prop(node, "parameter_name"))
            return prop(node, "default_value")
        if isinstance(node, unreal.MaterialExpressionConstant):
            return prop(node, "r")
        return None

    def color_value(self, instance, node):
        color = None
        if isinstance(node, unreal.MaterialExpressionVectorParameter):
            if instance is not None:
                color = MEL.get_material_instance_vector_parameter_value(instance, prop(node, "parameter_name"))
            else:
                color = prop(node, "default_value")
        elif isinstance(node, (unreal.MaterialExpressionConstant3Vector, unreal.MaterialExpressionConstant4Vector)):
            color = prop(node, "constant")
        return [color.r, color.g, color.b] if color is not None else None

    def find_texture(self, base, node, channel_name, depth=0):
        """The texture feeding an input, followed through math and lerp nodes; returns (texture node, output)."""
        if node is None or depth > MAX_WALK_DEPTH:
            return None, ""
        if isinstance(node, unreal.MaterialExpressionTextureBase) and not isinstance(
                node, unreal.MaterialExpressionTextureObject):
            return node, channel_name
        for upstream in MEL.get_inputs_for_material_expression(base, node) or []:
            if upstream is None:
                continue
            name = output_name(MEL.get_input_node_output_name_for_material_expression(node, upstream))
            found, found_name = self.find_texture(base, upstream, name, depth + 1)
            if found is not None:
                return found, found_name
        return None, ""

    def describe_graph(self, base):
        """Every node reachable from the material's outputs, for the material graph importer."""
        nodes, order = {}, []

        def visit(node):
            if node is None or node.get_name() in nodes:
                return
            entry = {"id": node.get_name(), "class": node.get_class().get_name(), "inputs": []}
            nodes[entry["id"]] = entry
            order.append(entry)
            position = MEL.get_material_expression_node_position(node)
            if isinstance(position, tuple) and len(position) == 2:
                entry["position"] = list(position)
            for key in ("parameter_name", "r", "constant", "default_value", "texture", "coordinate_index",
                        "u_tiling", "v_tiling", "const_a", "const_b", "alpha", "function", "desc"):
                value = prop(node, key)
                if value is None:
                    continue
                if isinstance(value, unreal.Object):
                    value = value.get_path_name()
                elif isinstance(value, unreal.LinearColor):
                    value = [value.r, value.g, value.b, value.a]
                elif not isinstance(value, (int, float, bool, str)):
                    value = str(value)
                entry[key] = value
            names = MEL.get_material_expression_input_names(node) or []
            upstreams = MEL.get_inputs_for_material_expression(base, node) or []
            for index, upstream in enumerate(upstreams):
                link = {"name": str(names[index]) if index < len(names) else str(index)}
                if upstream is not None:
                    link["node"] = upstream.get_name()
                    link["output"] = output_name(MEL.get_input_node_output_name_for_material_expression(node, upstream))
                    visit(upstream)
                entry["inputs"].append(link)

        outputs = {}
        for key, material_property in SLOTS:
            node = MEL.get_material_property_input_node(base, material_property)
            if node is not None:
                outputs[key] = {"node": node.get_name(),
                                "output": MEL.get_material_property_input_node_output_name(base, material_property)}
                visit(node)
        return {"outputs": outputs, "nodes": order}

    def describe_instance(self, instance):
        parents, parent = [], prop(instance, "parent")
        while parent is not None:
            parents.append(package_path(parent))
            parent = prop(parent, "parent") if isinstance(parent, unreal.MaterialInstance) else None
        textures = {}
        for name in MEL.get_texture_parameter_names(instance) or []:
            value = MEL.get_material_instance_texture_parameter_value(instance, name)
            textures[str(name)] = package_path(value) if value is not None else None
        scalars = {str(n): MEL.get_material_instance_scalar_parameter_value(instance, n)
                   for n in MEL.get_scalar_parameter_names(instance) or []}
        vectors = {}
        for name in MEL.get_vector_parameter_names(instance) or []:
            c = MEL.get_material_instance_vector_parameter_value(instance, name)
            vectors[str(name)] = [c.r, c.g, c.b, c.a]
        return {"parents": parents, "textureParameters": textures, "scalarParameters": scalars,
                "vectorParameters": vectors}

    def add_material(self, material):
        if material is None:
            return None
        asset_id = package_path(material)
        if asset_id in self.materials:
            return asset_id
        instance = material if isinstance(material, unreal.MaterialInstanceConstant) else None
        base = material.get_base_material()
        entry = {"id": asset_id, "name": material.get_name()}
        self.materials[asset_id] = entry
        if base is None:
            self.warnings.append(f"{asset_id} has no base material; it was exported as a plain material.")
            return asset_id
        for key, material_property in SLOTS:
            node = MEL.get_material_property_input_node(base, material_property)
            if node is None:
                continue
            if key in ("baseColor", "emissive"):
                color = self.color_value(instance, node)
                if color is not None:
                    entry[key] = color
            elif key in ("roughness", "metallic", "opacity"):
                value = self.scalar_value(instance, node)
                if value is not None:
                    entry[key] = value
            if key in ("emissive", "opacity"):
                continue
            texture_node, channel_name = self.find_texture(
                base, node, MEL.get_material_property_input_node_output_name(base, material_property))
            if texture_node is None:
                continue
            texture_id = self.add_texture(self.texture_value(instance, texture_node))
            if texture_id is not None and self.textures.get(texture_id):
                slot = {"texture": texture_id}
                if key in ("roughness", "metallic", "ao"):
                    slot["channel"] = CHANNELS.get(channel_name, -1)
                entry[key + "Texture"] = slot
        if prop(base, "blend_mode") == unreal.BlendMode.BLEND_TRANSLUCENT:
            entry["blend"] = "translucent"
        entry["unreal"] = {"class": material.get_class().get_name(), "baseMaterial": package_path(base),
                           "graph": self.describe_graph(base)}
        if instance is not None:
            entry["unreal"]["instance"] = self.describe_instance(instance)
        return asset_id

    def add_mesh(self, mesh):
        asset_id = package_path(mesh)
        if asset_id in self.meshes:
            return
        slots = []
        for slot in prop(mesh, "static_materials", []) or []:
            material = slot.material_interface
            slots.append({"slot": str(slot.material_slot_name),
                          "name": material.get_name() if material is not None else "",
                          "material": self.add_material(material)})
        options = unreal.FbxExportOption()
        options.collision = False
        options.level_of_detail = False
        filename = self.file_for(asset_id, ".fbx")
        if not self.run_export(mesh, filename, options):
            self.warnings.append(f"{asset_id} could not be exported as FBX.")
            return
        self.meshes[asset_id] = {"id": asset_id, "file": os.path.relpath(filename, self.folder).replace("\\", "/"),
                                 "slots": slots}

    def add(self, asset):
        if isinstance(asset, unreal.StaticMesh):
            self.add_mesh(asset)
        elif isinstance(asset, unreal.MaterialInterface):
            self.add_material(asset)
        elif isinstance(asset, unreal.Texture):
            self.add_texture(asset)
        elif isinstance(asset, unreal.SkeletalMesh):
            self.warnings.append(f"{package_path(asset)} is a skeletal mesh; only static meshes are sent for now.")

    def write_manifest(self):
        manifest = {
            "schema": SCHEMA,
            "version": VERSION,
            "unrealVersion": unreal.SystemLibrary.get_engine_version(),
            "unrealProject": unreal.SystemLibrary.get_game_name(),
            "textures": [t for t in self.textures.values() if t],
            "materials": list(self.materials.values()),
            "meshes": list(self.meshes.values()),
            "warnings": self.warnings,
        }
        with open(os.path.join(self.folder, MANIFEST), "w", encoding="utf-8") as out:
            json.dump(manifest, out, indent=2)


def selected_assets():
    assets = list(unreal.EditorUtilityLibrary.get_selected_assets())
    for folder in unreal.EditorUtilityLibrary.get_selected_folder_paths():
        if folder.startswith("/All/"):
            folder = folder[len("/All"):]
        for path in unreal.EditorAssetLibrary.list_assets(folder, recursive=True, include_folder=False):
            asset = unreal.EditorAssetLibrary.load_asset(path)
            if asset is not None:
                assets.append(asset)
    return assets


def export(assets, folder):
    exporter = Exporter(folder)
    with unreal.ScopedSlowTask(len(assets), "Exporting for Hephaestus...") as task:
        task.make_dialog(True)
        for asset in assets:
            if task.should_cancel():
                raise RuntimeError("Cancelled.")
            task.enter_progress_frame(1, f"Exporting {asset.get_name()}...")
            exporter.add(asset)
    exporter.write_manifest()
    return exporter


def send(folder, timeout=600):
    with socket.create_connection(("127.0.0.1", BRIDGE_PORT), timeout=10) as connection:
        connection.settimeout(timeout)
        connection.sendall((json.dumps({"exportFolder": folder}) + "\n").encode("utf-8"))
        reply = b""
        while not reply.endswith(b"\n"):
            chunk = connection.recv(65536)
            if not chunk:
                break
            reply += chunk
    return json.loads(reply.decode("utf-8") or "{}")


def send_selected():
    assets = selected_assets()
    if not assets:
        unreal.EditorDialog.show_message("Hephaestus Bridge", "Select static meshes, materials, textures or a folder.",
                                         unreal.AppMsgType.OK)
        return
    folder = os.path.join(tempfile.gettempdir(), "HephaestusBridge", str(int(time.time() * 1000)))
    try:
        exporter = export(assets, folder)
        if not exporter.meshes and not exporter.materials:
            message = "Nothing in the selection could be sent.\n" + "\n".join(exporter.warnings)
        else:
            unreal.log(f"Hephaestus Bridge: sending {len(exporter.meshes)} meshes and {len(exporter.materials)} "
                       f"materials from {folder}")
            reply = send(folder)
            message = reply.get("message", "Hephaestus did not answer.")
    except ConnectionRefusedError:
        message = ("Hephaestus is not listening. Open the project in Hephaestus Engine with the Unreal Bridge plugin "
                   "enabled, then try again.")
    except Exception as error:  # Reported to the user; the export folder is removed either way.
        message = f"Sending to Hephaestus failed: {error}"
    finally:
        shutil.rmtree(folder, ignore_errors=True)
    unreal.log(f"Hephaestus Bridge: {message}")
    unreal.EditorDialog.show_message("Hephaestus Bridge", message, unreal.AppMsgType.OK)


def register_menus():
    menus = unreal.ToolMenus.get()
    for menu_name in ("ContentBrowser.AssetContextMenu", "ContentBrowser.FolderContextMenu"):
        menu = menus.extend_menu(menu_name)
        entry = unreal.ToolMenuEntry(name="HephaestusBridge.Send", type=unreal.MultiBlockType.MENU_ENTRY)
        entry.set_label("Send to Hephaestus")
        entry.set_tool_tip("Send the selected static meshes, materials and textures to the project open in "
                           "Hephaestus Engine.")
        entry.set_string_command(unreal.ToolMenuStringCommandType.PYTHON, "",
                                 "import hephaestus_bridge; hephaestus_bridge.send_selected()")
        menu.add_menu_entry("HephaestusBridge", entry)
    menus.refresh_all_widgets()

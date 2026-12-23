"""Fresh-process readback of an imported engine-check candidate (Toolbox phase26 1.4).

Runs inside UnrealEditor-Cmd -run=pythonscript (-NullRHI), started by Toolbox/tests/unreal_import_check.py with
UZ_SAVED_STATE_ARGS = {"mesh": "<SkeletalMesh path>", "instances": {"<set>": "<MaterialInstanceConstant path>"},
"textures": {"<set>": ["BaseColor", ...]}, "out": "<json path>"}. This process imports nothing, so every value comes
from the packages on disk, not from the memory of the process that imported them. Writes the mesh's material slots and
each instance's parent and texture parameter values.
"""
import json
import os
import traceback

import unreal

ARGS = json.loads(os.environ['UZ_SAVED_STATE_ARGS'])
REPORT = {'result': 'running', 'engine': unreal.SystemLibrary.get_engine_version()}


def path_of(asset):
    return asset.get_path_name() if asset else None


try:
    mesh = unreal.load_asset(ARGS['mesh'])
    if not isinstance(mesh, unreal.SkeletalMesh):
        raise RuntimeError(f'not a saved SkeletalMesh: {ARGS["mesh"]}')
    REPORT['slots'] = [{'slot': str(slot.get_editor_property('material_slot_name')),
                        'material': path_of(slot.get_editor_property('material_interface'))}
                       for slot in mesh.get_editor_property('materials')]
    REPORT['instances'] = {}
    for set_name, path in ARGS['instances'].items():
        instance = unreal.load_asset(path)
        entry = {'loaded': isinstance(instance, unreal.MaterialInstanceConstant)}
        if entry['loaded']:
            entry['parent'] = path_of(instance.get_editor_property('parent'))
            entry['textures'] = {channel: path_of(unreal.MaterialEditingLibrary.get_material_instance_texture_parameter_value(
                instance, channel)) for channel in ARGS['textures'][set_name]}
        REPORT['instances'][set_name] = entry
    REPORT['result'] = 'ok'
except Exception:
    REPORT.update(result='error', error=traceback.format_exc())
    unreal.log_error(REPORT['error'])
finally:
    with open(ARGS['out'], 'w', encoding='utf8') as stream:
        json.dump(REPORT, stream, indent=2)

#!/usr/bin/env python3
"""Validate the embedded blank GB Studio project template without dependencies."""
import json
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TEMPLATE = ROOT / "romfs" / "templates" / "blank"
KNOWN_TYPES = {
    "actor", "actorPrefab", "trigger", "triggerPrefab", "scene", "script",
    "background", "sprite", "palette", "music", "emote", "avatar",
    "tileset", "font", "sound", "variables", "engineFieldValues",
    "settings", "note",
}


def fail(message):
    print(f"template validation: ERROR: {message}", file=sys.stderr)
    raise SystemExit(1)


def png_dimensions(path):
    with path.open("rb") as stream:
        header = stream.read(24)
    if len(header) != 24 or header[:8] != b"\\x89PNG\\r\\n\\x1a\\n":
        fail(f"{path.relative_to(TEMPLATE)} is not a valid PNG header")
    if header[12:16] != b"IHDR":
        fail(f"{path.relative_to(TEMPLATE)} has no PNG IHDR")
    return struct.unpack(">II", header[16:24])


def main():
    project_file = TEMPLATE / "project.gbsproj"
    if not project_file.is_file():
        fail("project.gbsproj is missing")
    project = json.loads(project_file.read_text(encoding="utf-8"))
    if project.get("_resourceType") != "project":
        fail("project.gbsproj has the wrong _resourceType")
    if project.get("name") != "___PROJECT_NAME___":
        fail("project name placeholder is missing")
    if project.get("author") != "___AUTHOR___":
        fail("project author placeholder is missing")

    resources = {}
    resource_files = sorted(TEMPLATE.rglob("*.gbsres"))
    if not resource_files:
        fail("no .gbsres files found")
    for path in resource_files:
        try:
            data = json.loads(path.read_text(encoding="utf-8"))
        except Exception as exc:
            fail(f"{path.relative_to(TEMPLATE)} is invalid JSON: {exc}")
        resource_type = data.get("_resourceType")
        if resource_type not in KNOWN_TYPES:
            fail(f"{path.relative_to(TEMPLATE)} has unknown resource type {resource_type!r}")
        if resource_type == "project":
            fail(f"{path.relative_to(TEMPLATE)} incorrectly stores project metadata as .gbsres")
        resource_id = data.get("id")
        if resource_id:
            if resource_id in resources:
                fail(f"duplicate resource id {resource_id!r}")
            resources[resource_id] = (resource_type, path, data)

        if resource_type == "sprite":
            for key in ("name", "symbol", "filename", "numTiles", "checksum",
                        "width", "height", "canvasWidth", "canvasHeight",
                        "boundsX", "boundsY", "boundsWidth", "boundsHeight",
                        "animSpeed", "states"):
                if key not in data:
                    fail(f"{path.relative_to(TEMPLATE)} missing sprite field {key}")
            image_path = path.parent / data["filename"]
            if not image_path.is_file():
                fail(f"sprite image missing: {image_path.relative_to(TEMPLATE)}")
            if png_dimensions(image_path) != (data["width"], data["height"]):
                fail(f"sprite metadata dimensions do not match {image_path.name}")
            for state in data["states"]:
                if state.get("animationType") not in {
                    "fixed", "fixed_movement", "multi", "multi_movement",
                    "horizontal", "horizontal_movement", "platform_player", "cursor",
                }:
                    fail(f"sprite {data.get('name')} has invalid animationType")
                if not isinstance(state.get("animations"), list):
                    fail(f"sprite {data.get('name')} has no animation list")
                for animation in state["animations"]:
                    for frame in animation.get("frames", []):
                        for tile in frame.get("tiles", []):
                            for field in ("id", "x", "y", "sliceX", "sliceY",
                                          "flipX", "flipY", "palette",
                                          "paletteIndex", "objPalette", "priority"):
                                if field not in tile:
                                    fail(f"sprite {data.get('name')} tile missing {field}")

    settings_path = TEMPLATE / "project" / "settings.gbsres"
    settings = json.loads(settings_path.read_text(encoding="utf-8"))
    sprite_ids = {rid for rid, (kind, _, _) in resources.items() if kind == "sprite"}
    font_ids = {rid for rid, (kind, _, _) in resources.items() if kind == "font"}
    if settings.get("defaultFontId") not in font_ids:
        fail("settings.defaultFontId does not resolve to a font resource")
    for mode, sprite_id in settings.get("defaultPlayerSprites", {}).items():
        if sprite_id not in sprite_ids:
            fail(f"settings.defaultPlayerSprites[{mode!r}] does not resolve to a sprite")

    print(f"Validated {len(resource_files)} GB Studio resource files and "
          f"{sum(1 for kind, _, _ in resources.values() if kind == 'sprite')} sprite sheets.")


if __name__ == "__main__":
    main()

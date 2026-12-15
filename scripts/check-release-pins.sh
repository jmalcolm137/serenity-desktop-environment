#!/usr/bin/env bash
# Validate that the distribution pins agree with Meta/release-manifest.json.
#
# Checked in-repo: Meta/framework-revision, the AUR PKGBUILDs and README.md.
# When the sibling libgui-wayland and cports checkouts are present, their
# Serenity pin and Halcyon package template are checked too.
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
python3 - "$SDE_ROOT" <<'PY'
import json
import pathlib
import re
import sys

root = pathlib.Path(sys.argv[1])
manifest_path = root / "Meta/release-manifest.json"
errors = []


def fail(message):
    errors.append(message)


try:
    manifest = json.loads(manifest_path.read_text())
except Exception as error:
    sys.exit(f"check-release-pins: cannot parse {manifest_path}: {error}")

revisions = manifest.get("revisions", {})
required = ["serenity_desktop_environment", "libgui_wayland", "serenity", "serenity_upstream_base"]
for key in required:
    value = revisions.get(key, "")
    if not re.fullmatch(r"[0-9a-f]{40}", value):
        fail(f"manifest revisions.{key} is not a 40-character git hash: {value!r}")
sde = revisions.get("serenity_desktop_environment", "")
libgui = revisions.get("libgui_wayland", "")
serenity = revisions.get("serenity", "")
upstream = revisions.get("serenity_upstream_base", "")
wlroots_version = manifest.get("wlroots", {}).get("version", "")

framework = (root / "Meta/framework-revision").read_text().strip()
if framework != libgui:
    fail(f"Meta/framework-revision is {framework}, manifest libgui_wayland is {libgui}")

readme = (root / "README.md").read_text()
for needle in ["Halcyon", "Meta/release-manifest.json", "Arch"]:
    if needle not in readme:
        fail(f"README.md does not document {needle!r}")

for recipe in manifest.get("packages", {}).get("arch_legacy", {}).get("recipes", []):
    path = root / recipe
    if not path.is_file():
        fail(f"missing AUR recipe {recipe}")
        continue
    text = path.read_text()
    if "serenity-lagom-git" in recipe:
        expected = [f"#commit={libgui}", f"#commit={sde}"]
    else:
        expected = [f"#commit={sde}"]
    for needle in expected:
        if needle not in text:
            fail(f"{recipe} is missing the manifest pin {needle}")
    if "Meta/release-manifest.json" not in text:
        fail(f"{recipe} does not point at Meta/release-manifest.json")

patches_readme = (root / "patches/README.md").read_text()
for obsolete in ["f4656609", "8ad8bb45"]:
    if obsolete in patches_readme:
        fail(f"patches/README.md still links to unreachable fork commit {obsolete}")

# Optional sibling checkouts: validate them when present (local/release workspace).
libgui_fetch = root.parent / "libgui-wayland/scripts/fetch-serenity.sh"
if libgui_fetch.is_file():
    text = libgui_fetch.read_text()
    if f'SERENITY_REVISION="${{SERENITY_REVISION:-{serenity}}}"' not in text:
        fail("libgui-wayland fetch-serenity.sh pin disagrees with manifest serenity revision")
    if f'SERENITY_UPSTREAM_BASE="{upstream}"' not in text:
        fail("libgui-wayland fetch-serenity.sh upstream base disagrees with manifest")

cports_template = root.parent / "cports/halcyon-extra/serenity-lagom/template.py"
if cports_template.is_file():
    text = cports_template.read_text()
    expected_pins = {
        "_sde_commit": sde,
        "_libgui_commit": libgui,
        "_serenity_commit": serenity,
        "_wlroots_ver": wlroots_version,
    }
    for variable, value in expected_pins.items():
        if not re.search(rf'^{variable} = "{re.escape(value)}"$', text, re.MULTILINE):
            fail(f"cports template.py {variable} disagrees with manifest ({value})")
    obsolete_patches = {
        "0001-execinfo-musl.patch",
        "0002-stdbool-c.patch",
        "0003-wlroots-patched-include.patch",
        "0005-legacy-resize-cursor-names.patch",
        "0008-capture-probe-c-init-statement.patch",
    }
    for patch in sorted((cports_template.parent / "patches-sde").glob("*.patch")):
        if patch.name in obsolete_patches:
            fail(f"cports patches-sde/{patch.name} is already fixed in the SDE tree")

if errors:
    for error in errors:
        print(f"check-release-pins: {error}", file=sys.stderr)
    sys.exit(1)
print("check-release-pins: manifest, CI framework pin, AUR recipes and docs agree")
PY

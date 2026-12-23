"""What the release payload carries for another edition of the game: the port's files with that edition's addresses.

  py -3.13 tools/editions/edition.py --activity activity.json --port-object port.o --out <folder>

Reads out/editions/{us,eu}_image.bin, the two loaded games (REXGLUE_DUMP_IMAGE). Nothing of them goes into the folder.
"""
import argparse
import json
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
sys.path.insert(0, str(HERE))
from address_map import AddressMap, Image  # noqa: E402
from translate import Translator, symbol_names  # noqa: E402

IMAGES = REPO / "out" / "editions"
EDITIONS = ("eu",)      # installer/core.js knows their discs
FUNCTION = re.compile(r"(?:__imp__)?sub_([0-9A-F]{8})")
SOURCES = {".cpp", ".h", ".inc", ".txt", ".toml", ".json"}


def translator(name, images=IMAGES, repo=REPO):
    us, eu = ((images / f"{n}_image.bin").read_bytes() for n in ("us", name))
    partition = json.loads((repo / "app/generated/codegen.partition.json").read_text())
    return Translator(AddressMap.from_images(us, eu), {int(a, 16) for a in partition["assignments"]},
                      {start for start, _ in Image(eu).functions})


def files(name, activity, port_object, images=IMAGES, repo=REPO):
    """{payload path: text} of the files that differ from the USA/Japan ones, and symbols.json: {name here: name there}
    of the game's functions that the port object defines or calls (the digits after sub_)."""
    t = translator(name, images, repo)
    out, errors = {}, []

    def add(path, text, change):
        try:
            changed = change(text)
        except ValueError as error:
            errors.append(f"{path}: {error}")
            return
        if changed != text:
            out[path] = changed

    app = repo / "app"
    extra = (HERE / f"{name}_overrides.toml").read_text(encoding="utf-8")
    add("inputs/activity.json", activity, t.activity)
    add("inputs/codegen.partition.json", (app / "generated/codegen.partition.json").read_text(), t.partition)
    add("ac6.toml", (app / "ac6.toml").read_text(encoding="utf-8"), t.text)
    for path in [app / "renut_config.toml", app / "overrides.toml", *sorted((app / "config").glob("*.toml"))]:
        add(f"src/{path.relative_to(repo).as_posix()}", path.read_bytes().decode("utf-8"),
            lambda text, last=path.name == "overrides.toml": t.toml(text) + (extra if last else ""))
    for path in sorted((app / "src").rglob("*")):
        if path.suffix in SOURCES:
            add(f"src/{path.relative_to(repo).as_posix()}", path.read_bytes().decode("utf-8"), t.text)
    names = {}
    for digits in sorted({m[1] for m in map(FUNCTION.fullmatch, symbol_names(port_object)) if m}):
        there = t.addresses.code(int(digits, 16))
        if there is None:
            errors.append(f"port object: sub_{digits} has no counterpart in this edition")
        else:
            names[digits] = f"{there:08X}"
    out["symbols.json"] = json.dumps(names, indent=0) + "\n"
    if errors:
        raise ValueError("\n".join(errors))
    return out


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--edition", default="eu", choices=EDITIONS)
    parser.add_argument("--activity", type=Path, required=True)
    parser.add_argument("--port-object", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    made = files(args.edition, args.activity.read_text(), args.port_object.read_bytes())
    for path, text in made.items():
        (args.out / path).parent.mkdir(parents=True, exist_ok=True)
        (args.out / path).write_bytes(text.encode("utf-8"))
    print(f"{len(made)} files")

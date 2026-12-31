import json
import shlex
import subprocess
import sys
from pathlib import Path


root = Path(__file__).resolve().parent.parent
build = root / ".esphome" / "build" / "igrill-intellisense"
generated_components = build / "src" / "esphome" / "components"
database_path = build / "build" / "compile_commands.json"
output_path = root / ".esphome" / "compile_commands.json"

with database_path.open(encoding="utf-8") as database_file:
    commands = json.load(database_file)

expected = set((root / "components").rglob("*.cpp"))
mapped = set()
for entry in list(commands):
    generated_file = Path(entry["file"]).resolve()
    try:
        relative_file = generated_file.relative_to(generated_components)
    except ValueError:
        continue
    original_file = root / "components" / relative_file
    if original_file not in expected:
        continue

    original_entry = entry.copy()
    original_entry["file"] = str(original_file)
    if "arguments" in entry:
        if entry["file"] not in entry["arguments"]:
            raise ValueError(f"Source file not found in compile arguments: {entry['file']}")
        original_entry["arguments"] = [
            str(original_file) if argument == entry["file"] else argument
            for argument in entry["arguments"]
        ]
    else:
        command = entry["command"]
        source = entry["file"]
        replacement = (
            subprocess.list2cmdline([str(original_file)])
            if sys.platform == "win32"
            else shlex.quote(str(original_file))
        )
        if f'"{source}"' in command:
            command = command.replace(f'"{source}"', replacement)
        elif source in command:
            command = command.replace(source, replacement)
        else:
            raise ValueError(f"Source file not found in compile command: {source}")
        original_entry["command"] = command
    commands.append(original_entry)
    mapped.add(original_file)

missing = expected - mapped
if missing:
    raise ValueError(f"No compile command found for: {', '.join(map(str, sorted(missing)))}")

with output_path.open("w", encoding="utf-8") as output_file:
    json.dump(commands, output_file, indent=2)
    output_file.write("\n")

print(f"Wrote {output_path} with {len(mapped)} local component entries.")

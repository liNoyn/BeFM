"""Offline packaging smoke test. Provide a lip executable supporting the requested side."""
from pathlib import Path
import argparse
import json
import subprocess
import tempfile
import tomllib
import zipfile

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser()
parser.add_argument("lip", type=Path)
parser.add_argument("manifest", type=Path)
parser.add_argument("side", choices=("server", "client"))
args = parser.parse_args()
manifest = tomllib.loads(args.manifest.read_text(encoding="utf8"))
side = args.side
entry, = [e for e in manifest["variants"][""] if e["side"] == side and e["platform"] == "win-x64"]
asset, = entry["assets"]
assert asset["place"] == [{"src":"BeFM/", "dest":"mods/BeFM/"}]
archive = root/"dist"/asset["urls"][0].split("/")[-1]
with tempfile.TemporaryDirectory(dir=root/"build") as tmp, zipfile.ZipFile(archive) as source:
    work = Path(tmp)/"workspace"
    work.mkdir()
    exe = str(args.lip.resolve())
    mod = work/"mods"/"BeFM"
    config = mod/"config"/"probe.json"
    assert source.testzip() is None
    assert all(n.startswith("BeFM/") and ".." not in n and not n.endswith((".h",".pdb",".cpp")) for n in source.namelist())
    assert ("BeFM/OpenAL32.dll" in source.namelist()) == (side == "client")
    for command, version in [("install","0.0.9"),("update",manifest["version"])]:
        fixture = Path(tmp)/(side+version+".zip")
        with zipfile.ZipFile(fixture,"w") as out:
            for n in source.namelist():
                if command == "install" and n == "BeFM/OpenAL32.dll":
                    continue
                out.writestr(n, source.read(n))
            if command == "install":
                out.writestr("BeFM/obsolete.txt","old")
            out.writestr("lip.toml",f'''format = 4
id = "{manifest['id']}"
version = "{version}"
[info]
name = "BeFM"
[[variants.""]]
side = "{side}"
platform = "win-x64"
[[variants."".assets]]
type = "self"
place = [{{src="BeFM/",dest="mods/BeFM/"}}]
''')
        subprocess.run([exe,command,str(fixture)],cwd=work,check=True,timeout=90)
        state = json.loads((work/".lip/state.json").read_text(encoding="utf8"))
        assert state["side"] == side and state["packages"][0]["manifest"]["version"] == version
        if command == "install":
            assert (mod/"obsolete.txt").exists()
            config.parent.mkdir(exist_ok=True)
            config.write_text("{}")
    assert config.read_text()=="{}" and not (mod/"obsolete.txt").exists()
    for n in source.namelist():
        if not n.endswith("/"):
            assert (work/"mods"/n).read_bytes() == source.read(n), n
    print(side, "PASS", len(source.namelist()), "entries, configuration preserved")

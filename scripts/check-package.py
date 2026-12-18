"""Remove local Opus assertion path prefixes without changing PE offsets."""
from pathlib import Path
import re, sys

def normalize(match):
    prefix = match[1]
    return b"." * (len(prefix)-1) + b"/" + match[2]

for path in Path(sys.argv[1]).rglob("*"):
    if path.suffix.lower() not in {".exe", ".dll"}:
        continue
    original = path.read_bytes()
    data = original
    if path.name == "BeFM.dll":
        data = re.sub(rb"([A-Za-z]:[\\/][^\0\r\n]{1,300}?[\\/]libopus[\\/]v[\d.]+[\\/]source[\\/])([A-Za-z0-9_./\\-]+\.c)(?=\0)", normalize, original)
    if len(data) != len(original) or re.search(rb"(?i)[a-z]:[\\/](users|documents and settings)[\\/]|\.pdb\b", data.replace(b"\0", b"")):
        raise SystemExit(f"Review embedded paths in {path.name}")
    if data != original:
        path.write_bytes(data)

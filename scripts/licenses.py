"""Collect notices from the exact frozen Cargo dependency graph."""
import json, subprocess
from pathlib import Path
graph=json.loads(subprocess.check_output(['cargo','metadata','--frozen','--format-version=1','--filter-platform','x86_64-unknown-linux-gnu']))
print("ScopeFS 0.1.0 · Rust dependencies (including build, test and Linux crates)")
print("System libc, SQLite and FUSE utilities use the distributions' licenses.")
for p in graph["packages"]:
    if not p['source']: continue
    root=Path(p["manifest_path"]).parent
    print("\n==",p["name"],p["version"],"==",p["license"],p.get("repository") or "")
    files=[f for f in root.iterdir() if f.name.lower().startswith(('licen','copying','notice','authors'))]
    if not files: raise RuntimeError(f"No license file for {p['name']}")
    for f in sorted(files):
        if f.is_file(): print(f.name,"\n",f.read_text())

for notice in sorted((Path(__file__).resolve().parents[1] / 'desktop/fonts').glob('*-OFL.txt')):
    print("\n==", notice.stem.removesuffix("-OFL"), "· application fonts ==\n")
    print(notice.read_text())

print("\n== Qt 6 · dynamically linked system libraries, LGPL version 3 ==")
print("Copyright The Qt Company Ltd. and other contributors.")
for license_name in ('GPL', 'LGPL'):
    path = Path('/usr/share/common-licenses') / (license_name + '-3')
    if not path.is_file():
        path = Path('/usr/share/licenses/qt6-base') / (license_name + '-3.0-only.txt')
    print(path.read_text())

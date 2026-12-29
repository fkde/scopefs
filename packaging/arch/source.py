"""Write the reproducible source tarball for the Manjaro package."""
import contextlib
import gzip
import hashlib
import io
from pathlib import Path
import sys
import tarfile

root = Path(__file__).resolve().parents[2]
release = 'scopefs-0.1.0-34'
out = Path(sys.argv[1]) / (release + '.tar.gz')
inputs = ['Cargo.toml', 'Cargo.lock', 'Makefile', 'README.md', 'LICENSE', 'SECURITY.md', 'crates', 'desktop',
          'i18n', 'samba', 'scripts', 'tests', 'docs/*.1', 'docs/manjaro.md', 'docs/volumes.md',
          'docs/security.md', 'docs/ipc.md', 'docs/screenshots', 'docs/build.md', 'docs/release-v0.1.0.md',
          'docs/vm.md', 'debian/copyright',
          'debian/scopefs.scopefsd.user.service', 'packaging/arch/setup',
          'packaging/arch/test_setup.py',
          'packaging/arch/verify']
paths = []
for item in inputs:
    for source in root.glob(item):
        paths.extend(source.rglob('*') if source.is_dir() else [source])
# Verify the PKGBUILD checksum without leaving any release files on disk.
memory = io.BytesIO() if sys.argv[1] == '--checksum' else None
target = contextlib.nullcontext(memory) if memory is not None else out.open('wb')
with target as stream, gzip.GzipFile(filename='', fileobj=stream, mode='wb', mtime=0) as zipped:
    with tarfile.open(fileobj=zipped, mode='w') as archive:
        for path in sorted(paths):
            if (not path.is_file() or path.is_symlink() or '__pycache__' in path.parts
                    or path.name.startswith('.') or path.suffix in {'.pyc', '.user'}):
                continue
            info = archive.gettarinfo(str(path), str(Path(release) / path.relative_to(root)))
            info.uid = info.gid = info.mtime = 0
            info.uname = info.gname = 'root'
            info.mode = 0o755 if info.mode & 0o111 else 0o644
            with path.open('rb') as data:
                archive.addfile(info, data)

if memory is not None:
    print(hashlib.sha256(memory.getbuffer()).hexdigest())

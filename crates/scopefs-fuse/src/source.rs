use scopefs_core::*;
mod mount;
use mount::{check_mount, BTRFS};
use scopefs_policy::Policy;
use serde_json::{json, Value};
use std::{
    ffi::CString,
    fs::{self, File, Metadata},
    io,
    os::{
        fd::{AsRawFd, FromRawFd},
        unix::fs::MetadataExt,
    },
    path::Path,
    time::SystemTime,
};

pub(crate) type Io<T> = io::Result<T>;
pub(crate) fn errno(n: i32) -> io::Error {
    io::Error::from_raw_os_error(n)
}
pub(crate) fn syscall(n: i32) -> Io<()> {
    if n < 0 {
        Err(io::Error::last_os_error())
    } else {
        Ok(())
    }
}
const NO_XDEV: u64 = 1;
const NO_MAGICLINKS: u64 = 2;
const NO_SYMLINKS: u64 = 4;
const BENEATH: u64 = 8;
#[repr(C)]
struct How {
    flags: u64,
    mode: u64,
    resolve: u64,
}
fn open_path(fd: i32, s: &str, resolve: u64) -> Io<File> {
    let path = CString::new(s)?;
    let how = How {
        flags: (libc::O_PATH | libc::O_CLOEXEC) as u64,
        mode: 0,
        resolve: resolve | NO_SYMLINKS | NO_MAGICLINKS,
    };
    // The kernel copies the complete open_how. No object is opened for I/O here.
    let n = unsafe { libc::syscall(libc::SYS_openat2, fd, path.as_ptr(), &how, size_of::<How>()) };
    if n < 0 {
        return Err(io::Error::last_os_error());
    }
    Ok(unsafe { File::from_raw_fd(n as i32) })
}
pub fn supported() -> bool {
    open_path(libc::AT_FDCWD, ".", BENEATH | NO_XDEV).is_ok()
}
pub fn overlaps(a: &Path, b: &Path) -> bool {
    a.starts_with(b) || b.starts_with(a)
}
pub struct Source(File);
pub fn identity(m: &Metadata) -> (u64, u64) {
    (m.dev(), m.ino())
}
/// Recognizes an object without keeping a descriptor for it. The birth time
/// also reveals a new file that received a recycled inode number.
#[derive(Clone, Copy, PartialEq)]
pub(crate) struct Stamp((u64, u64), Option<SystemTime>);
impl Stamp {
    pub(crate) fn of(m: &Metadata) -> Self {
        Self(identity(m), m.created().ok())
    }
}
pub(crate) fn regular(m: &Metadata) -> bool {
    m.is_file() && m.nlink() == 1
}
pub(crate) fn proc_fd(f: &File) -> String {
    format!("/proc/self/fd/{}", f.as_raw_fd())
}
impl Source {
    pub fn open(path: &str, rt: &Path, data: &Path) -> Result<Self> {
        let p = Path::new(path);
        VPath::new(path)?;
        if path == "/"
            || [
                rt,
                data,
                Path::new("/proc"),
                Path::new("/sys"),
                Path::new("/dev"),
                Path::new("/run"),
            ]
            .iter()
            .any(|q| overlaps(p, q))
        {
            return Err(invalid("System-, Daten- und Laufzeitpfade sind gesperrt"));
        }
        let root = open_path(libc::AT_FDCWD, path, 0).map_err(|e| {
            err(
                "SOURCE",
                format!("Quelle mit openat2 ohne Links nicht erreichbar: {e}"),
            )
        })?;
        if !root.metadata()?.is_dir() {
            return Err(invalid("Kein Quellordner"));
        }
        let mut st = std::mem::MaybeUninit::<libc::statfs>::uninit();
        syscall(unsafe { libc::fstatfs(root.as_raw_fd(), st.as_mut_ptr()) })?;
        // ext, btrfs, XFS, tmpfs, overlayfs, f2fs, ZFS. Reject unknown, network and FUSE filesystems.
        let kind = unsafe { st.assume_init() }.f_type as u64;
        if !matches!(
            kind,
            0xef53 | BTRFS | 0x58465342 | 0x01021994 | 0x794c7630 | 0xf2f52010 | 0x2fc12fc1
        ) {
            return Err(invalid("Kein unterstütztes lokales Dateisystem"));
        }
        check_mount(&root, p, kind)?;
        let src = Self(root);
        src.probe(&VPath::root())?;
        Ok(src)
    }
    pub fn key(&self) -> Io<(u64, u64)> {
        Ok(identity(&self.0.metadata()?))
    }
    pub(crate) fn raw(&self, p: &VPath) -> Io<File> {
        let name = if p.path() == "/" { "." } else { p.relative() };
        open_path(self.0.as_raw_fd(), name, BENEATH | NO_XDEV)
    }
    pub(crate) fn probe(&self, p: &VPath) -> Io<(File, Metadata)> {
        let f = self.raw(p).map_err(|e| match e.raw_os_error() {
            Some(libc::EXDEV | libc::ELOOP | libc::ENOTDIR) => errno(libc::ENOENT),
            _ => e,
        })?;
        let m = f.metadata()?;
        if !(m.is_dir() || regular(&m)) {
            return Err(errno(libc::ENOENT));
        }
        Ok((f, m))
    }
    pub(crate) fn names(
        &self,
        p: &VPath,
        limit: usize,
        check: impl Fn() -> Io<()>,
    ) -> Io<(Vec<String>, usize, crate::Reservation<'static>)> {
        let (f, meta) = self.probe(p)?;
        if !meta.is_dir() {
            return Err(errno(libc::ENOTDIR));
        }
        let mut names = vec![];
        let mut bytes = crate::budget::DIRECTORY_BYTES.reserve(0)?;
        let mut skipped = 0;
        for entry in fs::read_dir(proc_fd(&f))? {
            check()?;
            match entry?.file_name().into_string() {
                Ok(s) => {
                    // Account for vector capacity and allocator overhead too.
                    bytes
                        .grow(s.capacity() + 2 * size_of::<String>() + 16)
                        .map_err(|_| errno(libc::ENOMEM))?;
                    if bytes.size() > limit {
                        return Err(errno(libc::ENOMEM));
                    }
                    names.push(s)
                }
                Err(_) => skipped += 1,
            }
        }
        names.sort_unstable();
        Ok((names, skipped, bytes))
    }
    pub fn list(
        &self,
        policy: &Policy,
        p: &VPath,
        preview: bool,
        offset: usize,
        limit: usize,
    ) -> Result<Value> {
        let here = policy.evaluate(p);
        if preview && !here[V].allowed {
            return Ok(json!({"entries":[],"skipped":0}));
        }
        let mut entries = vec![];
        let mut skipped = 0;
        let mut next = None;
        if !preview || here[R].allowed {
            let (names, n, _bytes) = self.names(p, usize::MAX, || Ok(()))?;
            skipped = n;
            let mut bytes = 0;
            for (i, name) in names.into_iter().enumerate().skip(offset) {
                let Ok(child) = p.child(&name) else {
                    skipped += 1;
                    continue;
                };
                let ds = policy.evaluate(&child);
                if preview && !ds[V].allowed {
                    continue;
                }
                let Ok((_, meta)) = self.probe(&child) else {
                    skipped += 1;
                    continue;
                };
                let row = json!({"name":name,"dir":meta.is_dir(),"rights":ds});
                bytes += row.to_string().len();
                if entries.len() >= limit.clamp(1, 200) || bytes > 800_000 {
                    next = Some(i);
                    break;
                }
                entries.push(row);
            }
        }
        Ok(
            json!({"rights":here,"entries":entries,"next":next,"skipped":skipped,"host_permissions_checked":false}),
        )
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    #[ignore = "requires Linux openat2; run in the VM"]
    fn confined() {
        let tmp = tempfile::tempdir().unwrap();
        let d = tmp.path().join("tree");
        fs::create_dir(&d).unwrap();
        let outside = tmp.path().join("out");
        fs::write(&outside, "x").unwrap();
        std::os::unix::fs::symlink(&outside, d.join("link")).unwrap();
        fs::hard_link(&outside, d.join("hard")).unwrap();
        let src =
            Source::open(d.to_str().unwrap(), Path::new("/runtime"), Path::new("/db")).unwrap();
        for s in ["/link", "/hard"] {
            assert_eq!(
                src.probe(&VPath::new(s).unwrap())
                    .unwrap_err()
                    .raw_os_error(),
                Some(libc::ENOENT)
            )
        }
        assert!(Source::open(d.to_str().unwrap(), &d.join("runtime"), Path::new("/db")).is_err());
    }
}

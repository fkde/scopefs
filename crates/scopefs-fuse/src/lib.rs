mod budget;
mod source;
use budget::Reservation;
use fuser::*;
use libc::{EACCES, EBADF, EINVAL, EISDIR, EMFILE, ENOENT, EROFS, ESTALE};
use scopefs_core::{Mode, VPath, C, D, R, V, W};
use scopefs_policy::Policy;
pub use source::*;
use std::{
    collections::{HashMap, VecDeque},
    ffi::{CString, OsStr},
    fs::{self, File, Metadata, OpenOptions, Permissions},
    os::{
        fd::{AsRawFd, FromRawFd},
        unix::fs::{FileExt, MetadataExt, PermissionsExt},
    },
    sync::{
        atomic::{AtomicBool, AtomicUsize, Ordering},
        Arc, Mutex,
    },
    time::{Duration, Instant, SystemTime},
};
const TTL: Duration = Duration::ZERO;
const DIRECT_IO: u32 = 1;
#[derive(Default)]
pub struct Gate {
    blocked: AtomicBool,
    running: Mutex<()>,
    handles: AtomicUsize,
    activity: Activity,
}
// Only operation counts, never paths, identities, payloads or credentials.
// This diagnostic is deliberately lossy so readers cannot delay a FUSE reply.
#[derive(Default)]
struct Activity {
    enabled: AtomicBool,
    dropped: AtomicUsize,
    totals: Mutex<[usize; 7]>,
}

impl Gate {
    pub fn activity(&self, enable: Option<bool>) -> serde_json::Value {
        let a = &self.activity;
        let mut totals = a.totals.lock().unwrap();
        if let Some(on) = enable {
            if !on {
                *totals = [0; 7];
                a.dropped.store(0, Ordering::Relaxed);
            }
            a.enabled.store(on, Ordering::Release);
        }
        let [read, write, create, remove, rename, metadata, failed] = *totals;
        serde_json::json!({"enabled":a.enabled.load(Ordering::Acquire),"read":read,"write":write,
           "create":create,"remove":remove,"rename":rename,"metadata":metadata,"failed":failed,
           "dropped":a.dropped.load(Ordering::Relaxed)})
    }
    fn count(&self, operation: usize, ok: bool) {
        let a = &self.activity;
        if !a.enabled.load(Ordering::Relaxed) {
            return;
        }
        if let Ok(mut totals) = a.totals.try_lock() {
            if a.enabled.load(Ordering::Acquire) {
                let item = &mut totals[if ok { operation } else { 6 }];
                *item = item.saturating_add(1);
            }
        } else {
            a.dropped.fetch_add(1, Ordering::Relaxed);
        }
    }

    pub fn block(&self) {
        self.blocked.store(true, Ordering::SeqCst)
    }
    pub fn drained(&self) -> bool {
        self.running.try_lock().is_ok()
    }
    pub fn busy(&self) -> bool {
        self.handles.load(Ordering::Acquire) > 0
    }
    fn check(&self) -> Io<()> {
        if self.blocked.load(Ordering::SeqCst) {
            Err(errno(EACCES))
        } else {
            Ok(())
        }
    }
}
// The kernel may remember every visited file until memory runs low. A node
// must therefore never hold a descriptor, only open handles do.
struct Node {
    path: VPath,
    stamp: Stamp,
    refs: u64,
    open: usize,
    created: bool,
    // The policy of a view never changes, so neither do these.
    rights: Rights,
}
type Rights = [bool; 5];
// A freshly resolved object, confirmed to be the one the kernel refers to.
struct Seen<'a> {
    path: &'a VPath,
    rights: Rights,
    file: File,
    meta: Metadata,
}
enum Handle {
    Data(File, i32, (u64, u64)),
    Dir(Vec<String>, Reservation<'static>),
}
struct OpenHandle(u64, Handle, #[allow(dead_code)] Reservation<'static>);
// Proof of creation is local to this view and the exact directory entry.
// Pin only a small, budgeted set of newly created candidates, never lookups.
struct Candidate {
    path: VPath,
    file: File,
    _permit: Reservation<'static>,
    _pin: Reservation<'static>,
}

// Clients cannot chmod, so a new file adopts the mode of the one it replaces.
// macOS and many editors remove or rename the old file shortly before.
#[derive(Clone)]
struct Former {
    path: VPath,
    owner: (u32, u32),
    mode: u32,
    left: Instant,
}
const SAVE_WINDOW: Duration = Duration::from_secs(30);
impl Former {
    fn of(path: &VPath, file: &File, m: &Metadata) -> Option<Self> {
        // With an ACL the group bits have a different meaning.
        (regular(m) && without_acl(file)).then(|| Self {
            path: path.clone(),
            owner: (m.uid(), m.gid()),
            mode: m.mode() & 0o777,
            left: Instant::now(),
        })
    }
    fn mode_for(&self, file: &File, m: &Metadata) -> Option<u32> {
        (m.mode() & 0o7777 == 0o600 && (m.uid(), m.gid()) == self.owner && without_acl(file))
            .then_some(self.mode)
    }
}

fn timestamp(value: Option<TimeOrNow>) -> Io<libc::timespec> {
    let tv_nsec = match value {
        None => libc::UTIME_OMIT,
        Some(TimeOrNow::Now) => libc::UTIME_NOW,
        Some(TimeOrNow::SpecificTime(_)) => return Err(errno(EACCES)),
    };
    Ok(libc::timespec { tv_sec: 0, tv_nsec })
}
// fuser dispatches serially per Session. The gate stays held through the reply.
pub struct View {
    source: Source,
    policy: Policy,
    gate: Arc<Gate>,
    next: u64,
    nodes: HashMap<u64, Node>,
    by_path: HashMap<VPath, u64>,
    handles: HashMap<u64, OpenHandle>,
    max_handles: usize,
    listed: usize,
    buffer: Vec<u8>,
    candidates: VecDeque<Candidate>,
    former: VecDeque<Former>,
}
fn number(e: std::io::Error) -> i32 {
    e.raw_os_error().unwrap_or(libc::EIO)
}
// A client must not use up the descriptors needed to revoke its access.
fn max_handles() -> usize {
    let mut limit = libc::rlimit {
        rlim_cur: 0,
        rlim_max: 0,
    };
    unsafe { libc::getrlimit(libc::RLIMIT_NOFILE, &mut limit) };
    (limit.rlim_cur / 64).clamp(64, 4096) as usize
}
fn segment(s: &OsStr) -> Io<(&str, CString)> {
    let s = s
        .to_str()
        .filter(|n| VPath::valid_name(n))
        .ok_or(errno(ENOENT))?;
    Ok((s, CString::new(s)?))
}
fn kind(m: &Metadata) -> FileType {
    if m.is_dir() {
        FileType::Directory
    } else {
        FileType::RegularFile
    }
}
fn attr(ino: u64, m: &Metadata) -> FileAttr {
    let time = m.modified().unwrap_or(SystemTime::UNIX_EPOCH);
    FileAttr {
        ino,
        size: if m.is_file() { m.len() } else { 0 },
        blocks: 0,
        atime: time,
        mtime: time,
        ctime: time,
        crtime: time,
        kind: kind(m),
        perm: if m.is_dir() { 0o700 } else { 0o600 },
        nlink: 1,
        uid: unsafe { libc::getuid() },
        gid: unsafe { libc::getgid() },
        rdev: 0,
        blksize: 4096,
        flags: 0,
    }
}
fn without_acl(f: &File) -> bool {
    let Ok(path) = CString::new(proc_fd(f)) else {
        return false;
    };
    let name = c"system.posix_acl_access".as_ptr();
    let size = unsafe { libc::getxattr(path.as_ptr(), name, std::ptr::null_mut(), 0) };
    let e = std::io::Error::last_os_error().raw_os_error();
    size < 0 && matches!(e, Some(libc::ENODATA | libc::EOPNOTSUPP))
}
impl View {
    pub fn new(source: Source, policy: Policy, gate: Arc<Gate>) -> Io<Self> {
        let root = VPath::root();
        let stamp = Stamp::of(&source.probe(&root)?.1);
        let rights = policy.evaluate(&root).map(|d| d.allowed);
        Ok(Self {
            source,
            policy,
            gate,
            next: 2,
            nodes: HashMap::from([(
                1,
                Node {
                    path: root,
                    stamp,
                    refs: 1,
                    open: 0,
                    created: false,
                    rights,
                },
            )]),
            by_path: HashMap::from([(VPath::root(), 1)]),
            handles: HashMap::new(),
            max_handles: max_handles(),
            listed: 0,
            buffer: Vec::new(),
            candidates: VecDeque::new(),
            former: VecDeque::new(),
        })
    }
    fn alloc(&mut self) -> u64 {
        let n = self.next;
        self.next += 1;
        n
    }
    fn check(&self, granted: Rights, needed: &[usize]) -> Io<()> {
        self.gate.check()?;
        if !granted[V] {
            return Err(errno(ENOENT));
        }
        if self.policy.mode == Mode::ReadOnly && needed.iter().any(|r| *r >= W) {
            return Err(errno(EROFS));
        }
        if needed.iter().any(|&r| !granted[r]) {
            return Err(errno(EACCES));
        }
        Ok(())
    }
    // Only for an entry of a directory that current() has just confirmed.
    fn rights_below(&self, p: &VPath) -> Rights {
        match self.by_path.get(p).and_then(|i| self.nodes.get(i)) {
            Some(known) => known.rights,
            None => self.policy.evaluate_child(p).map(|d| d.allowed),
        }
    }
    fn current(&self, ino: u64, rights: &[usize]) -> Io<Seen<'_>> {
        let n = self.nodes.get(&ino).ok_or(errno(ESTALE))?;
        self.check(n.rights, rights)?;
        let (file, meta) = self.source.probe(&n.path)?;
        if Stamp::of(&meta) != n.stamp {
            return Err(errno(ESTALE));
        }
        Ok(Seen {
            path: &n.path,
            rights: n.rights,
            file,
            meta,
        })
    }
    fn child(&self, parent: u64, name: &OsStr) -> Io<(VPath, Rights)> {
        let n = self.current(parent, &[])?;
        if !n.meta.is_dir() {
            return Err(errno(libc::ENOTDIR));
        }
        let p = n.path.child(segment(name)?.0).map_err(|_| errno(ENOENT))?;
        let rights = self.rights_below(&p);
        self.check(rights, &[])?;
        Ok((p, rights))
    }
    fn check_known(&self, p: &VPath) -> Io<()> {
        if let Some(i) = self.by_path.get(p) {
            self.current(*i, &[])?;
        }
        Ok(())
    }
    fn invalidate(&mut self, p: &VPath) {
        self.candidates.retain(|c| &c.path != p);
        if let Some(i) = self.by_path.remove(p) {
            self.nodes.remove(&i);
        }
    }
    fn lookup_path(&mut self, p: VPath, rights: Rights) -> Io<FileAttr> {
        let (_, m) = self.source.probe(&p)?;
        let stamp = Stamp::of(&m);
        if let Some(&i) = self.by_path.get(&p) {
            let n = self.nodes.get_mut(&i).ok_or(errno(ESTALE))?;
            if stamp == n.stamp {
                n.refs += 1;
                return Ok(attr(i, &m));
            }
            // An editor can atomically replace a file before the kernel forgets
            // its old node. A fresh lookup gets a fresh ID. Retire the old ID
            // so existing handles cannot follow the path to the replacement.
            self.invalidate(&p);
            self.remember(&p, None);
        }
        let ino = self.alloc();
        self.by_path.insert(p.clone(), ino);
        self.nodes.insert(
            ino,
            Node {
                path: p,
                stamp,
                refs: 1,
                open: 0,
                created: false,
                rights,
            },
        );
        Ok(attr(ino, &m))
    }
    // Check before creating or truncating anything on behalf of the client.
    fn room(&self) -> Io<Reservation<'static>> {
        if self.handles.len() < self.max_handles {
            budget::handles().reserve(1)
        } else {
            Err(errno(EMFILE))
        }
    }
    fn handle(&mut self, ino: u64, v: Handle, permit: Reservation<'static>) -> u64 {
        let id = self.alloc();
        if let Handle::Dir(_, bytes) = &v {
            self.listed += bytes.size();
        }
        if let Some(n) = self.nodes.get_mut(&ino) {
            n.open += 1;
        }
        self.handles.insert(id, OpenHandle(ino, v, permit));
        self.gate.handles.fetch_add(1, Ordering::Release);
        id
    }
    fn close(&mut self, ino: u64, fh: u64) -> Io<()> {
        if self.handles.get(&fh).is_none_or(|h| h.0 != ino) {
            return Err(errno(EBADF));
        }
        if let Some(OpenHandle(_, Handle::Dir(_, bytes), _)) = self.handles.remove(&fh) {
            self.listed -= bytes.size();
        }
        self.gate.handles.fetch_sub(1, Ordering::Release);
        // An unlinked or replaced file has already lost its node.
        if let Some(n) = self.nodes.get_mut(&ino) {
            n.open -= 1;
        }
        self.prune(ino);
        Ok(())
    }
    fn prune(&mut self, i: u64) {
        if i != 1
            && self
                .nodes
                .get(&i)
                .is_some_and(|n| n.refs == 0 && n.open == 0)
        {
            if let Some(n) = self.nodes.remove(&i) {
                self.by_path.remove(&n.path);
            }
        }
    }
    fn file(&self, i: u64, h: u64, rights: &[usize]) -> Io<&File> {
        let n = self.current(i, rights)?;
        if let Some(OpenHandle(ino, Handle::Data(f, mode, object), _)) = self.handles.get(&h) {
            if i == *ino
                && !(*mode == libc::O_RDONLY && rights.contains(&W)
                    || *mode == libc::O_WRONLY && rights.contains(&R))
                && *object == identity(&n.meta)
            {
                return Ok(f);
            }
        }
        Err(errno(EBADF))
    }
    fn access_mode(&self, granted: Rights, flags: i32) -> Io<i32> {
        let mode = flags & libc::O_ACCMODE;
        match mode {
            libc::O_RDONLY => self.check(granted, &[R])?,
            libc::O_WRONLY => self.check(granted, &[W])?,
            libc::O_RDWR => self.check(granted, &[W, R])?,
            _ => return Err(errno(EINVAL)),
        }
        if flags & libc::O_TRUNC != 0 {
            self.check(granted, &[W])?;
            if mode == libc::O_RDONLY {
                return Err(errno(EACCES));
            }
        }
        Ok(mode)
    }
    fn reopen(&self, node: &Seen, flags: i32) -> Io<File> {
        if !regular(&node.meta) {
            return Err(errno(EISDIR));
        }
        let mode = self.access_mode(node.rights, flags)?;
        // Reopen our held, verified regular object. Never pass caller-supplied flags through.
        let f = OpenOptions::new()
            .read(mode != libc::O_WRONLY)
            .write(mode != libc::O_RDONLY)
            .open(proc_fd(&node.file))?;
        let m = f.metadata()?;
        if !regular(&m) || identity(&m) != identity(&node.meta) {
            return Err(errno(ESTALE));
        }
        if flags & libc::O_TRUNC != 0 {
            f.set_len(0)?
        }
        Ok(f)
    }
    fn create_at(&mut self, parent: u64, name: &OsStr, flags: Option<i32>) -> Io<(FileAttr, u64)> {
        let (p, rights) = self.child(parent, name)?;
        self.check(rights, &[C])?;
        let permit = flags.map(|_| self.room()).transpose()?;
        let dir = self.current(parent, &[C])?.file;
        match self.source.raw(&p) {
            Ok(existing) => {
                let m = existing.metadata()?;
                return Err(errno(if m.is_dir() || regular(&m) {
                    libc::EEXIST
                } else {
                    ENOENT
                }));
            }
            Err(e) if e.raw_os_error() == Some(ENOENT) => {}
            Err(_) => return Err(errno(ENOENT)),
        }
        if self.by_path.contains_key(&p) {
            return Err(errno(ESTALE));
        }

        let (_, name) = segment(name)?;
        let mut file = None;
        if let Some(flags) = flags {
            let mode = self.access_mode(rights, flags)?;
            let fd = unsafe {
                libc::openat(
                    dir.as_raw_fd(),
                    name.as_ptr(),
                    mode | libc::O_CLOEXEC | libc::O_EXCL | libc::O_NOFOLLOW | libc::O_CREAT,
                    0o600,
                )
            };
            syscall(fd)?;
            file = Some((unsafe { File::from_raw_fd(fd) }, mode))
        } else {
            syscall(unsafe { libc::mkdirat(dir.as_raw_fd(), name.as_ptr(), 0o700) })?
        }
        // The owner may have removed an earlier candidate of the same name.
        self.candidates.retain(|c| c.path != p);
        let a = self.lookup_path(p.clone(), rights)?;
        let h = if let (Some((f, mode)), Some(permit)) = (file, permit) {
            let object = identity(&f.metadata()?);
            if object != identity(&self.current(a.ino, &[])?.meta) {
                return Err(errno(ESTALE));
            }
            if let Some(n) = self.nodes.get_mut(&a.ino) {
                n.created = true;
            }
            if let Some(mode) = self
                .recall(&p)
                .and_then(|o| o.mode_for(&f, &f.metadata().ok()?))
            {
                // Without it the new file merely stays private.
                let _ = f.set_permissions(Permissions::from_mode(mode));
            }
            if mode != libc::O_RDONLY
                && self.check(rights, &[R, W, C]).is_ok()
                && (self.check(rights, &[D]).is_err() || self.current(parent, &[D]).is_err())
            {
                if self.candidates.len() >= 16 {
                    self.candidates.pop_front();
                }
                if let (Ok(token), Ok(pin_permit)) =
                    (budget::handles().reserve(1), budget::pins().reserve(1))
                {
                    if let Ok(pin) = f.try_clone() {
                        self.candidates.push_back(Candidate {
                            path: p,
                            file: pin,
                            _permit: token,
                            _pin: pin_permit,
                        });
                    }
                }
            }
            self.handle(a.ino, Handle::Data(f, mode, object), permit)
        } else {
            0
        };
        Ok((a, h))
    }
    fn remove(&mut self, parent: u64, name: &OsStr, dir: bool) -> Io<()> {
        let (p, rights) = self.child(parent, name)?;
        let (f, meta) = self.source.probe(&p)?;
        self.check(rights, &[D])?;
        self.check_known(&p)?;
        if meta.is_dir() != dir {
            return Err(errno(if dir { libc::ENOTDIR } else { EISDIR }));
        }
        let old = Former::of(&p, &f, &meta);
        let folder = self.current(parent, &[D])?.file;
        syscall(unsafe {
            libc::unlinkat(
                folder.as_raw_fd(),
                segment(name)?.1.as_ptr(),
                if dir { libc::AT_REMOVEDIR } else { 0 },
            )
        })?;
        self.invalidate(&p);
        self.remember(&p, old);
        Ok(())
    }
    fn recall(&self, p: &VPath) -> Option<&Former> {
        self.former
            .iter()
            .find(|o| &o.path == p && o.left.elapsed() < SAVE_WINDOW)
    }
    fn remember(&mut self, p: &VPath, old: Option<Former>) {
        self.former.retain(|o| &o.path != p);
        // New files are private anyway. Keep the few entries for other modes.
        if let Some(old) = old.filter(|o| o.mode != 0o600) {
            if self.former.len() >= 16 {
                self.former.pop_front();
            }
            self.former.push_back(old);
        }
    }
    fn move_file(
        &mut self,
        parent: u64,
        name: &OsStr,
        newparent: u64,
        new: &OsStr,
        flags: u32,
    ) -> Io<()> {
        if flags & !libc::RENAME_NOREPLACE != 0 {
            return Err(errno(EACCES));
        }
        let (a, a_rights) = self.child(parent, name)?;
        let (b, b_rights) = self.child(newparent, new)?;
        self.check_known(&a)?;
        self.check_known(&b)?;
        let (src, src_meta) = self.source.probe(&a)?;
        if !regular(&src_meta) || a == b {
            return Err(errno(EACCES));
        }
        self.check(a_rights, &[R, W])?;
        self.check(b_rights, &[C, W])?;
        let from = self.current(parent, &[])?;
        let to = self.current(newparent, &[C])?;
        let can_remove = a_rights[D] && from.rights[D];
        let mut former = None;
        let mut restore = None;
        // An unsupported or hidden object is never treated as an absent destination.
        let flags = match self.source.raw(&b) {
            Ok(dst) => {
                let dst_meta = dst.metadata()?;
                if !regular(&dst_meta) {
                    return Err(errno(ENOENT));
                }
                if !(can_remove && b_rights[D] && to.rights[D]) {
                    // A save without delete permission consumes only a newly
                    // created sibling, never an arbitrary existing source.
                    if parent != newparent || flags != 0 {
                        return Err(errno(EACCES));
                    }
                    self.check(a_rights, &[C])?;
                    self.check(b_rights, &[R])?;
                    let origin = self
                        .candidates
                        .iter()
                        .find(|c| c.path == a)
                        .ok_or(errno(EACCES))?;
                    let destination = self.reopen(
                        &Seen {
                            path: &b,
                            rights: b_rights,
                            file: dst,
                            meta: dst_meta,
                        },
                        libc::O_WRONLY,
                    )?;
                    let old = destination.metadata()?;
                    let mode = old.mode() & 0o7777;
                    if identity(&origin.file.metadata()?) != identity(&src_meta)
                        || src_meta.uid() != old.uid()
                        || src_meta.gid() != old.gid()
                        || old.uid() != unsafe { libc::getuid() }
                        || src_meta.mode() & 0o7777 != 0o600
                        || mode & !0o666 != 0
                        || mode & 0o600 != 0o600
                        || [&origin.file, &destination].iter().any(|f| unsafe {
                            libc::flistxattr(f.as_raw_fd(), std::ptr::null_mut(), 0) != 0
                        })
                    {
                        return Err(errno(EACCES));
                    }
                    if mode != 0o600 {
                        restore = Some((origin.file.try_clone()?, mode));
                    }
                } else {
                    former = Former::of(&b, &dst, &dst_meta);
                }
                flags
            }
            Err(e) if e.raw_os_error() == Some(ENOENT) && can_remove => {
                former = self.recall(&b).cloned();
                libc::RENAME_NOREPLACE
            }
            Err(e) if e.raw_os_error() == Some(ENOENT) => return Err(errno(EACCES)),
            Err(_) => return Err(errno(ENOENT)),
        };
        let old = Former::of(&a, &src, &src_meta);
        // Any other source keeps its own mode, as with a regular rename.
        let node = self.by_path.get(&a).and_then(|i| self.nodes.get(i));
        if node.is_some_and(|n| n.created && n.stamp == Stamp::of(&src_meta)) {
            if let Some(mode) = former.and_then(|o| o.mode_for(&src, &src_meta)) {
                restore = Some((src, mode));
            }
        }
        self.gate.check()?;
        syscall(unsafe {
            libc::renameat2(
                from.file.as_raw_fd(),
                segment(name)?.1.as_ptr(),
                to.file.as_raw_fd(),
                segment(new)?.1.as_ptr(),
                flags,
            )
        })?;
        self.invalidate(&a);
        self.invalidate(&b);
        self.remember(&a, old);
        self.remember(&b, None);
        // Keep the new inode private until the successful atomic rename.
        // On error the content has been replaced but remains owner-only.
        if let Some((file, mode)) = restore {
            // Unlike fchmod this also accepts a verified O_PATH descriptor.
            fs::set_permissions(proc_fd(&file), Permissions::from_mode(mode))?;
        }
        Ok(())
    }
}
// Closing stays possible after a revocation, unlike every other operation.
fn closed(result: Io<()>, reply: ReplyEmpty) {
    match result {
        Ok(()) => reply.ok(),
        Err(e) => reply.error(number(e)),
    }
}
macro_rules! op {
    ($s:ident,$reply:ident,$body:expr, $value:pat => $send:expr) => {
        op!($s,$reply,$body,$value=>$send,None)
    };
    ($s:ident,$reply:ident,$body:expr, $value:pat => $send:expr,$counter:expr) => {{
        let gate = $s.gate.clone();
        let Ok(_lock) = gate.running.lock() else {
            return $reply.error(libc::EIO);
        };
        let result=gate.check().and_then(|_| $body);
        if let Some(which)=$counter {gate.count(which,result.is_ok());}
        match result {
            Ok($value) => $send,
            Err(e) => $reply.error(number(e)),
        }
    }};
}
impl Filesystem for View {
    fn init(&mut self, _: &Request, config: &mut KernelConfig) -> std::result::Result<(), i32> {
        // Check the requested access mode and O_TRUNC together before changing data.
        config
            .add_capabilities(consts::FUSE_ATOMIC_O_TRUNC)
            .map_err(|_| libc::ENOTSUP)
    }

    fn lookup(&mut self, _: &Request, parent: u64, name: &OsStr, r: ReplyEntry) {
        op!(self,r,{let (p,rights)=self.child(parent,name)?;self.lookup_path(p,rights)},a=>r.entry(&TTL,&a,0))
    }
    fn forget(&mut self, _: &Request, i: u64, n: u64) {
        if let Some(node) = self.nodes.get_mut(&i) {
            node.refs = node.refs.saturating_sub(n)
        }
        self.prune(i)
    }
    fn getattr(&mut self, _: &Request, i: u64, _: Option<u64>, r: ReplyAttr) {
        op!(self,r,Ok(self.current(i,&[])?.meta),m=>r.attr(&TTL,&attr(i,&m)))
    }
    fn statfs(&mut self, _: &Request, _: u64, r: ReplyStatfs) {
        // SMB clients consult available capacity before saving. Use the
        // verified root and omit inode counts and privileged reserved space.
        op!(self, r, {
            let root = self.current(1, &[V])?;
            let mut stats = std::mem::MaybeUninit::uninit();
            syscall(unsafe { libc::fstatvfs(root.file.as_raw_fd(), stats.as_mut_ptr()) })?;
            Ok(unsafe { stats.assume_init() })
        }, s => r.statfs(s.f_blocks, s.f_bavail, s.f_bavail, 0, 0, s.f_bsize as u32,
                         255, s.f_frsize as u32))
    }
    fn access(&mut self, _: &Request, i: u64, mask: i32, r: ReplyEmpty) {
        op!(self,r,{
 let n=self.current(i,&[])?;
 if mask&libc::X_OK!=0&&!n.meta.is_dir(){return Err(errno(EACCES))}
 if mask&libc::R_OK!=0{self.check(n.rights,&[R])?}
 if mask&libc::W_OK!=0{self.check(n.rights,&[W])?}
 Ok(())
 },()=>r.ok())
    }
    fn setattr(
        &mut self,
        _: &Request,
        i: u64,
        mode: Option<u32>,
        uid: Option<u32>,
        gid: Option<u32>,
        size: Option<u64>,
        at: Option<TimeOrNow>,
        mt: Option<TimeOrNow>,
        ct: Option<SystemTime>,
        fh: Option<u64>,
        cr: Option<SystemTime>,
        ch: Option<SystemTime>,
        bk: Option<SystemTime>,
        flags: Option<u32>,
        r: ReplyAttr,
    ) {
        op!(self,r,{
 let n=self.current(i,&[W])?;
 if mode.is_some()||uid.is_some()||gid.is_some()||ct.is_some()||cr.is_some()||ch.is_some()||bk.is_some()||flags.is_some() || !regular(&n.meta){return Err(errno(EACCES))}
 let time_change = at.is_some() || mt.is_some();
 if time_change == size.is_some() {return Err(errno(EACCES))}
 let times = [timestamp(at)?,timestamp(mt)?];
 let reopened;
 let file = if let Some(h)=fh {self.file(i,h,&[W])?} else {
     reopened = self.reopen(&n,libc::O_WRONLY)?;
     &reopened
 };
 if let Some(len)=size {file.set_len(len)?} else {
     syscall(unsafe {libc::futimens(file.as_raw_fd(),times.as_ptr())})?;
 }
 n.file.metadata()
 },m=>r.attr(&TTL,&attr(i,&m)),Some(5))
    }
    fn open(&mut self, _: &Request, i: u64, flags: i32, r: ReplyOpen) {
        op!(self,r,{
 let permit=self.room()?;let n=self.current(i,&[])?;let f=self.reopen(&n,flags)?;let object=identity(&n.meta);
 Ok(self.handle(i,Handle::Data(f,flags&libc::O_ACCMODE,object),permit))
 },h=>r.opened(h,DIRECT_IO))
    }
    fn read(
        &mut self,
        _: &Request,
        i: u64,
        h: u64,
        off: i64,
        size: u32,
        _: i32,
        _: Option<u64>,
        r: ReplyData,
    ) {
        // Requests are serial. Clearing a new buffer for each of them costs
        // more than the read itself. Only bytes read just now are returned.
        let mut b = std::mem::take(&mut self.buffer);
        op!(self,r,{
 if b.len()<size as usize{b.resize(size as usize,0)}
 self.file(i,h,&[R])?.read_at(&mut b[..size as usize],off.try_into().map_err(|_|errno(EINVAL))?)
 },n=>r.data(&b[..n]),Some(0));
        self.buffer = b;
    }
    fn write(
        &mut self,
        _: &Request,
        i: u64,
        h: u64,
        off: i64,
        b: &[u8],
        _: u32,
        _: i32,
        _: Option<u64>,
        r: ReplyWrite,
    ) {
        op!(self,r,self.file(i,h,&[W])?.write_at(b,off.try_into().map_err(|_|errno(EINVAL))?),n=>r.written(n as u32),Some(1))
    }
    fn release(
        &mut self,
        _: &Request,
        i: u64,
        h: u64,
        _: i32,
        _: Option<u64>,
        _: bool,
        r: ReplyEmpty,
    ) {
        closed(self.close(i, h), r)
    }
    fn flush(&mut self, _: &Request, i: u64, h: u64, _: u64, r: ReplyEmpty) {
        op!(self,r,{let f=self.file(i,h,&[])?;let fd=unsafe{libc::dup(f.as_raw_fd())};syscall(fd)?;syscall(unsafe{libc::close(fd)})},()=>r.ok())
    }
    fn fsync(&mut self, _: &Request, i: u64, h: u64, data: bool, r: ReplyEmpty) {
        op!(self,r,{let f=self.file(i,h,&[])?;if data{f.sync_data()}else{f.sync_all()}},()=>r.ok())
    }
    fn opendir(&mut self, _: &Request, i: u64, _: i32, r: ReplyOpen) {
        op!(self,r,{
 let permit=self.room()?;
 let n=self.current(i,&[R])?;
 let room=budget::VIEW_DIRECTORY_BYTES.saturating_sub(self.listed);
 let (names,_,bytes)=self.source.names(n.path, room, || self.gate.check())?;
 Ok(self.handle(i,Handle::Dir(names,bytes),permit))
 },h=>r.opened(h,0))
    }
    fn readdir(&mut self, _: &Request, i: u64, h: u64, off: i64, mut r: ReplyDirectory) {
        op!(self,r,{
 let n=self.current(i,&[R])?;
 let Some(OpenHandle(ino,Handle::Dir(names,_),_))=self.handles.get(&h)else{return Err(errno(EBADF))};
 if i!=*ino||off<0{return Err(errno(EINVAL))}
 for (index,name) in names.iter().enumerate().skip(off as usize){
 self.gate.check()?;let Ok(p)=n.path.child(name)else{continue};if !self.rights_below(&p)[V]{continue}
 if let Ok((_,m))=self.source.probe(&p){let ino=self.by_path.get(&p).copied().unwrap_or(u64::MAX);
 if r.add(ino,(index+1)as i64,kind(&m),name){break}}
 }Ok(())
 },()=>r.ok())
    }
    fn releasedir(&mut self, _: &Request, i: u64, h: u64, _: i32, r: ReplyEmpty) {
        closed(self.close(i, h), r)
    }
    fn create(
        &mut self,
        _: &Request,
        parent: u64,
        name: &OsStr,
        _: u32,
        _: u32,
        flags: i32,
        r: ReplyCreate,
    ) {
        op!(self,r,self.create_at(parent,name,Some(flags)),(a,h)=>r.created(&TTL,&a,0,h,DIRECT_IO),Some(2))
    }
    fn mkdir(&mut self, _: &Request, parent: u64, name: &OsStr, _: u32, _: u32, r: ReplyEntry) {
        op!(self,r,self.create_at(parent,name,None),(a,_)=>r.entry(&TTL,&a,0),Some(2))
    }
    fn unlink(&mut self, _: &Request, parent: u64, name: &OsStr, r: ReplyEmpty) {
        op!(self,r,self.remove(parent,name,false),()=>r.ok(),Some(3))
    }
    fn rmdir(&mut self, _: &Request, parent: u64, name: &OsStr, r: ReplyEmpty) {
        op!(self,r,self.remove(parent,name,true),()=>r.ok(),Some(3))
    }
    fn rename(&mut self, _: &Request, p: u64, n: &OsStr, q: u64, m: &OsStr, f: u32, r: ReplyEmpty) {
        op!(self,r,self.move_file(p,n,q,m,f),()=>r.ok(),Some(4))
    }
}
pub fn mount(view: View, path: &std::path::Path) -> Io<BackgroundSession> {
    use MountOption::*;
    let mut options = vec![
        FSName("scopefs".into()),
        Subtype("scopefs".into()),
        NoExec,
        NoDev,
        NoSuid,
    ];
    if view.policy.mode == Mode::ReadOnly {
        options.push(RO)
    }
    fuser::spawn_mount2(view, path, &options)
}
pub use fuser::BackgroundSession as Session;

#[cfg(test)]
mod tests {
    use super::*;
    use std::path::Path;

    fn view(root: &Path) -> View {
        let profile = serde_json::from_value(serde_json::json!({
            "schema":1,"name":"Example","source":root,"mode":"read_only",
            "rules":[{"path":"/","scope":"subtree","visible":"allow","read":"allow"}]
        }))
        .unwrap();
        let source = Source::open(
            root.to_str().unwrap(),
            Path::new("/runtime"),
            Path::new("/db"),
        )
        .unwrap();
        let policy = Policy::new(&profile).unwrap();
        View::new(source, policy, Arc::default()).unwrap()
    }
    fn lookup(view: &mut View, path: &str) -> u64 {
        let path = VPath::new(path).unwrap();
        let rights = view.rights_below(&path);
        view.lookup_path(path, rights).unwrap().ino
    }

    #[test]
    #[ignore = "requires Linux openat2; run in the VM"]
    fn closing_releases_nodes_and_directory_memory() {
        let tmp = tempfile::tempdir().unwrap();
        let root = tmp.path().join("tree");
        fs::create_dir_all(root.join("folder")).unwrap();
        for name in ["file", "gone"] {
            fs::write(root.join(name), "x").unwrap();
        }
        let mut view = view(&root);
        let open = |view: &mut View, ino| {
            let seen = view.current(ino, &[R]).unwrap();
            let handle = if seen.meta.is_dir() {
                let (names, _, bytes) = view
                    .source
                    .names(seen.path, budget::VIEW_DIRECTORY_BYTES, || Ok(()))
                    .unwrap();
                Handle::Dir(names, bytes)
            } else {
                let file = view.reopen(&seen, libc::O_RDONLY).unwrap();
                Handle::Data(file, libc::O_RDONLY, identity(&seen.meta))
            };
            let permit = view.room().unwrap();
            view.handle(ino, handle, permit)
        };

        // A node outlives its last lookup until the last handle is closed.
        let file = lookup(&mut view, "/file");
        let handles = [open(&mut view, file), open(&mut view, file)];
        view.nodes.get_mut(&file).unwrap().refs = 0;
        view.prune(file);
        assert!(view.close(file + 1, handles[0]).is_err());
        assert!(view.file(file, handles[0], &[R]).is_ok());
        view.close(file, handles[0]).unwrap();
        assert!(view.close(file, handles[0]).is_err());
        assert!(view.file(file, handles[1], &[R]).is_ok());
        view.close(file, handles[1]).unwrap();
        assert!(!view.nodes.contains_key(&file) && view.by_path.len() == 1);

        // A delayed FORGET or RELEASE for the original must not remove the
        // replacement or let the old handle access its contents.
        let old = lookup(&mut view, "/file");
        let held = open(&mut view, old);
        fs::write(root.join("save"), "new").unwrap();
        fs::rename(root.join("save"), root.join("file")).unwrap();
        let fresh = lookup(&mut view, "/file");
        assert_ne!(old, fresh);
        assert_eq!(
            view.file(old, held, &[R]).unwrap_err().raw_os_error(),
            Some(ESTALE)
        );
        view.close(old, held).unwrap();
        view.prune(old);
        assert_eq!(lookup(&mut view, "/file"), fresh);
        let handle = open(&mut view, fresh);
        let mut bytes = [0; 3];
        view.file(fresh, handle, &[R])
            .unwrap()
            .read_exact_at(&mut bytes, 0)
            .unwrap();
        assert_eq!(&bytes, b"new");
        view.close(fresh, handle).unwrap();

        // A deleted file loses its node first. Closing must still work.
        let gone = lookup(&mut view, "/gone");
        let handle = open(&mut view, gone);
        view.invalidate(&VPath::new("/gone").unwrap());
        assert!(view.file(gone, handle, &[R]).is_err());
        view.close(gone, handle).unwrap();
        assert!(!view.gate.busy() && view.handles.is_empty());

        // Directory listings are limited per view as well as in total.
        let handle = open(&mut view, 1);
        assert!(view.listed > 0);
        view.close(1, handle).unwrap();
        assert_eq!(view.listed, 0);
        let full = view.source.names(&VPath::root(), 20, || Ok(())).err();
        assert_eq!(full.unwrap().raw_os_error(), Some(libc::ENOMEM));
    }

    #[test]
    #[ignore = "requires Linux openat2; run in the VM"]
    fn visited_files_do_not_hold_descriptors() {
        let tmp = tempfile::tempdir().unwrap();
        let root = tmp.path().join("tree");
        fs::create_dir(&root).unwrap();
        for i in 0..1500 {
            fs::write(root.join(i.to_string()), "x").unwrap();
        }
        let mut view = view(&root);
        let open = || fs::read_dir("/proc/self/fd").unwrap().count();
        let before = open();
        for i in 0..1500 {
            let ino = lookup(&mut view, &format!("/{i}"));
            assert!(view.current(ino, &[R]).is_ok());
        }
        assert_eq!(view.nodes.len(), 1501);
        // Other tests in this process can open a few files in the meantime.
        assert!(open() < before + 50);

        // A replacement is a different object, even with a recycled inode.
        let path = VPath::new("/7").unwrap();
        let ino = view.by_path[&path];
        std::thread::sleep(Duration::from_millis(30));
        fs::remove_file(root.join("7")).unwrap();
        fs::write(root.join("7"), "new").unwrap();
        let stale = view.current(ino, &[R]).err().unwrap();
        assert_eq!(stale.raw_os_error(), Some(ESTALE));

        view.max_handles = 1;
        assert!(view.room().is_ok());
        let handle = view.handle(
            1,
            Handle::Dir(vec![], budget::DIRECTORY_BYTES.reserve(0).unwrap()),
            view.room().unwrap(),
        );
        assert_eq!(view.room().err().unwrap().raw_os_error(), Some(EMFILE));
        view.close(1, handle).unwrap();
        assert!(view.room().is_ok());
    }
}

//! Shared by every FUSE worker. Reserving before open/create/truncate also
//! prevents an EMFILE response after a destructive operation has succeeded.
use crate::{errno, Io};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::OnceLock;

pub struct Budget {
    remaining: AtomicUsize,
}
impl Budget {
    pub const fn new(capacity: usize) -> Self {
        Self {
            remaining: AtomicUsize::new(capacity),
        }
    }
    pub fn reserve(&self, count: usize) -> Io<Reservation<'_>> {
        let mut token = Reservation {
            budget: self,
            count: 0,
        };
        token.grow(count)?;
        Ok(token)
    }
}
pub struct Reservation<'a> {
    budget: &'a Budget,
    count: usize,
}
impl Reservation<'_> {
    pub fn size(&self) -> usize {
        self.count
    }
    pub fn grow(&mut self, n: usize) -> Io<()> {
        self.budget
            .remaining
            .fetch_update(Ordering::AcqRel, Ordering::Acquire, |free| {
                free.checked_sub(n)
            })
            .map_err(|_| errno(libc::EMFILE))?;
        self.count += n;
        Ok(())
    }
}
impl Drop for Reservation<'_> {
    fn drop(&mut self) {
        self.budget
            .remaining
            .fetch_add(self.count, Ordering::Release);
    }
}

pub fn handles() -> &'static Budget {
    static HANDLES: OnceLock<Budget> = OnceLock::new();
    HANDLES.get_or_init(|| {
        let mut limit = libc::rlimit {
            rlim_cur: 0,
            rlim_max: 0,
        };
        if unsafe { libc::getrlimit(libc::RLIMIT_NOFILE, &mut limit) } != 0 {
            return Budget::new(0);
        }
        // Leave at least half the process limit for IPC, SQLite, mounts,
        // transient path descriptors, Podman and revocation.
        Budget::new((limit.rlim_cur / 2).min(65536) as usize)
    })
}
// Even if every project keeps save candidates, leave room for active I/O.
pub fn pins() -> &'static Budget {
    static PINS: OnceLock<Budget> = OnceLock::new();
    PINS.get_or_init(|| Budget::new((handles().remaining.load(Ordering::Acquire) / 4).min(1024)))
}

pub static DIRECTORY_BYTES: Budget = Budget::new(128 * 1024 * 1024);
// One client that keeps huge folders open must not blind the other projects.
pub const VIEW_DIRECTORY_BYTES: usize = 64 * 1024 * 1024;

#[test]
fn independent_workers_cannot_exceed_budget_and_release_on_drop() {
    let b = Budget::new(512);
    let a = b.reserve(64).unwrap();
    let mut other = b.reserve(448).unwrap();
    assert!(b.reserve(1).is_err());
    assert!(other.grow(1).is_err());
    drop(a);
    other.grow(64).unwrap();
    assert!(b.reserve(1).is_err());
    drop(other);
    assert!(b.reserve(512).is_ok());
}

use super::{invalid, open_path, overlaps, File, Path, Result};
use std::{
    fs,
    os::unix::{fs::MetadataExt, io::AsRawFd},
};

pub(super) const BTRFS: u64 = 0x9123683e;
const SUBVOLUME_INODE: u64 = 256;

fn mount_id(file: &File) -> Result<u64> {
    let info = fs::read_to_string(format!("/proc/self/fdinfo/{}", file.as_raw_fd()))?;
    info.lines()
        .find_map(|line| line.strip_prefix("mnt_id:"))
        .and_then(|id| id.trim().parse().ok())
        .ok_or(invalid(
            "Die Einbindung des Ordners konnte nicht ermittelt werden.",
        ))
}

struct Mount<'a> {
    id: u64,
    device: &'a str,
    root: &'a str,
    target: &'a str,
    kind: &'a str,
    source: &'a str,
}

impl<'a> Mount<'a> {
    fn parse(line: &'a str) -> Option<Self> {
        let (head, tail) = line.split_once(" - ")?;
        let mut fields = head.split(' ');
        let mut fs = tail.split(' ');
        Some(Self {
            id: fields.next()?.parse().ok()?,
            device: fields.nth(1)?,
            root: fields.next()?,
            target: fields.next()?,
            kind: fs.next()?,
            source: fs.next()?,
        })
    }

    fn conflicts(&self, other: &Self, project: &Path) -> bool {
        if self.id == other.id {
            return false;
        }
        if self.device == other.device && self.root == other.root {
            return true;
        }
        // Btrfs may report different device numbers for subvolumes on the
        // same disk. A second route through a parent tree is also an alias.
        self.kind == "btrfs"
            && other.kind == "btrfs"
            && self.source == other.source
            && overlaps(project, Path::new(&unescape(other.root)))
    }
}

fn unescape(field: &str) -> String {
    field
        .replace("\\040", " ")
        .replace("\\011", "\t")
        .replace("\\012", "\n")
        .replace("\\134", "\\")
}

pub(super) fn check_mount(file: &File, path: &Path, kind: u64) -> Result<()> {
    let id = mount_id(file)?;
    let bytes = fs::read("/proc/self/mountinfo")?;
    let table = String::from_utf8_lossy(&bytes);
    let mounts = table.split('\n').filter_map(Mount::parse);
    let current = mounts.clone().find(|m| m.id == id).ok_or(invalid(
        "Die Einbindung hat sich geändert. Bitte den Ordner erneut wählen.",
    ))?;
    let target = unescape(current.target);
    let relative = path
        .strip_prefix(&target)
        .map_err(|_| invalid("Der Ordner gehört nicht mehr zur ermittelten Einbindung."))?;
    if current.root != "/" {
        // The mountinfo root of a separately mounted @home is /@home.
        // Only a real subvolume starts at inode 256. A bind of an ordinary
        // directory on the same filesystem must still be rejected.
        let is_subvolume = kind == BTRFS && current.kind == "btrfs" && {
            let point = open_path(libc::AT_FDCWD, &target, 0)?;
            let meta = point.metadata()?;
            mount_id(&point)? == id && meta.is_dir() && meta.ino() == SUBVOLUME_INODE
        };
        if !is_subvolume {
            return Err(invalid(format!(
                "„{target}“ ist eine zusätzliche Einbindung eines Unterordners. Bitte den Projektordner am ursprünglichen Speicherort wählen."
            )));
        }
    }
    let root = unescape(current.root);
    let project = Path::new(&root).join(relative);
    if let Some(other) = mounts.into_iter().find(|m| current.conflicts(m, &project)) {
        return Err(invalid(format!(
            "Der Projektpfad ist über „{target}“ und „{}“ erreichbar. Bitte die doppelte Einbindung prüfen.",
            unescape(other.target)
        )));
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn subvolume_siblings_and_aliases() {
        let home =
            Mount::parse("40 1 0:27 /@home /home rw shared:2 - btrfs /dev/sda2 rw,subvolid=257")
                .unwrap();
        let project = Path::new("/@home/flo/Projekt");
        for (line, conflict) in [
            ("40 1 0:27 /@home /home rw - btrfs /dev/sda2 rw", false),
            ("41 1 0:26 /@ / rw - btrfs /dev/sda2 rw", false),
            (
                "42 1 0:28 /@home-backup /backup rw - btrfs /dev/sda2 rw",
                false,
            ),
            ("43 1 0:29 /@home /mnt rw - btrfs /dev/sdb1 rw", false),
            ("44 1 0:27 /@home /alias rw - btrfs /dev/sda2 rw", true),
            ("45 1 0:30 / /mnt/top rw - btrfs /dev/sda2 rw", true),
            (
                "46 1 0:27 /@home/flo/Projekt/sub /mnt/link rw - btrfs /dev/sda2 rw",
                true,
            ),
        ] {
            assert_eq!(
                home.conflicts(&Mount::parse(line).unwrap(), project),
                conflict
            );
        }
    }

    #[test]
    fn regular_mounts_and_escaped_paths() {
        let disk = Mount::parse("50 1 8:1 / /mnt/My\\040Disk rw - ext4 /dev/sda1 rw").unwrap();
        assert_eq!(unescape(disk.target), "/mnt/My Disk");
        assert_eq!(unescape("a\\134040b"), "a\\040b");
        let other = Mount::parse("51 1 8:1 / /alias rw - ext4 /dev/sda1 rw").unwrap();
        assert!(disk.conflicts(&other, Path::new("/project")));
    }
}

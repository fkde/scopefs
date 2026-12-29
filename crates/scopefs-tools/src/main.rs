//! Build and acceptance tools, never installed by either Linux package.
use flate2::{Compression, GzBuilder};
use serde_json::Value;
use sha2::{Digest, Sha256};
use std::fs;
use std::io;
use std::os::unix::fs::PermissionsExt;
use std::path::{Path, PathBuf};
use std::process::Command;

mod migration;
type Result<T> = std::result::Result<T, Box<dyn std::error::Error>>;

fn children(path: &Path) -> io::Result<Vec<PathBuf>> {
    let mut list = fs::read_dir(path)?
        .map(|p| p.map(|e| e.path()))
        .collect::<io::Result<Vec<_>>>()?;
    list.sort();
    Ok(list)
}

fn licenses() -> Result<()> {
    let meta = Command::new("cargo")
        .args([
            "metadata",
            "--frozen",
            "--format-version=1",
            "--filter-platform",
            "x86_64-unknown-linux-gnu",
        ])
        .output()?;
    if !meta.status.success() {
        return Err(String::from_utf8_lossy(&meta.stderr).into_owned().into());
    }
    let graph: Value = serde_json::from_slice(&meta.stdout)?;
    println!("ScopeFS 0.1.0 · Rust dependencies (including build, test and Linux crates)");
    println!("System libc, SQLite and FUSE utilities use the distributions' licenses.");
    for p in graph["packages"].as_array().ok_or("Missing package list")? {
        if p["source"].is_null() {
            continue;
        }
        let text = |field: &str| p[field].as_str().unwrap_or_default();
        let base = Path::new(text("manifest_path"))
            .parent()
            .ok_or("Missing package root")?;
        println!(
            "\n== {} {} == {} {}",
            text("name"),
            text("version"),
            text("license"),
            text("repository")
        );
        let mut found = false;
        for path in children(base)? {
            let name = path.file_name().unwrap().to_string_lossy();
            if path.is_file()
                && ["licen", "copying", "notice", "authors"]
                    .iter()
                    .any(|prefix| name.to_ascii_lowercase().starts_with(prefix))
            {
                println!("{name}\n{}", fs::read_to_string(path.as_path())?);
                found = true;
            }
        }
        if !found {
            return Err(format!("Missing license notice for {}", text("name")).into());
        }
    }
    for path in children(Path::new("desktop/fonts"))? {
        if let Some(name) = path
            .file_name()
            .unwrap()
            .to_string_lossy()
            .strip_suffix("-OFL.txt")
        {
            println!(
                "\n== {name} · application fonts ==\n{}",
                fs::read_to_string(path.as_path())?
            );
        }
    }
    println!("\n== Qt 6 · dynamically linked system libraries, LGPL version 3 ==");
    println!("Copyright The Qt Company Ltd. and other contributors.");
    for name in ["GPL", "LGPL"] {
        let text =
            fs::read_to_string(format!("/usr/share/common-licenses/{name}-3")).or_else(|_| {
                fs::read_to_string(format!("/usr/share/licenses/qt6-base/{name}-3.0-only.txt"))
            })?;
        println!("{text}");
    }
    Ok(())
}

fn collect(path: &Path, files: &mut Vec<PathBuf>) -> io::Result<()> {
    let kind = fs::symlink_metadata(path)?.file_type();
    if kind.is_symlink()
        || path.file_name().unwrap().to_string_lossy().starts_with('.')
        || path.ends_with("__pycache__")
        || path.extension().is_some_and(|s| s == "user" || s == "pyc")
    {
        return Ok(());
    }
    if kind.is_dir() {
        for child in children(path)? {
            collect(&child, files)?;
        }
    } else if kind.is_file() {
        files.push(path.into());
    }
    Ok(())
}

fn archive() -> Result<Vec<u8>> {
    let mut files = Vec::new();
    for path in [
        "Cargo.toml",
        "Cargo.lock",
        "Makefile",
        "README.md",
        "LICENSE",
        "SECURITY.md",
        "crates",
        "desktop",
        "i18n",
        "samba",
        "scripts",
        "tests",
        "docs",
        "debian/copyright",
        "debian/scopefs.scopefsd.user.service",
        "packaging/arch/verify",
    ] {
        collect(Path::new(path), &mut files)?;
    }
    files.sort();
    let mut tar = tar::Builder::new(
        GzBuilder::new()
            .mtime(0)
            .operating_system(255)
            .write(Vec::new(), Compression::best()),
    );
    for path in files {
        let mut header = tar::Header::new_gnu();
        let mut file = fs::File::open(&path)?;
        let metadata = file.metadata()?;
        header.set_size(metadata.len());
        header.set_mode(if metadata.permissions().mode() & 0o111 != 0 {
            0o755
        } else {
            0o644
        });
        header.set_uid(0);
        header.set_gid(0);
        header.set_mtime(0);
        header.set_entry_type(tar::EntryType::Regular);
        tar.append_data(&mut header, Path::new(RELEASE).join(&path), &mut file)?;
    }
    Ok(tar.into_inner()?.finish()?)
}
const RELEASE: &str = "scopefs-0.1.0-34";
fn main() -> Result<()> {
    let args: Vec<_> = std::env::args().skip(1).collect();
    match args.as_slice() {
        [cmd] if cmd == "licenses" => licenses(),
        [cmd, arg] if cmd == "source" => {
            let bytes = archive()?;
            if arg == "--checksum" {
                println!("{:x}", Sha256::digest(bytes));
            } else {
                fs::write(Path::new(arg).join(format!("{RELEASE}.tar.gz")), bytes)?;
            }
            Ok(())
        }
        [cmd, rest @ ..] if cmd == "migration" => migration::run(rest),
        _ => Err("scopefs-tools licenses | source (--checksum | OUTDIR) | migration ...".into()),
    }
}

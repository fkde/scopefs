//! Open files of all clients count against this one process. The usual soft
//! limit of 1024 only exists for programs that still use select().
use std::{io, mem::MaybeUninit, os::unix::process::CommandExt, process::Command, sync::OnceLock};

static ORIGINAL: OnceLock<libc::rlimit> = OnceLock::new();

fn set(limit: &libc::rlimit) -> io::Result<()> {
    if unsafe { libc::setrlimit(libc::RLIMIT_NOFILE, limit) } != 0 {
        return Err(io::Error::last_os_error());
    }
    Ok(())
}

pub fn raise() -> io::Result<()> {
    let mut limit = MaybeUninit::uninit();
    if unsafe { libc::getrlimit(libc::RLIMIT_NOFILE, limit.as_mut_ptr()) } != 0 {
        return Err(io::Error::last_os_error());
    }
    let old: libc::rlimit = unsafe { limit.assume_init() };
    set(&libc::rlimit {
        rlim_cur: old.rlim_max,
        ..old
    })?;
    let _ = ORIGINAL.set(old);
    Ok(())
}

/// Podman and the Samba containers keep the limit this service started with.
pub fn restore(command: &mut Command) -> &mut Command {
    if let Some(&old) = ORIGINAL.get() {
        // setrlimit is a plain system call and safe between fork and exec.
        unsafe { command.pre_exec(move || set(&old)) };
    }
    command
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn only_this_process_keeps_the_raised_limit() {
        let soft = |command: &mut Command| {
            let out = command.args(["-c", "ulimit -Sn"]).output().unwrap();
            String::from_utf8(out.stdout).unwrap().trim().to_owned()
        };
        let before = soft(&mut Command::new("/bin/sh"));
        raise().unwrap();
        let hard = Command::new("/bin/sh")
            .args(["-c", "ulimit -Hn"])
            .output()
            .unwrap();
        assert_eq!(
            soft(&mut Command::new("/bin/sh")).as_bytes(),
            hard.stdout.trim_ascii()
        );
        assert_eq!(soft(restore(&mut Command::new("/bin/sh"))), before);
    }
}

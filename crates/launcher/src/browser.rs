use crate::server::Server;
use std::{
    env,
    ffi::OsString,
    fs, io,
    net::SocketAddr,
    os::windows::{fs::OpenOptionsExt, io::AsRawHandle},
    path::{Path, PathBuf},
    process::{Child, Command, Stdio},
    thread,
    time::{Duration, Instant},
};
use windows_sys::Win32::{
    Foundation::{HWND, LPARAM},
    Storage::FileSystem::{
        BY_HANDLE_FILE_INFORMATION, FILE_ATTRIBUTE_DIRECTORY, FILE_ATTRIBUTE_REPARSE_POINT,
        FILE_FLAG_BACKUP_SEMANTICS, FILE_FLAG_OPEN_REPARSE_POINT, GetFileInformationByHandle,
    },
    UI::WindowsAndMessaging::{EnumWindows, GetWindowThreadProcessId, IsWindowVisible},
};

#[cfg(all(feature = "embed", not(debug_assertions)))]
pub fn error_dialog(error: &io::Error) {
    use windows_sys::Win32::UI::WindowsAndMessaging::{MB_ICONERROR, MB_OK, MessageBoxW};
    let text: Vec<_> = error.to_string().encode_utf16().chain([0]).collect();
    // SAFETY: Both strings stay NUL-terminated and live for this synchronous call.
    unsafe {
        MessageBoxW(
            std::ptr::null_mut(),
            text.as_ptr(),
            windows_sys::w!("www-explorer"),
            MB_OK | MB_ICONERROR,
        );
    }
}

fn candidates(roots: &[PathBuf]) -> impl Iterator<Item = PathBuf> + '_ {
    [
        "Google/Chrome/Application/chrome.exe",
        "Microsoft/Edge/Application/msedge.exe",
    ]
    .into_iter()
    .flat_map(|suffix| {
        roots
            .iter()
            .filter(|root| root.is_absolute())
            .map(move |root| root.join(suffix))
    })
    .filter(|p| p.is_file())
}

fn command(exe: &Path, profile: &Path, address: SocketAddr) -> Command {
    let mut user_data = OsString::from("--user-data-dir=");
    user_data.push(profile);
    let mut browser = Command::new(exe);
    browser
        .arg(user_data)
        .arg(format!("--app=http://{address}/"))
        .args([
            "--no-first-run",
            "--no-default-browser-check",
            "--disable-background-mode",
            "--disable-background-networking",
            "--disable-sync",
            "--disable-extensions",
        ])
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::null());
    browser
}

pub fn run() -> io::Result<()> {
    // Never search the working directory or PATH for an executable on removable media.
    let roots: Vec<_> = ["ProgramFiles", "ProgramFiles(x86)", "LOCALAPPDATA"]
        .into_iter()
        .filter_map(env::var_os)
        .map(PathBuf::from)
        .collect();
    let mut last_error = io::Error::new(io::ErrorKind::NotFound, "未找到已安装的 Chrome 或 Edge。");
    for exe in candidates(&roots) {
        let server = Server::start(0)?;
        let profile = Profile::new(&env::temp_dir())?;
        let result = match command(&exe, &profile.path, server.address).spawn() {
            Ok(mut child) => match wait_for_exit(&mut child) {
                Ok(outcome) => Ok(outcome),
                Err(error) => {
                    // A monitoring failure isn't proof of exit. If wait also fails,
                    // leave the profile alone because it could still be in use.
                    child.wait()?;
                    Err(error)
                }
            },
            Err(error) => Ok(Some(error)),
        };
        drop(server);
        profile.clean()?;
        match result? {
            Some(error) => last_error = error,
            None => return Ok(()),
        }
    }
    Err(last_error)
}

// Chromium can keep an otherwise empty browser process running after the last
// window closes. Only watch windows owned by the child with our temporary profile.
fn has_window(pid: u32) -> io::Result<bool> {
    struct Search {
        pid: u32,
        visible: bool,
    }
    unsafe extern "system" fn visit(window: HWND, data: LPARAM) -> i32 {
        // SAFETY: EnumWindows calls us synchronously, passing the exclusive pointer below.
        unsafe {
            let search = &mut *(data as *mut Search);
            let mut owner = 0;
            GetWindowThreadProcessId(window, &mut owner);
            if owner == search.pid && IsWindowVisible(window) != 0 {
                search.visible = true;
            }
        }
        1
    }
    let mut search = Search {
        pid,
        visible: false,
    };
    // SAFETY: search remains on this stack and is not accessed during enumeration.
    let result = unsafe { EnumWindows(Some(visit), (&mut search as *mut Search) as LPARAM) };
    if result == 0 {
        return Err(io::Error::last_os_error());
    }
    Ok(search.visible)
}

// A startup failure can fall back to another browser. Once a window has been
// shown, closing it must never open another one.
fn wait_for_exit(child: &mut Child) -> io::Result<Option<io::Error>> {
    let mut last_seen = None;
    let mut opened = false;
    loop {
        if let Some(status) = child.try_wait()? {
            if status.success() || opened {
                return Ok(None);
            }
            return Ok(Some(io::Error::other(format!("浏览器启动失败 ({status})"))));
        }
        match has_window(child.id()) {
            Ok(true) => {
                opened = true;
                last_seen = Some(Instant::now());
            }
            Ok(false) if opened => {
                let last = last_seen.get_or_insert_with(Instant::now);
                if last.elapsed() >= Duration::from_secs(3) {
                    child.kill()?;
                    child.wait()?;
                    return Ok(None);
                }
            }
            Ok(false) => {}
            // If the desktop is inaccessible, wait for a real process exit.
            Err(_) => last_seen = None,
        }
        thread::sleep(Duration::from_millis(200));
    }
}

struct Profile {
    path: PathBuf,
    canonical: PathBuf,
    identity: (u32, u32, u32),
}

impl Profile {
    fn new(root: &Path) -> io::Result<Self> {
        let dir = tempfile::Builder::new()
            .prefix("www-explorer-")
            .tempdir_in(root)?;
        let canonical = dir.path().canonicalize()?;
        if canonical.parent() != Some(root.canonicalize()?.as_path()) {
            return Err(io::Error::other("临时浏览器目录位置无效"));
        }
        let identity = Self::identity(dir.path())?;
        Ok(Self {
            path: dir.keep(),
            canonical,
            identity,
        })
    }

    fn identity(path: &Path) -> io::Result<(u32, u32, u32)> {
        let dir = fs::File::options()
            .read(true)
            .custom_flags(FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT)
            .open(path)?;
        let mut info = BY_HANDLE_FILE_INFORMATION::default();
        // SAFETY: dir owns the open directory handle, info is writable for the call.
        if unsafe { GetFileInformationByHandle(dir.as_raw_handle(), &mut info) } == 0 {
            return Err(io::Error::last_os_error());
        }
        if info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)
            != FILE_ATTRIBUTE_DIRECTORY
        {
            return Err(io::Error::other("临时浏览器目录无效"));
        }
        Ok((
            info.dwVolumeSerialNumber,
            info.nFileIndexHigh,
            info.nFileIndexLow,
        ))
    }

    fn clean(self) -> io::Result<()> {
        // Chromium helpers can briefly hold files open. Check the volume and
        // directory ID on every attempt, including the first, in case of a rename.
        let deadline = Instant::now() + Duration::from_secs(3);
        loop {
            if !self.path.try_exists()? {
                return Ok(());
            }
            if self.path.canonicalize()? != self.canonical
                || Self::identity(&self.path)? != self.identity
            {
                return Err(io::Error::other("临时目录已更改，停止清理"));
            }
            match fs::remove_dir_all(&self.path) {
                Ok(()) => return Ok(()),
                Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(()),
                Err(e) if Instant::now() >= deadline => {
                    return Err(io::Error::other(format!("清理临时浏览器环境失败 ({e})")));
                }
                Err(_) => thread::sleep(Duration::from_millis(100)),
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn chrome_before_edge_even_when_edge_in_first_root() -> io::Result<()> {
        let install = tempfile::tempdir()?;
        let roots = [install.path().join("machine"), install.path().join("user")];
        let edge = roots[0].join("Microsoft/Edge/Application/msedge.exe");
        let chrome = roots[1].join("Google/Chrome/Application/chrome.exe");
        for exe in [&edge, &chrome] {
            if let Some(parent) = exe.parent() {
                fs::create_dir_all(parent)?;
            }
            fs::write(exe, [])?;
        }
        assert_eq!(
            candidates(&roots).collect::<Vec<_>>(),
            [chrome.as_path(), edge.as_path()]
        );
        assert_eq!(candidates(&roots[..1]).next(), Some(edge));
        assert!(candidates(&[PathBuf::from(".")]).next().is_none());
        Ok(())
    }

    #[test]
    fn keeps_browser_and_profile_arguments_separate() {
        let path = Path::new(r"C:\Temp\文档 cache");
        let cmd = command(Path::new("chrome.exe"), path, ([127, 0, 0, 1], 3333).into());
        let args: Vec<_> = cmd.get_args().collect();
        assert!(
            args.iter()
                .any(|a| *a == r"--user-data-dir=C:\Temp\文档 cache")
        );
        assert!(args.iter().any(|a| *a == "--app=http://127.0.0.1:3333/"));
        assert!(args.iter().any(|a| *a == "--disable-extensions"));
    }

    #[test]
    fn cleanup_is_per_session_and_retries_while_cache_is_locked() -> io::Result<()> {
        let sandbox = tempfile::tempdir()?;
        let first = Profile::new(sandbox.path())?;
        let second = Profile::new(sandbox.path())?;
        let path = first.path.clone();
        assert_ne!(path, second.path);
        let keep = second.path.join(".www-explorer");
        fs::create_dir(&keep)?;
        fs::write(keep.join("state.db"), b"synthetic")?;
        let lock = fs::OpenOptions::new()
            .write(true)
            .create_new(true)
            .share_mode(0)
            .open(path.join("profile.lock"))?;
        let release = thread::spawn(move || {
            thread::sleep(Duration::from_millis(150));
            drop(lock);
        });
        first.clean()?;
        release
            .join()
            .map_err(|_| io::Error::other("fixture thread crashed"))?;
        assert!(!path.exists());
        assert_eq!(fs::read(keep.join("state.db"))?, b"synthetic");
        second.clean()
    }

    #[test]
    fn cleanup_refuses_an_unrelated_directory_at_the_same_path() -> io::Result<()> {
        let sandbox = tempfile::tempdir()?;
        let original = Profile::new(sandbox.path())?;
        let moved = sandbox.path().join("moved");
        fs::rename(&original.path, &moved)?;
        fs::create_dir(&original.path)?;
        let other = original.path.join("untouched");
        fs::write(&other, b"synthetic")?;
        assert!(original.clean().is_err());
        assert_eq!(fs::read(other)?, b"synthetic");
        Ok(())
    }
}

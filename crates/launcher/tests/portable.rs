//! Run a standalone copy of the binary with a synthetic browser in a temporary
//! installation. No actual browser, daily profile or network service is used.

#[cfg(not(windows))]
fn main() {}

#[cfg(windows)]
fn main() -> Result<(), Box<dyn std::error::Error>> {
    use std::{
        env, fs,
        path::Path,
        process::{Command, Stdio},
    };

    // A malformed command line must fail the fixture, not start another test.
    let current = env::current_exe()?;
    if current.ends_with("chrome.exe") || current.ends_with("msedge.exe") {
        let witness = env::var_os("EXPLORER_TEST_WITNESS").ok_or("missing fixture path")?;
        fs::write(&witness, "fixture started")?;
        let result = browser_fixture();
        if let Err(error) = &result {
            fs::write(&witness, format!("fixture failed: {error}"))?;
        }
        return result;
    }

    // Keep the stand-in executables in the same build tree as the tested
    // program, independent of the runner's system-wide TEMP settings.
    let build = Path::new(env!("CARGO_BIN_EXE_www-explorer"))
        .parent()
        .ok_or("missing release directory")?;
    let sandbox = tempfile::tempdir_in(std::path::absolute(build)?)?;
    let installation = sandbox.path().join("mock programs");
    let portable = sandbox.path().join("portable");
    let profiles = sandbox.path().join("profiles");
    let executable = portable.join("www-explorer.exe");
    fs::create_dir(&profiles)?;
    fs::create_dir(&portable)?;
    fs::copy(env!("CARGO_BIN_EXE_www-explorer"), &executable)?;
    let chrome = installation.join("Google/Chrome/Application/chrome.exe");
    let edge = installation.join("Microsoft/Edge/Application/msedge.exe");
    for fixture in [&chrome, &edge] {
        fs::create_dir_all(fixture.parent().ok_or("no mock program directory")?)?;
        fs::copy(&current, fixture)?;
    }

    let mut previous = None;
    for browser in ["chrome.exe", "msedge.exe"] {
        let witness = sandbox.path().join(format!("{browser}.txt"));
        let stderr = sandbox.path().join(format!("{browser}.log"));
        // Child processes must see only the simulated installation. Preserve
        // the runner's process tracking and Windows' system directories.
        let system_vars = ["SystemRoot", "WINDIR", "SystemDrive", "RUNNER_TRACKING_ID"]
            .into_iter()
            .filter_map(|key| env::var_os(key).map(|value| (key, value)));
        let mut child = Command::new(&executable)
            .current_dir(&portable)
            .env_clear()
            .envs(system_vars)
            .env("ProgramFiles", &installation)
            .env("ProgramFiles(x86)", &installation)
            .env("ProgramW6432", &installation)
            .env("LOCALAPPDATA", &installation)
            .env("TMP", &profiles)
            .env("TEMP", &profiles)
            .env("SystemTemp", &profiles)
            .env("EXPLORER_TEST_WITNESS", &witness)
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(fs::File::create(&stderr)?)
            .spawn()?;
        let diagnostic = || {
            let stage = fs::read_to_string(&witness).unwrap_or_else(|_| "no fixture report".into());
            let error = fs::read_to_string(&stderr).unwrap_or_default();
            let dirs = fs::read_dir(&profiles).map(|entries| entries.count()).ok();
            format!(
                "{browser}: {stage} {error} (chrome={}, edge={}, profiles={dirs:?})",
                chrome.is_file(),
                edge.is_file()
            )
        };
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(20);
        loop {
            if let Some(exit) = child.try_wait()? {
                assert!(
                    exit.success(),
                    "launcher exited with {exit}: {}",
                    diagnostic()
                );
                break;
            }
            if std::time::Instant::now() >= deadline {
                let children = child_names(child.id());
                child.kill()?;
                child.wait()?;
                return Err(
                    format!("launcher timed out: {} children={children:?}", diagnostic()).into(),
                );
            }
            std::thread::sleep(std::time::Duration::from_millis(100));
        }
        let observation = fs::read_to_string(&witness)?;
        let mut lines = observation.lines();
        assert_eq!(lines.next(), Some(browser));
        let profile = Path::new(lines.next().ok_or("missing profile")?);
        assert_eq!(
            profile.parent().ok_or("missing parent")?.canonicalize()?,
            profiles.canonicalize()?
        );
        assert!(!profile.exists());
        assert_ne!(previous.as_deref(), Some(profile));
        previous = Some(profile.to_owned());
        let address = lines.next().ok_or("missing address")?.parse()?;
        assert!(
            std::net::TcpStream::connect_timeout(&address, std::time::Duration::from_millis(100),)
                .is_err()
        );
        assert_eq!(fs::read_dir(&portable)?.count(), 1);
        if browser == "chrome.exe" {
            fs::rename(&chrome, installation.join("inactive"))?;
        }
    }
    println!("Portable launch, isolated profile, browser fallback and teardown verified.");
    Ok(())
}

// Snapshot only on timeout. Report the launcher's direct child names, never
// command lines, unrelated process names or the contents of a user profile.
#[cfg(windows)]
fn child_names(pid: u32) -> std::io::Result<Vec<String>> {
    use windows_sys::Win32::{
        Foundation::{CloseHandle, INVALID_HANDLE_VALUE},
        System::Diagnostics::ToolHelp::{
            CreateToolhelp32Snapshot, PROCESSENTRY32W, Process32FirstW, Process32NextW,
            TH32CS_SNAPPROCESS,
        },
    };
    let mut names = Vec::new();
    let mut entry = PROCESSENTRY32W {
        dwSize: size_of::<PROCESSENTRY32W>() as u32,
        ..Default::default()
    };
    // SAFETY: The snapshot is owned until CloseHandle. The local entry is
    // writable and initialized with the size required by the snapshot API.
    unsafe {
        let snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if snapshot == INVALID_HANDLE_VALUE {
            return Err(std::io::Error::last_os_error());
        }
        let mut valid = Process32FirstW(snapshot, &mut entry);
        while valid != 0 {
            if entry.th32ParentProcessID == pid {
                let name = entry
                    .szExeFile
                    .split(|c| *c == 0)
                    .next()
                    .unwrap_or_default();
                names.push(String::from_utf16_lossy(name));
            }
            valid = Process32NextW(snapshot, &mut entry);
        }
        CloseHandle(snapshot);
    }
    Ok(names)
}

#[cfg(windows)]
fn browser_fixture() -> Result<(), Box<dyn std::error::Error>> {
    use std::{
        env, fs,
        io::{Read, Write},
        net::{Ipv4Addr, SocketAddr, TcpStream},
        path::Path,
    };

    let flag = |prefix: &str| env::args().find_map(|a| a.strip_prefix(prefix).map(str::to_owned));
    let profile = flag("--user-data-dir=").ok_or("missing temporary profile")?;
    let parent = Path::new(&profile)
        .parent()
        .ok_or("missing profile parent")?;
    if parent.canonicalize()? != env::temp_dir().canonicalize()? {
        return Err("profile outside the test temp directory".into());
    }
    fs::write(Path::new(&profile).join("fake-cache"), b"synthetic")?;
    let url = flag("--app=http://").ok_or("missing application URL")?;
    let addr: SocketAddr = url.trim_end_matches('/').parse()?;
    assert_eq!(addr.ip(), Ipv4Addr::LOCALHOST);
    let mut stream = TcpStream::connect(addr)?;
    stream.set_read_timeout(Some(std::time::Duration::from_secs(5)))?;
    write!(stream, "GET / HTTP/1.1\r\nHost: {addr}\r\n\r\n")?;
    let mut response = Vec::new();
    stream.read_to_end(&mut response)?;
    assert!(response.starts_with(b"HTTP/1.1 200 OK\r\n"));
    assert!(!response.ends_with(b"\r\n\r\n"));
    let exe = env::current_exe()?;
    let filename = exe.file_name().ok_or("no browser name")?.to_string_lossy();
    fs::write(
        env::var("EXPLORER_TEST_WITNESS")?,
        format!("{filename}\n{profile}\n{addr}"),
    )?;
    Ok(())
}

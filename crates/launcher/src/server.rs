use std::{
    borrow::Cow,
    collections::BTreeMap,
    io::{self, Read, Write},
    net::{Ipv4Addr, SocketAddr, TcpListener, TcpStream},
    sync::{Arc, mpsc},
    thread::{self, JoinHandle},
    time::{Duration, Instant},
};

type Assets = BTreeMap<String, (&'static str, Cow<'static, [u8]>)>;
const REQUEST_TIMEOUT: Duration = Duration::from_secs(3);
const MAX_CONNECTIONS: usize = 16;

#[cfg(feature = "embed")]
fn assets() -> io::Result<Assets> {
    const EMBEDDED: &[(&str, &str, &[u8])] = include!(concat!(env!("OUT_DIR"), "/static.rs"));
    Ok(EMBEDDED
        .iter()
        .map(|&(url, mime, bytes)| (url.to_owned(), (mime, Cow::Borrowed(bytes))))
        .collect())
}

#[cfg(not(feature = "embed"))]
fn assets() -> io::Result<Assets> {
    read_assets(&crate::bundle::dist())
}

#[cfg(not(feature = "embed"))]
fn read_assets(root: &std::path::Path) -> io::Result<Assets> {
    crate::bundle::collect(root)?
        .into_iter()
        .map(|file| {
            let data = std::fs::read(file.path)?;
            Ok((file.url, (file.mime, Cow::Owned(data))))
        })
        .collect()
}

pub struct Server {
    pub address: SocketAddr,
    stop: mpsc::Sender<()>,
    task: Option<JoinHandle<io::Result<()>>>,
}

impl Server {
    pub fn start(port: u16) -> io::Result<Self> {
        Self::bind(port, assets()?)
    }

    #[cfg(all(debug_assertions, not(feature = "embed")))]
    pub fn start_smoke(port: u16) -> io::Result<Self> {
        let root =
            std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../../target/browser-smoke");
        Self::bind(port, read_assets(&root)?)
    }

    fn bind(port: u16, files: Assets) -> io::Result<Self> {
        let listener = TcpListener::bind((Ipv4Addr::LOCALHOST, port))?;
        let address = listener.local_addr()?;
        listener.set_nonblocking(true)?;
        let (stop, shutdown) = mpsc::channel();
        let task = thread::Builder::new().spawn(move || {
            let site = Arc::new(Site {
                host: address.to_string(),
                files,
            });
            let mut workers: Vec<JoinHandle<()>> = Vec::new();
            loop {
                workers.retain(|w| !w.is_finished());
                if workers.len() < MAX_CONNECTIONS {
                    match listener.accept() {
                        Ok((stream, _)) => {
                            let site = site.clone();
                            workers.push(thread::Builder::new().spawn(move || {
                                // A disconnected client or bad request cannot stop other clients.
                                if let Err(error) = site.serve(stream) {
                                    eprintln!("HTTP connection closed: {error}");
                                }
                            })?);
                        }
                        Err(e) if e.kind() == io::ErrorKind::WouldBlock => {}
                        Err(e) => return Err(e),
                    }
                }
                if !matches!(
                    shutdown.recv_timeout(Duration::from_millis(8)),
                    Err(mpsc::RecvTimeoutError::Timeout)
                ) {
                    break;
                }
            }
            drop(listener);
            for worker in workers {
                worker
                    .join()
                    .map_err(|_| io::Error::other("HTTP worker failed"))?;
            }
            Ok(())
        })?;
        Ok(Self {
            address,
            stop,
            task: Some(task),
        })
    }

    pub fn wait(mut self) -> io::Result<()> {
        self.join()
    }

    fn join(&mut self) -> io::Result<()> {
        if let Some(task) = self.task.take() {
            task.join()
                .map_err(|_| io::Error::other("HTTP listener failed"))??;
        }
        Ok(())
    }
}

impl Drop for Server {
    fn drop(&mut self) {
        let _ = self.stop.send(());
        if let Err(error) = self.join() {
            eprintln!("Failed to stop HTTP service: {error}");
        }
    }
}

struct Site {
    host: String,
    files: Assets,
}

impl Site {
    fn serve(&self, mut stream: TcpStream) -> io::Result<()> {
        stream.set_nonblocking(false)?;
        stream.set_write_timeout(Some(REQUEST_TIMEOUT))?;
        let deadline = Instant::now() + REQUEST_TIMEOUT;
        let mut buffer = [0u8; 16 * 1024];
        let mut length = 0;
        loop {
            let remaining = deadline.saturating_duration_since(Instant::now());
            if remaining.is_zero() {
                return Ok(());
            }
            stream.set_read_timeout(Some(remaining))?;
            let read = stream.read(&mut buffer[length..])?;
            if read == 0 {
                return Ok(());
            }
            length += read;
            let mut headers = [httparse::EMPTY_HEADER; 64];
            let mut request = httparse::Request::new(&mut headers);
            match request.parse(&buffer[..length]) {
                Ok(httparse::Status::Partial) if length < buffer.len() => continue,
                Ok(httparse::Status::Complete(_)) => return self.respond(&request, &mut stream),
                _ => return empty(&mut stream, "400 Bad Request"),
            }
        }
    }

    fn respond(&self, request: &httparse::Request<'_, '_>, out: &mut dyn Write) -> io::Result<()> {
        let mut hosts = request
            .headers
            .iter()
            .filter(|h| h.name.eq_ignore_ascii_case("host"));
        if hosts.next().map(|h| h.value) != Some(self.host.as_bytes()) || hosts.next().is_some() {
            return empty(out, "400 Bad Request");
        }
        if !matches!(request.method, Some("GET" | "HEAD")) {
            return empty(out, "405 Method Not Allowed");
        }
        // Never interpret a request target as a filesystem path.
        let path = request.path.unwrap_or_default();
        let path = path.split_once('?').map_or(path, |(p, _)| p);
        let key = if path == "/" { "/index.html" } else { path };
        let Some((mime, bytes)) = self.files.get(key) else {
            return empty(out, "404 Not Found");
        };
        write!(
            out,
            "HTTP/1.1 200 OK\r\nContent-Type: {mime}\r\nContent-Length: {}\r\n\
             X-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\n\
             Cross-Origin-Resource-Policy: same-origin\r\nReferrer-Policy: no-referrer\r\n\
             Cache-Control: no-cache\r\nConnection: close\r\n\r\n",
            bytes.len()
        )?;
        if request.method == Some("GET") {
            out.write_all(bytes)?;
        }
        Ok(())
    }
}

fn empty(out: &mut dyn Write, status: &str) -> io::Result<()> {
    write!(
        out,
        "HTTP/1.1 {status}\r\nConnection: close\r\nContent-Length: 0\r\n\r\n"
    )
}

#[cfg(test)]
mod tests {
    use super::*;

    fn server() -> io::Result<Server> {
        let mut files = Assets::new();
        files.insert(
            "/index.html".into(),
            ("text/html", Cow::Borrowed(b"sample")),
        );
        files.insert(
            "/app.wasm".into(),
            ("application/wasm", Cow::Borrowed(b"\0asm")),
        );
        Server::bind(0, files)
    }

    fn fetch(address: SocketAddr, line: &str, host: &str) -> io::Result<Vec<u8>> {
        let mut stream = TcpStream::connect_timeout(&address, REQUEST_TIMEOUT)?;
        stream.set_read_timeout(Some(REQUEST_TIMEOUT))?;
        write!(stream, "{line} HTTP/1.1\r\nHost: {host}\r\n\r\n")?;
        let mut body = Vec::new();
        stream.read_to_end(&mut body)?;
        Ok(body)
    }

    #[test]
    fn localhost_server_returns_exact_bytes_and_stops_on_drop() -> io::Result<()> {
        let server = server()?;
        let addr = server.address;
        let host = addr.to_string();
        assert_eq!(addr.ip(), Ipv4Addr::LOCALHOST);
        let root = fetch(addr, "GET /", &host)?;
        assert!(root.ends_with(b"\r\n\r\nsample"));
        let wasm = fetch(addr, "GET /app.wasm?v=42", &host)?;
        assert!(wasm.ends_with(b"\r\n\r\n\0asm"));
        let head = String::from_utf8_lossy(&wasm[..wasm.len() - 4]);
        assert!(head.starts_with("HTTP/1.1 200 OK\r\n"));
        assert!(head.contains("Content-Type: application/wasm\r\n"));
        assert!(head.contains("Content-Length: 4\r\n"));
        assert!(head.contains("X-Content-Type-Options: nosniff\r\n"));
        let only_headers = fetch(addr, "HEAD /app.wasm", &host)?;
        assert_eq!(only_headers, head.as_bytes());
        drop(server);
        assert!(TcpStream::connect_timeout(&addr, Duration::from_millis(100)).is_err());
        Ok(())
    }

    #[test]
    fn rejects_unknown_paths_nonlocal_hosts_and_writes() -> io::Result<()> {
        let server = server()?;
        let addr = server.address;
        let host = addr.to_string();
        for (request, hostname, status) in [
            ("GET /", "unrelated.example", 400),
            ("GET /", &format!("{host}\r\nHost: {host}"), 400),
            ("POST /", &host, 405),
            ("PUT /index.html", &host, 405),
            ("GET /../index.html", &host, 404),
            ("GET /%2e%2e/index.html", &host, 404),
            ("GET /.www-explorer/index.db", &host, 404),
            ("GET /private.kdbx", &host, 404),
        ] {
            let response = fetch(addr, request, hostname)?;
            assert!(response.starts_with(format!("HTTP/1.1 {status} ").as_bytes()));
            assert!(response.ends_with(b"\r\n\r\n"));
        }
        Ok(())
    }

    #[test]
    fn idle_socket_does_not_block_other_assets() -> io::Result<()> {
        let server = server()?;
        let addr = server.address;
        let _idle = TcpStream::connect(addr)?;
        let root = fetch(addr, "GET /", &addr.to_string())?;
        assert!(root.ends_with(b"sample"));
        Ok(())
    }

    #[cfg(feature = "embed")]
    #[test]
    fn packaged_resources_match_web_build() -> io::Result<()> {
        use crate::bundle;
        let files = assets()?;
        assert!(files.contains_key("/index.html"));
        assert!(files.keys().any(|path| path.ends_with(".wasm")));
        let expected = bundle::collect(&bundle::dist())?;
        assert_eq!(expected.len(), files.len());
        for item in expected {
            let (mime, bytes) = &files[&item.url];
            assert_eq!(*mime, item.mime);
            assert!(std::fs::read(item.path)? == bytes.as_ref(), "{}", item.url);
        }
        Ok(())
    }
}

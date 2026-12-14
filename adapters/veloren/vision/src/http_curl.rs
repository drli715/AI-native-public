//! Native Windows HTTPS transport. No Python runtime, shell, redirects or retries.
use crate::{Error, Result};

#[cfg(windows)]
fn curl_path() -> Result<std::path::PathBuf> {
    use std::os::windows::ffi::OsStringExt;
    #[link(name = "kernel32")]
    unsafe extern "system" {
        fn GetSystemDirectoryW(buffer: *mut u16, size: u32) -> u32;
    }
    let mut buffer = vec![0u16; 32768];
    let count = unsafe { GetSystemDirectoryW(buffer.as_mut_ptr(), buffer.len() as u32) } as usize;
    if count == 0 || count >= buffer.len() {
        return Err(Error::TransportConfig);
    }
    let path =
        std::path::PathBuf::from(std::ffi::OsString::from_wide(&buffer[..count])).join("curl.exe");
    if !path.is_file() {
        return Err(Error::TransportConfig);
    }
    Ok(path)
}
pub fn validate_configuration() -> Result<()> {
    #[cfg(windows)]
    {
        curl_path().map(|_| ())
    }
    #[cfg(not(windows))]
    {
        Err(Error::TransportConfig)
    }
}
#[cfg(not(windows))]
pub fn post(_key: &str, _body: &[u8], _timeout: u32) -> Result<Vec<u8>> {
    Err(Error::Transport)
}

#[cfg(windows)]
fn configuration(url: &str, key: &str, body: &[u8]) -> Result<Vec<u8>> {
    let quote = |text: &str| serde_json::to_string(text).map_err(|_| Error::InvalidFrame);
    let body = std::str::from_utf8(body).map_err(|_| Error::InvalidFrame)?;
    // This is curl's quoted config syntax over stdin, never shell text or argv.
    Ok(format!("url = {}\nheader = \"Content-Type: application/json\"\nheader = {}\nheader = \"Expect:\"\ndata-binary = {}\n",
        quote(url)?,quote(&format!("Authorization: Bearer {key}"))?,quote(body)?).into_bytes())
}
#[cfg(windows)]
fn command(timeout: u32) -> Result<std::process::Command> {
    let mut command = std::process::Command::new(curl_path()?);
    command.args([
        "--disable",
        "--config",
        "-",
        "--ipv4",
        "--http1.1",
        "--tlsv1.2",
        "--proto",
        "=https",
        "--max-redirs",
        "0",
        "--retry",
        "0",
        "--max-time",
        &format!("{:.3}", timeout as f64 / 1000.0),
        "--connect-timeout",
        &format!("{:.3}", (timeout.min(5000)) as f64 / 1000.0),
        "--max-filesize",
        "16384",
        "--silent",
        "--fail",
        "--write-out",
        "%{http_code}",
    ]);
    Ok(command)
}
#[cfg(windows)]
pub fn post(key: &str, body: &[u8], timeout: u32) -> Result<Vec<u8>> {
    let config = configuration(
        "https://maas.qianwenaiapi.com/compatible-mode/v1/chat/completions",
        key,
        body,
    )?;
    decode(run_owned(command(timeout)?, config, timeout)?)
}
#[cfg(windows)]
fn decode(output: std::process::Output) -> Result<Vec<u8>> {
    if output.status.code() == Some(28) {
        return Err(Error::Timeout);
    }
    if output.status.code() == Some(63) {
        return Err(Error::ResponseLimit);
    }
    if output.stdout.len() < 3 {
        return Err(Error::Transport);
    }
    let (body, status) = output.stdout.split_at(output.stdout.len() - 3);
    let status = std::str::from_utf8(status)
        .ok()
        .and_then(|s| s.parse::<u16>().ok())
        .ok_or(Error::Transport)?;
    if (100..600).contains(&status) && status != 200 {
        return Err(Error::HttpStatus(status));
    }
    if !output.status.success() || status != 200 {
        return Err(Error::Transport);
    }
    if body.len() > crate::MAX_RESPONSE_BYTES {
        return Err(Error::ResponseLimit);
    }
    Ok(body.to_vec())
}

#[cfg(windows)]
fn run_owned(
    mut command: std::process::Command,
    mut payload: Vec<u8>,
    timeout: u32,
) -> Result<std::process::Output> {
    use std::{
        ffi::c_void,
        io::{Read, Write},
        os::windows::{
            io::{AsRawHandle, FromRawHandle, OwnedHandle},
            process::CommandExt,
        },
        process::{Output, Stdio},
        sync::{
            Arc,
            atomic::{AtomicBool, Ordering},
            mpsc,
        },
        thread,
        time::Duration,
    };
    #[link(name = "kernel32")]
    unsafe extern "system" {
        fn GetCurrentProcess() -> *mut c_void;
        fn DuplicateHandle(
            source: *mut c_void,
            handle: *mut c_void,
            target: *mut c_void,
            duplicate: *mut *mut c_void,
            access: u32,
            inherit: i32,
            options: u32,
        ) -> i32;
        fn TerminateProcess(process: *mut c_void, code: u32) -> i32;
    }
    command
        .env_clear()
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::null())
        .creation_flags(0x08000000);
    for name in ["SystemRoot", "WINDIR", "TEMP", "TMP"] {
        if let Some(value) = std::env::var_os(name) {
            command.env(name, value);
        }
    }
    let mut child = command.spawn().map_err(|_| Error::Transport)?;
    let Some(mut input) = child.stdin.take() else {
        let _ = child.kill();
        let _ = child.wait();
        return Err(Error::Transport);
    };
    let Some(output) = child.stdout.take() else {
        let _ = child.kill();
        let _ = child.wait();
        return Err(Error::Transport);
    };
    let mut duplicate = std::ptr::null_mut();
    let current = unsafe { GetCurrentProcess() };
    if unsafe {
        DuplicateHandle(
            current,
            child.as_raw_handle(),
            current,
            &mut duplicate,
            0,
            0,
            2,
        )
    } == 0
    {
        let _ = child.kill();
        let _ = child.wait();
        return Err(Error::Transport);
    }
    let process = unsafe { OwnedHandle::from_raw_handle(duplicate) };
    let expired = Arc::new(AtomicBool::new(false));
    let flag = Arc::clone(&expired);
    let (done, wait) = mpsc::channel();
    let timer = thread::Builder::new()
        .name("native-vision-deadline".into())
        .spawn(move || {
            if matches!(
                wait.recv_timeout(Duration::from_millis(timeout as u64)),
                Err(mpsc::RecvTimeoutError::Timeout)
            ) {
                flag.store(true, Ordering::Release);
                unsafe {
                    TerminateProcess(process.as_raw_handle(), 125);
                }
            }
        });
    let timer = match timer {
        Ok(timer) => timer,
        Err(_) => {
            let _ = child.kill();
            let _ = child.wait();
            return Err(Error::Transport);
        }
    };
    let written = input.write_all(&payload);
    drop(input);
    for byte in &mut payload {
        unsafe {
            std::ptr::write_volatile(byte, 0);
        }
    }
    if written.is_err() {
        let _ = child.kill();
    }
    let mut bytes = Vec::new();
    let read = output
        .take((crate::MAX_RESPONSE_BYTES + 4) as u64)
        .read_to_end(&mut bytes);
    let oversized = bytes.len() > crate::MAX_RESPONSE_BYTES + 3;
    if oversized || read.is_err() {
        let _ = child.kill();
    }
    let status = child.wait();
    let _ = done.send(());
    let _ = timer.join();
    if expired.load(Ordering::Acquire) {
        return Err(Error::Timeout);
    }
    if oversized {
        return Err(Error::ResponseLimit);
    }
    if written.is_err() || read.is_err() {
        return Err(Error::Transport);
    }
    Ok(Output {
        status: status.map_err(|_| Error::Transport)?,
        stdout: bytes,
        stderr: Vec::new(),
    })
}

#[cfg(all(test, windows))]
mod tests {
    use super::*;
    use std::{
        io::{Read, Write},
        net::TcpListener,
        os::windows::process::CommandExt,
        process::{Command, Stdio},
        thread,
        time::{Duration, Instant},
    };
    #[test]
    fn owned_process_deadline_and_stream_limit() {
        // Python is only an inert OS-process fault fixture in this unit test.
        let python =
            std::env::var_os("VV_VISION_HTTP_PYTHON").expect("Set Python for test fixtures only");
        let mut sentinel = Command::new(&python)
            .args(["-I", "-S", "-c", "import time;time.sleep(10)"])
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .creation_flags(0x08000000)
            .spawn()
            .unwrap();
        let mut sleeper = Command::new(&python);
        sleeper.args(["-I", "-S", "-c", "import time;time.sleep(10)"]);
        let started = Instant::now();
        let result = run_owned(sleeper, b"{}".to_vec(), 150);
        let sentinel_alive = sentinel.try_wait().unwrap().is_none();
        let _ = sentinel.kill();
        let _ = sentinel.wait();
        assert!(matches!(result, Err(Error::Timeout)));
        assert!(started.elapsed() < Duration::from_secs(3));
        assert!(sentinel_alive);
        let mut oversized = Command::new(&python);
        oversized.args([
            "-I",
            "-S",
            "-c",
            "import sys;sys.stdout.buffer.write(b'x'*20000)",
        ]);
        assert!(matches!(
            run_owned(oversized, b"{}".to_vec(), 2000),
            Err(Error::ResponseLimit)
        ));
    }
    #[test]
    fn native_curl_posts_exact_bytes_over_loopback_without_argv_credentials() {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        listener.set_nonblocking(true).unwrap();
        let url = format!("http://{}/", listener.local_addr().unwrap());
        let body = br#"{"quote":"a\"b\\c","line":"x\ny"}"#.to_vec();
        let expected = body.clone();
        let server = thread::spawn(move || {
            let started = Instant::now();
            let (mut stream, _) = loop {
                if let Ok(pair) = listener.accept() {
                    break pair;
                }
                assert!(started.elapsed() < Duration::from_secs(4));
                thread::sleep(Duration::from_millis(5));
            };
            stream
                .set_read_timeout(Some(Duration::from_secs(3)))
                .unwrap();
            let mut bytes = Vec::new();
            let mut buf = [0u8; 1024];
            let end = loop {
                let n = stream.read(&mut buf).unwrap();
                assert!(n > 0);
                bytes.extend_from_slice(&buf[..n]);
                if let Some(index) = bytes.windows(4).position(|w| w == b"\r\n\r\n") {
                    break index + 4;
                }
                assert!(bytes.len() < 8192);
            };
            let headers = std::str::from_utf8(&bytes[..end]).unwrap();
            assert!(headers.contains("Authorization: Bearer contract-only"));
            let length = headers
                .lines()
                .find_map(|line| {
                    line.to_ascii_lowercase()
                        .strip_prefix("content-length:")
                        .map(|v| v.trim().parse::<usize>().unwrap())
                })
                .unwrap();
            while bytes.len() - end < length {
                let n = stream.read(&mut buf).unwrap();
                assert!(n > 0);
                bytes.extend_from_slice(&buf[..n]);
            }
            assert_eq!(&bytes[end..end + length], expected);
            stream.write_all(b"HTTP/1.1 200 OK\r\nContent-Length: 11\r\nConnection: close\r\n\r\n{\"ok\":true}").unwrap();
        });
        let mut command = command(3000).unwrap();
        command.args(["--proto", "=http"]);
        assert!(
            !command
                .get_args()
                .any(|arg| arg.to_string_lossy().contains("contract-only"))
        );
        let response = run_owned(
            command,
            configuration(&url, "contract-only", &body).unwrap(),
            3000,
        )
        .and_then(decode);
        server.join().unwrap();
        assert_eq!(response.unwrap(), br#"{"ok":true}"#);
    }
}

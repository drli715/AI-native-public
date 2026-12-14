//! Host-side client of the same route recovery module Minecraft calls directly.

use std::fmt;
use std::io::{self, BufRead, BufReader, BufWriter, Write};
use std::path::Path;
use std::process::{Child, ChildStdin, Command, Stdio};
use std::sync::mpsc::{self, Receiver, RecvTimeoutError};
use std::thread;
use std::time::Duration;

pub const TAG: &str = "route-recovery";
const CLASS: &str = "org.ainative.strategy.modules.RouteRecoveryBridge";
const RESPONSE_TIMEOUT: Duration = Duration::from_secs(10);

#[derive(Clone, Copy, Debug)]
pub struct RouteConfig {
    pub stall_ticks: u32,
    pub retry_ticks: u32,
    pub max_sample_gap: u32,
    pub minimum_progress: f64,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum RouteDecision {
    Continue,
    Stalled,
    CoolingDown,
}

impl RouteDecision {
    pub const fn as_str(self) -> &'static str {
        match self {
            Self::Continue => "continue",
            Self::Stalled => "stalled",
            Self::CoolingDown => "cooling-down",
        }
    }
}

pub struct RouteRecovery {
    child: Child,
    input: BufWriter<ChildStdin>,
    responses: Receiver<io::Result<String>>,
    max_tick: u64,
    usable: bool,
}

impl RouteRecovery {
    pub fn open(
        java: &Path,
        class_path: &Path,
        run_id: &str,
        config: RouteConfig,
    ) -> io::Result<Self> {
        if run_id.is_empty()
            || run_id.len() > 128
            || !run_id
                .bytes()
                .all(|byte| byte.is_ascii_alphanumeric() || matches!(byte, b'_' | b'-'))
            || [
                config.stall_ticks,
                config.retry_ticks,
                config.max_sample_gap,
            ]
            .iter()
            .any(|&value| value == 0 || value > i32::MAX as u32)
            || !config.minimum_progress.is_finite()
            || config.minimum_progress <= 0.0
        {
            return Err(io::Error::new(
                io::ErrorKind::InvalidInput,
                "invalid route recovery run ID or config",
            ));
        }

        let mut child = Command::new(java)
            .arg("-cp")
            .arg(class_path)
            .arg(CLASS)
            .arg(run_id)
            .arg(config.stall_ticks.to_string())
            .arg(config.retry_ticks.to_string())
            .arg(config.max_sample_gap.to_string())
            .arg(config.minimum_progress.to_string())
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .spawn()?;
        let input = BufWriter::new(child.stdin.take().expect("piped recovery stdin"));
        let stdout = child.stdout.take().expect("piped recovery stdout");
        let (sender, responses) = mpsc::sync_channel(1);
        let recovery = Self {
            child,
            input,
            responses,
            max_tick: i64::MAX as u64 - u64::from(config.retry_ticks),
            usable: true,
        };
        thread::Builder::new().name(TAG.into()).spawn(move || {
            for line in BufReader::new(stdout).lines() {
                let failed = line.is_err();
                if sender.send(line).is_err() || failed {
                    break;
                }
            }
        })?;
        if recovery.receive()? != format!("ready 1 {TAG} {run_id}") {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "unexpected route recovery handshake",
            ));
        }
        Ok(recovery)
    }

    pub fn sample(
        &mut self,
        candidate_id: u64,
        tick: u64,
        remaining_distance: f64,
    ) -> io::Result<RouteDecision> {
        if tick > self.max_tick || !remaining_distance.is_finite() || remaining_distance < 0.0 {
            return Err(io::Error::new(
                io::ErrorKind::InvalidInput,
                "invalid route recovery sample",
            ));
        }
        self.request(
            format_args!("sample {candidate_id} {tick} {remaining_distance}"),
            |response| match response {
                "continue" => Some(RouteDecision::Continue),
                "stalled" => Some(RouteDecision::Stalled),
                "cooling-down" => Some(RouteDecision::CoolingDown),
                _ => None,
            },
        )
    }

    pub fn clear(&mut self) -> io::Result<()> {
        self.request(format_args!("clear"), |response| {
            (response == "cleared").then_some(())
        })
    }

    pub fn close(mut self) -> io::Result<()> {
        self.request(format_args!("close"), |response| {
            (response == "closed").then_some(())
        })?;
        if !self.child.wait()?.success() {
            return Err(io::Error::other("route recovery did not close normally"));
        }
        Ok(())
    }

    fn request<T>(
        &mut self,
        command: fmt::Arguments<'_>,
        decode: impl FnOnce(&str) -> Option<T>,
    ) -> io::Result<T> {
        // A failed request may still have changed the JVM state or left a late response.
        if !std::mem::replace(&mut self.usable, false) {
            return Err(io::Error::other(
                "route recovery session cannot be reused after a failed request",
            ));
        }
        writeln!(self.input, "{command}")?;
        self.input.flush()?;
        let value = decode(&self.receive()?).ok_or_else(|| {
            io::Error::new(
                io::ErrorKind::InvalidData,
                "unexpected route recovery response",
            )
        })?;
        self.usable = true;
        Ok(value)
    }

    fn receive(&self) -> io::Result<String> {
        self.responses
            .recv_timeout(RESPONSE_TIMEOUT)
            .map_err(|error| match error {
                RecvTimeoutError::Timeout => {
                    io::Error::new(io::ErrorKind::TimedOut, "route recovery response timed out")
                }
                RecvTimeoutError::Disconnected => io::Error::new(
                    io::ErrorKind::UnexpectedEof,
                    "route recovery process stopped",
                ),
            })?
    }
}

impl Drop for RouteRecovery {
    fn drop(&mut self) {
        if matches!(self.child.try_wait(), Ok(None)) && self.child.kill().is_ok() {
            let _ = self.child.wait();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::{RouteConfig, RouteDecision, RouteRecovery};
    use std::env;
    use std::path::PathBuf;

    #[test]
    #[ignore = "requires Java 17 and compiled route recovery classes"]
    fn samples_original_java_policy_through_bridge() {
        let java = PathBuf::from(env::var_os("ROUTE_RECOVERY_JAVA").expect("Java executable"));
        let classes =
            PathBuf::from(env::var_os("ROUTE_RECOVERY_CLASSES").expect("compiled Java classes"));
        let config = RouteConfig {
            stall_ticks: 2,
            retry_ticks: 4,
            max_sample_gap: 2,
            minimum_progress: 0.4,
        };
        let mut recovery =
            RouteRecovery::open(&java, &classes, "route-bridge-test", config).unwrap();
        let a = u64::MAX;
        let b = 2;
        use RouteDecision::{Continue, CoolingDown, Stalled};
        for (candidate, tick, distance, expected) in [
            (a, 10, 9.0, Continue),
            (a, 11, 9.0, Continue),
            (a, 11, 9.0, Continue), // A duplicate tick does not count toward a stall.
            (a, 12, 8.5, Continue), // Sufficient progress resets the stall count.
            (a, 13, 8.5, Continue),
            (a, 16, 8.5, Continue), // A gap resets the sampling window.
            (a, 17, 8.5, Continue),
            (a, 18, 8.5, Stalled),
            (a, 19, 8.5, CoolingDown),
            (b, 19, 7.0, Continue),
            (a, 20, 8.5, CoolingDown),
        ] {
            assert_eq!(
                recovery.sample(candidate, tick, distance).unwrap(),
                expected
            );
        }
        recovery.clear().unwrap();
        assert_eq!(recovery.sample(a, 21, 8.5).unwrap(), CoolingDown);
        assert_eq!(recovery.sample(a, 22, 8.5).unwrap(), Continue);
        assert!(recovery.sample(a, 23, f64::NAN).is_err());
        assert_eq!(recovery.sample(a, 23, 8.5).unwrap(), Continue);
        recovery.close().unwrap();
    }
}

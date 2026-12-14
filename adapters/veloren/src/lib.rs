//! Windows x64 owner-thread bridge to Native Agent 0.17.0 / ABI 1.15.
//!
//! The game supplies copied POD snapshots and confirms its own effects. This
//! crate does not query ECS, move characters, or turn cancellation into success.
//! The module and all runtime handles live together. No function pointer escapes.
//!
//! ```compile_fail
//! fn requires_send<T: Send>() {}
//! requires_send::<veloren_native_agent::Core>();
//! ```
//! ```compile_fail
//! fn requires_sync<T: Sync>() {}
//! requires_sync::<veloren_native_agent::Core>();
//! ```
#![cfg(windows)]
#![deny(unsafe_op_in_unsafe_fn)]

#[cfg(not(target_arch = "x86_64"))]
compile_error!("The frozen bridge supports Windows x64 only");

#[path = "ffi.rs"]
#[rustfmt::skip]
pub mod wire;

pub mod gamer;
pub mod npc;
pub mod npc_host;
pub mod route_recovery;
pub mod semantic;
pub mod teammate;
pub mod teammate_host;

use std::collections::BTreeSet;
use std::ffi::{CString, c_void};
use std::fmt;
use std::marker::PhantomData;
use std::os::windows::ffi::OsStrExt;
use std::path::Path;
use std::rc::Rc;
use std::thread::{self, ThreadId};
use wire::*;

#[derive(Debug)]
pub enum Error {
    Status(u32),
    Load(String),
    MissingSymbol(String),
    Version(String),
}
impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Status(code) => write!(f, "Native Agent status {code}"),
            Self::Load(message) | Self::Version(message) => f.write_str(message),
            Self::MissingSymbol(name) => write!(f, "Missing locked export: {name}"),
        }
    }
}
impl std::error::Error for Error {}
pub type Result<T> = std::result::Result<T, Error>;
fn status(code: u32) -> Result<()> {
    if code == NA_OK {
        Ok(())
    } else {
        Err(Error::Status(code))
    }
}

#[link(name = "kernel32")]
unsafe extern "system" {
    fn LoadLibraryExW(path: *const u16, file: *mut c_void, flags: u32) -> *mut c_void;
    fn GetProcAddress(module: *mut c_void, name: *const i8) -> *mut c_void;
    fn FreeLibrary(module: *mut c_void) -> i32;
    #[cfg(test)]
    fn GetModuleHandleW(path: *const u16) -> *mut c_void;
}

struct Module {
    handle: *mut c_void,
    functions: Option<wire::Functions>,
}
impl Module {
    fn load(path: &Path) -> Result<Self> {
        // Canonical absolute path; dependencies may come only from this DLL's
        // directory or System32, never the current directory or arbitrary PATH.
        let path = path
            .canonicalize()
            .map_err(|e| Error::Load(e.to_string()))?;
        let wide: Vec<u16> = path.as_os_str().encode_wide().chain(Some(0)).collect();
        let handle = unsafe { LoadLibraryExW(wide.as_ptr(), std::ptr::null_mut(), 0x100 | 0x800) };
        if handle.is_null() {
            return Err(Error::Load(std::io::Error::last_os_error().to_string()));
        }
        let mut module = Self {
            handle,
            functions: None,
        };
        // Bootstrap versions before any runtime creation or optional calls.
        let abi = unsafe {
            std::mem::transmute::<*mut c_void, unsafe extern "C" fn(*mut u32, *mut u32) -> u32>(
                module.symbol("na_abi_version")?,
            )
        };
        let version = unsafe {
            std::mem::transmute::<*mut c_void, unsafe extern "C" fn(*mut i8, u32, *mut u32) -> u32>(
                module.symbol("na_get_version")?,
            )
        };
        let (mut major, mut minor) = (0, 0);
        status(unsafe { abi(&mut major, &mut minor) })?;
        if (major, minor) != (NA_ABI_MAJOR, NA_ABI_MINOR) {
            return Err(Error::Version(format!(
                "Expected ABI 1.15, received {major}.{minor}"
            )));
        }
        let mut text = [0i8; 32];
        let mut required = 0;
        status(unsafe { version(text.as_mut_ptr(), text.len() as u32, &mut required) })?;
        if required != 7 || &text[..7] != [48, 46, 49, 55, 46, 48, 0] {
            return Err(Error::Version("Expected core 0.17.0".into()));
        }
        for name in LOCKED_SYMBOLS {
            module.symbol(name)?;
        }
        module.functions = Some(wire::Functions::load(&module)?);
        Ok(module)
    }
    fn symbol(&self, name: &str) -> Result<*mut c_void> {
        let name_c = CString::new(name).map_err(|e| Error::Load(e.to_string()))?;
        let address = unsafe { GetProcAddress(self.handle, name_c.as_ptr()) };
        if address.is_null() {
            Err(Error::MissingSymbol(name.into()))
        } else {
            Ok(address)
        }
    }
    fn api(&self) -> &wire::Functions {
        self.functions.as_ref().expect("validated module")
    }
}
impl Drop for Module {
    fn drop(&mut self) {
        // Every path here either has no runtime or follows successful destroy.
        unsafe {
            FreeLibrary(self.handle);
        }
    }
}

/// Owns one DLL reference and one runtime. Call all methods on its owner thread.
/// Inputs/outputs are caller-owned C-layout numeric POD; the DLL copies inputs.
/// Scalar handles are valid only within this Core's live runtime. Never persist
/// them or transfer them to another Core; use game/session identities for saves.
pub struct Core {
    module: Option<Module>,
    runtime: u64,
    owner: ThreadId,
    leases: BTreeSet<u64>,
    _not_send_sync: PhantomData<Rc<()>>,
}
impl Core {
    pub fn open(path: impl AsRef<Path>, max_agents: u32) -> Result<Self> {
        let module = Module::load(path.as_ref())?;
        let config = na_runtime_config {
            struct_size: std::mem::size_of::<na_runtime_config>() as u32,
            abi_major: NA_ABI_MAJOR,
            abi_minor: NA_ABI_MINOR,
            max_agents,
        };
        let mut runtime = 0;
        status(unsafe { module.api().na_runtime_create(&config, &mut runtime) })?;
        Ok(Self {
            module: Some(module),
            runtime,
            owner: thread::current().id(),
            leases: BTreeSet::new(),
            _not_send_sync: PhantomData,
        })
    }
    fn api(&self) -> Result<&wire::Functions> {
        if thread::current().id() != self.owner {
            return Err(Error::Status(NA_WRONG_THREAD));
        }
        self.module
            .as_ref()
            .map(Module::api)
            .ok_or(Error::Status(NA_INVALID_HANDLE))
    }
    pub fn now_ns(&self) -> Result<u64> {
        let mut time = 0;
        status(unsafe { self.api()?.na_monotonic_ns(&mut time) })?;
        Ok(time)
    }
    pub fn runtime_info(&self) -> Result<na_runtime_info> {
        let mut out = na_runtime_info::new();
        status(unsafe { self.api()?.na_runtime_get_info(self.runtime, &mut out) })?;
        Ok(out)
    }
    pub fn preflight(
        &self,
        manifest: &na_adapter_manifest,
        directions: u32,
    ) -> Result<na_adapter_report> {
        let mut out = na_adapter_report::new();
        status(unsafe {
            self.api()?
                .na_adapter_preflight(manifest, directions, &mut out)
        })?;
        Ok(out)
    }
    pub fn attach(&mut self, config: &na_host_config) -> Result<u64> {
        let mut out = 0;
        status(unsafe { self.api()?.na_host_attach(self.runtime, config, &mut out) })?;
        Ok(out)
    }
    pub fn detach(&mut self, host: u64) -> Result<()> {
        status(unsafe { self.api()?.na_host_detach(self.runtime, host) })
    }
    pub fn host_info(&self, host: u64) -> Result<na_host_info> {
        let mut out = na_host_info::new();
        status(unsafe { self.api()?.na_host_get_info(self.runtime, host, &mut out) })?;
        Ok(out)
    }
    pub fn event(&mut self, host: u64, event: &na_host_event_data) -> Result<()> {
        status(unsafe { self.api()?.na_host_event(self.runtime, host, event) })
    }
    pub fn session(&mut self, host: u64, config: &na_session_config) -> Result<u64> {
        let mut out = 0;
        status(unsafe {
            self.api()?
                .na_session_create(self.runtime, host, config, &mut out)
        })?;
        Ok(out)
    }
    pub fn destroy_session(&mut self, session: u64) -> Result<()> {
        status(unsafe { self.api()?.na_session_destroy(self.runtime, session) })
    }
    pub fn bind(&mut self, session: u64, binding: &na_agent_binding) -> Result<u64> {
        let mut out = 0;
        status(unsafe {
            self.api()?
                .na_agent_bind(self.runtime, session, binding, &mut out)
        })?;
        Ok(out)
    }
    pub fn unbind(&mut self, agent: u64) -> Result<()> {
        status(unsafe { self.api()?.na_agent_unbind(self.runtime, agent) })
    }
    pub fn agent_info(&self, agent: u64) -> Result<na_agent_info> {
        let mut out = na_agent_info::new();
        status(unsafe { self.api()?.na_agent_get_info(self.runtime, agent, &mut out) })?;
        Ok(out)
    }
    pub fn observe(&mut self, agent: u64, observation: &na_observation) -> Result<()> {
        status(unsafe {
            self.api()?
                .na_agent_observe(self.runtime, agent, observation)
        })
    }
    pub fn submit(&mut self, agent: u64, action: &na_action) -> Result<u64> {
        let mut out = 0;
        status(unsafe {
            self.api()?
                .na_action_submit(self.runtime, agent, action, &mut out)
        })?;
        Ok(out)
    }
    pub fn action_info(&self, action: u64) -> Result<na_action_info> {
        let mut out = na_action_info::new();
        status(unsafe { self.api()?.na_action_get(self.runtime, action, &mut out) })?;
        Ok(out)
    }
    pub fn prepare(
        &mut self,
        action: u64,
        operation: u32,
        deadline_ns: u64,
    ) -> Result<na_dispatch> {
        if self.leases.len() >= NA_MAX_DISPATCHES as usize {
            return Err(Error::Status(NA_BACKPRESSURE));
        }
        let mut out = na_dispatch::new();
        status(unsafe {
            self.api()?
                .na_action_prepare(self.runtime, action, operation, deadline_ns, &mut out)
        })?;
        self.leases.insert(out.lease);
        Ok(out)
    }
    pub fn check(&self, lease: u64) -> Result<()> {
        if !self.leases.contains(&lease) {
            return Err(Error::Status(NA_INVALID_HANDLE));
        }
        status(unsafe { self.api()?.na_dispatch_check(self.runtime, lease) })
    }
    /// `None` consumes a lost exchange and preserves an unknown outcome. The
    /// returned error must not cause a non-idempotent game action to be retried.
    pub fn complete(
        &mut self,
        lease: u64,
        reply: Option<&na_command_reply>,
    ) -> Result<na_action_info> {
        if !self.leases.contains(&lease) {
            return Err(Error::Status(NA_INVALID_HANDLE));
        }
        let mut out = na_action_info::new();
        let pointer = reply.map_or(std::ptr::null(), |r| r as *const _);
        let code = unsafe {
            self.api()?
                .na_action_complete(self.runtime, lease, pointer, &mut out)
        };
        // Invalid shape retains the lease; semantic rejection may consume it.
        // Query its actual existence rather than guessing from the status code.
        if unsafe { self.api()?.na_dispatch_check(self.runtime, lease) } == NA_INVALID_HANDLE {
            self.leases.remove(&lease);
        }
        status(code)?;
        Ok(out)
    }
    pub fn cancel(&mut self, action: u64) -> Result<()> {
        status(unsafe { self.api()?.na_action_cancel(self.runtime, action) })
    }
    pub fn release(&mut self, action: u64) -> Result<()> {
        status(unsafe { self.api()?.na_action_release(self.runtime, action) })
    }
    /// Fails with BUSY while an exchange still needs a receipt. On failure the
    /// object remains usable; on success every later operation rejects the handle.
    pub fn close(&mut self) -> Result<()> {
        let api = self.api()?;
        status(unsafe { api.na_runtime_destroy(self.runtime) })?;
        self.runtime = 0;
        self.module.take();
        Ok(())
    }
}
impl Drop for Core {
    fn drop(&mut self) {
        if self.module.is_none() {
            return;
        }
        // No callbacks/workers are exposed by this bridge. Outstanding dispatches
        // can therefore be drained on the owner thread without waiting.
        for lease in self.leases.iter().copied().collect::<Vec<_>>() {
            let _ = self.complete(lease, None);
        }
        if self.close().is_err() {
            // Fail closed: a live runtime must never execute code from an unloaded
            // module. Keep the module resident on unexpected core cleanup failure.
            if let Some(module) = self.module.take() {
                std::mem::forget(module);
            }
        }
    }
}

#[cfg(test)]
static CALLED: std::sync::Mutex<BTreeSet<&'static str>> = std::sync::Mutex::new(BTreeSet::new());
#[cfg(test)]
fn record_call(name: &'static str) {
    CALLED.lock().unwrap().insert(name);
}
#[cfg(test)]
mod tests;

//! V06 bounded owner-thread application ABI. No server objects cross this ABI.
use crate::{Error, Result, wire::*};
use std::{ffi::c_void, marker::PhantomData, os::windows::ffi::OsStrExt, path::Path, rc::Rc};
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct View {
    pub size: u64,
    pub version: u64,
    pub role: u64,
    pub flags: u64,
    pub world: u64,
    pub character: u64,
    pub uid: u64,
    pub tick: u64,
    pub now_ns: u64,
    pub sampled_ns: u64,
    pub peer_uid: u64,
    pub food: u64,
    pub potions: u64,
    pub position: [f64; 3],
    pub home: [f64; 3],
    pub peer: [f64; 3],
    pub health: f64,
    pub roster: [u64; 4],
}
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Event {
    pub size: u64,
    pub kind: u64,
    pub id: u64,
    pub world: u64,
    pub character: u64,
    pub source_role: u64,
    pub source_character: u64,
    pub recipient_role: u64,
    pub value: u64,
    pub deadline: u64,
}
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Memory {
    pub w: [u64; 160],
}
impl Default for Memory {
    fn default() -> Self {
        Self { w: [0; 160] }
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Command {
    pub size: u64,
    pub kind: u64,
    pub id: u64,
    pub peer: u64,
    pub direction: [f64; 3],
}
const _: () = assert!(
    size_of::<View>() == 216
        && size_of::<Event>() == 80
        && size_of::<Memory>() == 1280
        && size_of::<Command>() == 56
);
type Init = unsafe extern "C" fn(*const View, *mut Memory) -> u32;
type Validate = unsafe extern "C" fn(*const View, *const Memory) -> u32;
type Apply = unsafe extern "C" fn(*const View, *const Event, *mut Memory) -> u32;
type Choose = unsafe extern "C" fn(*const View, *mut Memory, *mut Command) -> u32;
type Receipt = unsafe extern "C" fn(*mut Memory, u64, u32) -> u32;
type Read = unsafe extern "C" fn(*const View, *const Memory, u64, u64, u64, u64, *mut u64) -> u32;
#[link(name = "kernel32")]
unsafe extern "system" {
    fn LoadLibraryExW(p: *const u16, f: *mut c_void, flags: u32) -> *mut c_void;
    fn GetProcAddress(m: *mut c_void, n: *const i8) -> *mut c_void;
    fn FreeLibrary(m: *mut c_void) -> i32;
}
struct Module(*mut c_void);
impl Drop for Module {
    fn drop(&mut self) {
        unsafe {
            FreeLibrary(self.0);
        }
    }
}
impl Module {
    fn symbol(&self, n: &std::ffi::CStr) -> Result<*mut c_void> {
        let p = unsafe { GetProcAddress(self.0, n.as_ptr()) };
        if p.is_null() {
            Err(Error::MissingSymbol(n.to_string_lossy().into()))
        } else {
            Ok(p)
        }
    }
}
pub struct Controller {
    _module: Module,
    init: Init,
    validate: Validate,
    apply: Apply,
    choose: Choose,
    result: Receipt,
    read: Read,
    pub memory: Memory,
    owner: std::thread::ThreadId,
    _local: PhantomData<Rc<()>>,
}
impl Controller {
    pub fn load(path: &Path, v: &View, saved: Option<Memory>) -> Result<Self> {
        let p = path
            .canonicalize()
            .map_err(|e| Error::Load(e.to_string()))?;
        let w: Vec<u16> = p.as_os_str().encode_wide().chain(Some(0)).collect();
        let raw = unsafe { LoadLibraryExW(w.as_ptr(), std::ptr::null_mut(), 0x100 | 0x800) };
        if raw.is_null() {
            return Err(Error::Load(std::io::Error::last_os_error().to_string()));
        }
        let m = Module(raw);
        let abi = unsafe {
            std::mem::transmute::<*mut c_void, unsafe extern "C" fn() -> u64>(m.symbol(c"vn_abi")?)
        };
        if unsafe { abi() } != ((1u64 << 48) | (216u64 << 32) | (1280u64 << 16) | 56) {
            return Err(Error::Version("NPC ABI mismatch".into()));
        }
        let mut c = Self {
            init: unsafe { std::mem::transmute::<*mut c_void, Init>(m.symbol(c"vn_init")?) },
            validate: unsafe {
                std::mem::transmute::<*mut c_void, Validate>(m.symbol(c"vn_validate")?)
            },
            apply: unsafe { std::mem::transmute::<*mut c_void, Apply>(m.symbol(c"vn_apply")?) },
            choose: unsafe { std::mem::transmute::<*mut c_void, Choose>(m.symbol(c"vn_choose")?) },
            result: unsafe { std::mem::transmute::<*mut c_void, Receipt>(m.symbol(c"vn_result")?) },
            read: unsafe { std::mem::transmute::<*mut c_void, Read>(m.symbol(c"vn_read")?) },
            _module: m,
            memory: saved.unwrap_or_default(),
            owner: std::thread::current().id(),
            _local: PhantomData,
        };
        let code = if saved.is_some() {
            unsafe { (c.validate)(v, &c.memory) }
        } else {
            unsafe { (c.init)(v, &mut c.memory) }
        };
        if code != 0 {
            return Err(Error::Status(NA_CORRUPT_DATA));
        }
        Ok(c)
    }
    fn owner(&self) -> Result<()> {
        if self.owner == std::thread::current().id() {
            Ok(())
        } else {
            Err(Error::Status(NA_WRONG_THREAD))
        }
    }
    pub fn event(&mut self, v: &View, e: &Event) -> Result<u32> {
        self.owner()?;
        let old = self.memory;
        let mut next = old;
        let mut replay = old;
        let a = unsafe { (self.apply)(v, e, &mut next) };
        let b = unsafe { (self.apply)(v, e, &mut replay) };
        if a != b || next != replay || (a != 0 && next != old) {
            return Err(Error::Status(NA_CONFLICT));
        }
        self.memory = next;
        Ok(a)
    }
    pub fn choose(&mut self, v: &View) -> Result<Option<Command>> {
        self.owner()?;
        let mut c = Command::default();
        let code = unsafe { (self.choose)(v, &mut self.memory, &mut c) };
        if code == 8 {
            return Ok(None);
        }
        if code != 0 {
            return Err(Error::Status(NA_PERMISSION_DENIED));
        }
        Ok(Some(c))
    }
    pub fn result(&mut self, id: u64, result: u32) -> Result<()> {
        self.owner()?;
        if unsafe { (self.result)(&mut self.memory, id, result) } == 0 {
            Ok(())
        } else {
            Err(Error::Status(NA_CONFLICT))
        }
    }
    pub fn read(
        &self,
        v: &View,
        role: u64,
        character: u64,
        scope: u64,
        subject: u64,
    ) -> Result<(u32, u64)> {
        self.owner()?;
        let mut out = u64::MAX;
        let code =
            unsafe { (self.read)(v, &self.memory, role, character, scope, subject, &mut out) };
        Ok((code, out))
    }
}

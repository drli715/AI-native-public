//! V05 C++ application policy. No ECS references or server truth cross this ABI.
//! The game adapter verifies party membership and native receipts before calling
//! this owner-thread controller. A successful order is not a game effect.
use crate::{Error, Result, wire::*};
use std::{ffi::c_void, marker::PhantomData, os::windows::ffi::OsStrExt, path::Path, rc::Rc};

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct View {
    pub size: u32,
    pub version: u32,
    pub flags: u32,
    pub blocked: u32,
    pub world: u64,
    pub uid: u64,
    pub leader_uid: u64,
    pub target_uid: u64,
    pub tick: u64,
    pub now_ns: u64,
    pub sampled_ns: u64,
    pub position: [f64; 3],
    pub leader: [f64; 3],
    pub target: [f64; 3],
    pub health: f64,
    pub target_health: f64,
}
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Event {
    pub size: u32,
    pub kind: u32,
    pub id: u64,
    pub world: u64,
    pub uid: u64,
    pub actor_uid: u64,
    pub deadline_tick: u64,
    pub goal: [f64; 3],
}
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Memory {
    world: u64,
    uid: u64,
    leader_uid: u64,
    event_id: u64,
    action_id: u64,
    pending: u64,
    last_event: Event,
    last_position: [f64; 3],
    mode: u32,
    owner: u32,
    online: u32,
    unknown: u32,
    actions: u32,
    stalls: u32,
    turns: u32,
    initialized: u32,
}
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Command {
    pub size: u32,
    pub kind: u32,
    pub id: u64,
    pub order_id: u64,
    pub target_uid: u64,
    pub direction: [f64; 3],
    pub jump: u32,
    pub owner: u32,
}
const _: () = assert!(
    size_of::<View>() == 160
        && size_of::<Event>() == 72
        && size_of::<Memory>() == 176
        && size_of::<Command>() == 64
);
type Init = unsafe extern "C" fn(*const View, *mut Memory) -> u32;
type Apply = unsafe extern "C" fn(*const View, *const Event, *mut Memory) -> u32;
type Choose = unsafe extern "C" fn(u32, *const View, *mut Memory, *mut Command) -> u32;
type Receipt = unsafe extern "C" fn(*mut Memory, u64, u32) -> u32;
#[link(name = "kernel32")]
unsafe extern "system" {
    fn LoadLibraryExW(path: *const u16, file: *mut c_void, flags: u32) -> *mut c_void;
    fn GetProcAddress(module: *mut c_void, name: *const i8) -> *mut c_void;
    fn FreeLibrary(module: *mut c_void) -> i32;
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
    fn symbol(&self, name: &std::ffi::CStr) -> Result<*mut c_void> {
        let p = unsafe { GetProcAddress(self.0, name.as_ptr()) };
        if p.is_null() {
            Err(Error::MissingSymbol(name.to_string_lossy().into()))
        } else {
            Ok(p)
        }
    }
}
pub struct Controller {
    _module: Module,
    init: Init,
    apply: Apply,
    choose: Choose,
    receipt: Receipt,
    memory: Memory,
    thread: std::thread::ThreadId,
    _not_send: PhantomData<Rc<()>>,
}
impl Controller {
    pub fn load(path: &Path, view: &View) -> Result<Self> {
        let path = path
            .canonicalize()
            .map_err(|e| Error::Load(e.to_string()))?;
        let wide: Vec<u16> = path.as_os_str().encode_wide().chain(Some(0)).collect();
        let raw = unsafe { LoadLibraryExW(wide.as_ptr(), std::ptr::null_mut(), 0x100 | 0x800) };
        if raw.is_null() {
            return Err(Error::Load(std::io::Error::last_os_error().to_string()));
        }
        let module = Module(raw);
        let abi = unsafe {
            std::mem::transmute::<*mut c_void, unsafe extern "C" fn() -> u64>(
                module.symbol(c"vt_abi")?,
            )
        };
        if unsafe { abi() } != ((1u64 << 48) | (160u64 << 32) | (176u64 << 16) | 64) {
            return Err(Error::Version("Teammate application ABI mismatch".into()));
        }
        let mut c = Self {
            init: unsafe { std::mem::transmute::<*mut c_void, Init>(module.symbol(c"vt_init")?) },
            apply: unsafe {
                std::mem::transmute::<*mut c_void, Apply>(module.symbol(c"vt_apply")?)
            },
            choose: unsafe {
                std::mem::transmute::<*mut c_void, Choose>(module.symbol(c"vt_choose")?)
            },
            receipt: unsafe {
                std::mem::transmute::<*mut c_void, Receipt>(module.symbol(c"vt_result")?)
            },
            _module: module,
            memory: Memory::default(),
            thread: std::thread::current().id(),
            _not_send: PhantomData,
        };
        if unsafe { (c.init)(view, &mut c.memory) } != 0 {
            return Err(Error::Status(NA_INVALID_ARGUMENT));
        }
        Ok(c)
    }
    fn owner(&self) -> Result<()> {
        if std::thread::current().id() == self.thread {
            Ok(())
        } else {
            Err(Error::Status(NA_WRONG_THREAD))
        }
    }
    /// False means an identical event was already accepted. The game must never
    /// execute it a second time. A disconnect event originates locally only.
    pub fn apply_authorized(&mut self, view: &View, event: &Event) -> Result<bool> {
        self.owner()?;
        let before = self.memory;
        let mut next = before;
        let mut replay = before;
        let a = unsafe { (self.apply)(view, event, &mut next) };
        let b = unsafe { (self.apply)(view, event, &mut replay) };
        if a != b || next != replay {
            return Err(Error::Status(NA_CONFLICT));
        }
        match a {
            0 => {
                self.memory = next;
                Ok(true)
            }
            2 if next == before => Ok(false),
            _ if next != before => Err(Error::Status(NA_CONFLICT)),
            _ => Err(Error::Status(match a {
                5 => NA_PERMISSION_DENIED,
                7 => NA_BUSY,
                _ => NA_INVALID_ARGUMENT,
            })),
        }
    }
    pub fn choose(&mut self, policy: u32, view: &View) -> Result<Command> {
        self.owner()?;
        let mut next = self.memory;
        let mut replay = self.memory;
        let mut a = Command::default();
        let mut b = Command::default();
        let ra = unsafe { (self.choose)(policy, view, &mut next, &mut a) };
        let rb = unsafe { (self.choose)(policy, view, &mut replay, &mut b) };
        if ra != rb || a != b || next != replay {
            return Err(Error::Status(NA_CONFLICT));
        }
        if ra != 0 {
            return Err(Error::Status(if ra == 7 {
                NA_BUSY
            } else {
                NA_INVALID_ARGUMENT
            }));
        }
        validate(a)?;
        self.memory = next;
        Ok(a)
    }
    /// Only call after an independently verified native effect/cancellation,
    /// or result=2 to preserve an unknown outcome and block future dispatch.
    pub fn native_result(&mut self, action_id: u64, result: u32) -> Result<()> {
        self.owner()?;
        let mut next = self.memory;
        if unsafe { (self.receipt)(&mut next, action_id, result) } != 0 {
            return Err(Error::Status(NA_CONFLICT));
        }
        self.memory = next;
        Ok(())
    }
    pub fn action_count(&self) -> u32 {
        self.memory.actions
    }
    pub fn manual(&self) -> bool {
        self.memory.owner == 0
    }
}
pub fn validate(c: Command) -> Result<()> {
    let n = c.direction.iter().map(|x| x * x).sum::<f64>();
    if c.size != size_of::<Command>() as u32
        || c.kind > 2
        || c.jump > 1
        || c.owner > 1
        || !c.direction.iter().all(|x| x.is_finite())
        || (c.owner == 0 && (c.id != 0 || c.kind != 0 || c.jump != 0))
        || (c.owner == 1 && c.id == 0)
        || (c.kind == 0 && (n != 0.0 || c.target_uid != 0 || c.jump != 0))
        || (c.kind != 0 && (n - 1.0).abs() > 1e-6)
        || (c.kind == 1 && (c.direction[2] != 0.0 || c.target_uid != 0))
        || (c.kind == 2 && (c.target_uid == 0 || c.jump != 0))
    {
        return Err(Error::Status(NA_INVALID_ARGUMENT));
    }
    Ok(())
}

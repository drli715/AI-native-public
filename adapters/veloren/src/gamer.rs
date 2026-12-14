//! V04 application ABI and eight-field player contract. V02 remains unchanged.
use crate::{Core, Error, Result, semantic, wire::*};
use std::{collections::BTreeMap, ffi::c_void, os::windows::ffi::OsStrExt, path::Path};

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct View {
    pub size: u32,
    pub version: u32,
    pub family: u32,
    pub flags: u32,
    pub sequence: u64,
    pub uid: u64,
    pub target_uid: u64,
    pub slot: i64,
    pub item_count: u32,
    pub reserved: u32,
    pub position: [f64; 3],
    pub home: [f64; 3],
    pub goal: [f64; 3],
    pub target: [f64; 3],
    pub health: f64,
    pub target_health: f64,
}
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Memory {
    pub phase: u32,
    pub seen: u32,
    pub decisions: u64,
    pub last_position: [f64; 3],
    pub stalls: u32,
    pub turns: u32,
    pub reserved: [f64; 4],
}
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Command {
    pub size: u32,
    pub kind: u32,
    pub direction: [f64; 3],
    pub argument: u64,
    pub finish_proposal: u32,
    pub phase: u32,
}
const _: () =
    assert!(size_of::<View>() == 168 && size_of::<Memory>() == 80 && size_of::<Command>() == 48);
type Choose = unsafe extern "C" fn(u32, *const View, *mut Memory, *mut Command) -> u32;
type Aim = unsafe extern "C" fn(*const View, u64, *mut f64) -> u32;
#[link(name = "kernel32")]
unsafe extern "system" {
    fn LoadLibraryExW(path: *const u16, file: *mut c_void, flags: u32) -> *mut c_void;
    fn GetProcAddress(module: *mut c_void, name: *const i8) -> *mut c_void;
    fn FreeLibrary(module: *mut c_void) -> i32;
}
pub struct Policy {
    module: *mut c_void,
    choose: Choose,
    aim: Aim,
}
impl Policy {
    pub fn load(path: &Path) -> Result<Self> {
        let path = path
            .canonicalize()
            .map_err(|e| Error::Load(e.to_string()))?;
        let wide: Vec<u16> = path.as_os_str().encode_wide().chain(Some(0)).collect();
        let module = unsafe { LoadLibraryExW(wide.as_ptr(), std::ptr::null_mut(), 0x100 | 0x800) };
        if module.is_null() {
            return Err(Error::Load(std::io::Error::last_os_error().to_string()));
        }
        let symbol = unsafe { GetProcAddress(module, c"vg_choose".as_ptr()) };
        if symbol.is_null() {
            unsafe {
                FreeLibrary(module);
            }
            return Err(Error::MissingSymbol("vg_choose".into()));
        }
        let abi_symbol = unsafe { GetProcAddress(module, c"vg_abi".as_ptr()) };
        if abi_symbol.is_null() {
            unsafe {
                FreeLibrary(module);
            }
            return Err(Error::MissingSymbol("vg_abi".into()));
        }
        let abi = unsafe {
            std::mem::transmute::<*mut c_void, unsafe extern "C" fn() -> u64>(abi_symbol)
        };
        if unsafe { abi() } != ((3u64 << 48) | (168u64 << 32) | (80u64 << 16) | 48) {
            unsafe {
                FreeLibrary(module);
            }
            return Err(Error::Version("Gamer application ABI mismatch".into()));
        }
        let aim_symbol = unsafe { GetProcAddress(module, c"vg_aim".as_ptr()) };
        if aim_symbol.is_null() {
            unsafe {
                FreeLibrary(module);
            }
            return Err(Error::MissingSymbol("vg_aim".into()));
        }
        Ok(Self {
            module,
            choose: unsafe { std::mem::transmute::<*mut c_void, Choose>(symbol) },
            aim: unsafe { std::mem::transmute::<*mut c_void, Aim>(aim_symbol) },
        })
    }
    pub fn choose(&self, policy: u32, view: &View, memory: &mut Memory) -> Result<Command> {
        let original = *memory;
        let mut out = Command::default();
        let mut replay_memory = original;
        let mut replay = Command::default();
        let a = unsafe { (self.choose)(policy, view, memory, &mut out) };
        let b = unsafe { (self.choose)(policy, view, &mut replay_memory, &mut replay) };
        if a != 0 || b != a || out != replay || *memory != replay_memory {
            return Err(Error::Status(NA_CONFLICT));
        }
        validate(out)?;
        Ok(out)
    }
    pub fn aim(&self, view: &View, target: u64) -> Result<Option<[f64; 3]>> {
        let mut out = [0.0; 3];
        let mut replay = [0.0; 3];
        let a = unsafe { (self.aim)(view, target, out.as_mut_ptr()) };
        let b = unsafe { (self.aim)(view, target, replay.as_mut_ptr()) };
        if a != b || out != replay {
            return Err(Error::Status(NA_CONFLICT));
        }
        match a {
            0 => Ok(Some(out)),
            2 => Ok(None),
            _ => Err(Error::Status(NA_INVALID_ARGUMENT)),
        }
    }
}
impl Drop for Policy {
    fn drop(&mut self) {
        unsafe {
            FreeLibrary(self.module);
        }
    }
}
pub fn validate(c: Command) -> Result<()> {
    if c.size != size_of::<Command>() as u32
        || c.kind > 4
        || c.finish_proposal > 1
        || c.phase > 2
        || (c.finish_proposal != 0 && c.kind != 0)
        || !c.direction.iter().all(|v| v.is_finite())
        || (c.kind != 2 && c.direction[2] != 0.0)
        || (matches!(c.kind, 1 | 2)
            && (c.direction.iter().map(|v| v * v).sum::<f64>() - 1.0).abs() > 1e-6)
        || (matches!(c.kind, 2 | 3) && (c.argument == 0 || c.argument > i64::MAX as u64))
        || (c.kind == 4 && c.argument > u32::MAX as u64)
        || (c.kind == 1 && c.argument > 1)
    {
        return Err(Error::Status(NA_INVALID_ARGUMENT));
    }
    Ok(())
}
fn capability(kind: u32) -> &'static str {
    [
        "veloren.stop",
        "veloren.move",
        "veloren.primary",
        "veloren.pickup",
        "veloren.drop",
    ][kind as usize]
}
fn parameter(kind: u32) -> &'static str {
    ["", "direction", "aim", "uid", "slot"][kind as usize]
}
pub fn config(instance: u64, world: u64, uid: u64) -> na_host_config {
    let mut c = semantic::config(instance, world, uid);
    let m = &mut c.manifest;
    semantic::text(&mut m.adapter_id, "veloren-gamer-v04-3");
    semantic::text(&mut m.host_protocol, "veloren-v04-owner-3");
    m.mapping_count = 5;
    m.requirement_count = 5;
    for kind in 0..5 {
        let map = &mut m.mappings[kind as usize];
        *map = na_command_mapping::default();
        map.directions = NA_GAMER_DIRECTION;
        semantic::text(&mut map.execute_command, capability(kind));
        semantic::text(&mut map.query_command, "veloren.query");
        semantic::text(&mut map.cancel_command, "veloren.cancel");
        map.capability = na_capability::new();
        semantic::text(&mut map.capability.name, capability(kind));
        map.capability.required_permissions = NA_PLAYER;
        map.capability.execution_thread = NA_HOST_MAIN_THREAD;
        map.capability.supports_query = 1;
        map.capability.idempotency = NA_NOT_IDEMPOTENT;
        if kind != 0 {
            map.capability.parameter_count = 1;
            let p = &mut map.capability.parameters[0];
            semantic::text(&mut p.name, parameter(kind));
            p.kind = if kind <= 2 { NA_VECTOR3 } else { NA_INT };
            p.required = 1;
            p.integer_min = if kind == 3 { 1 } else { 0 };
            p.integer_max = if kind == 4 { u32::MAX as i64 } else { i64::MAX };
            p.real_min = -1.0;
            p.real_max = 1.0;
            semantic::text(&mut map.argument_names[0], parameter(kind));
            if kind == 1 {
                map.capability.parameter_count = 2;
                let jump = &mut map.capability.parameters[1];
                semantic::text(&mut jump.name, "jump");
                jump.kind = NA_BOOL;
                jump.required = 1;
                jump.integer_min = 0;
                jump.integer_max = 1;
                semantic::text(&mut map.argument_names[1], "jump");
            }
            if kind == 2 {
                map.capability.parameter_count = 2;
                let target = &mut map.capability.parameters[1];
                semantic::text(&mut target.name, "target");
                target.kind = NA_INT;
                target.required = 1;
                target.integer_min = 1;
                target.integer_max = i64::MAX;
                semantic::text(&mut map.argument_names[1], "target");
            }
        }
        semantic::text(
            &mut m.requirements[kind as usize].capability,
            capability(kind),
        );
        m.requirements[kind as usize].directions = NA_GAMER_DIRECTION;
    }
    for (i, (name, kind)) in [
        ("self.position", NA_VECTOR3),
        ("self.health", NA_REAL),
        ("self.status", NA_INT),
        ("target.position", NA_VECTOR3),
        ("target.health", NA_REAL),
        ("target.uid", NA_ENTITY),
        ("inventory.count", NA_INT),
        ("inventory.slot", NA_INT),
    ]
    .into_iter()
    .enumerate()
    {
        let o = &mut m.observations[i];
        *o = na_observation_mapping::default();
        semantic::text(&mut o.source, name);
        semantic::text(&mut o.target, name);
        o.kind = kind;
        o.permissions = NA_PLAYER;
        o.required = (!matches!(i, 3 | 4 | 5)) as u32;
    }
    c
}
pub struct Host {
    pub core: Core,
    pub host: u64,
    pub agent: u64,
    pub uid: u64,
    pub world: u64,
    sequence: u64,
    events: u64,
    active: Option<(u64, na_dispatch, Command, bool)>,
    unknown: bool,
    authorized: Option<View>,
    registered_target: Option<u64>,
    playthrough_targets: Option<PlaythroughTargets>,
}

struct PlaythroughTargets {
    generations: BTreeMap<u64, u64>,
    last_generation: u64,
}

impl Host {
    pub fn open(dll: &Path, instance: u64, world: u64, uid: u64) -> Result<Self> {
        Self::open_with_targets(dll, instance, world, uid, None)
    }

    pub fn open_playthrough(dll: &Path, instance: u64, world: u64, uid: u64) -> Result<Self> {
        Self::open_with_targets(
            dll,
            instance,
            world,
            uid,
            Some(PlaythroughTargets {
                generations: BTreeMap::new(),
                last_generation: 1,
            }),
        )
    }

    fn open_with_targets(
        dll: &Path,
        instance: u64,
        world: u64,
        uid: u64,
        playthrough_targets: Option<PlaythroughTargets>,
    ) -> Result<Self> {
        let mut core = Core::open(dll, 1)?;
        let cfg = config(instance, world, uid);
        if core.preflight(&cfg.manifest, NA_GAMER_DIRECTION)?.ready != 1 {
            return Err(Error::Status(NA_UNSUPPORTED));
        }
        let host = core.attach(&cfg)?;
        let session = core.session(
            host,
            &na_session_config {
                direction: NA_GAMER_DIRECTION,
                permissions: NA_PLAYER,
                ..na_session_config::new()
            },
        )?;
        let agent = core.bind(
            session,
            &na_agent_binding {
                permissions: NA_PLAYER,
                entity_id: uid,
                entity_generation: 1,
                ..na_agent_binding::new()
            },
        )?;
        Ok(Self {
            core,
            host,
            agent,
            uid,
            world,
            sequence: 0,
            events: 0,
            active: None,
            unknown: false,
            authorized: None,
            registered_target: None,
            playthrough_targets,
        })
    }
    pub fn frame(&mut self, tick: u64, sim: u64) -> Result<()> {
        self.events += 1;
        self.core.event(
            self.host,
            &na_host_event_data {
                r#type: NA_HOST_FRAME,
                sequence: self.events,
                world_generation: self.world,
                host_tick: tick,
                simulation_ns: sim,
                ..na_host_event_data::new()
            },
        )
    }
    fn validate_view(&self, v: &View) -> Result<()> {
        if v.uid != self.uid
            || v.size != size_of::<View>() as u32
            || v.version != 1
            || v.family > 2
            || v.reserved != 0
            || v.flags & !0xff1f != 0
            || !v.position.iter().all(|x| x.is_finite())
            || !v.health.is_finite()
            || (v.flags & 8 != 0
                && (v.target_uid == 0
                    || !v.target.iter().all(|x| x.is_finite())
                    || !v.target_health.is_finite()))
        {
            return Err(Error::Status(NA_PERMISSION_DENIED));
        }
        Ok(())
    }

    pub fn observe(&mut self, v: &mut View, tick: u64, sim: u64) -> Result<()> {
        self.validate_view(v)?;
        if v.flags & 8 != 0 {
            if self.playthrough_targets.is_some()
                || self
                    .registered_target
                    .is_some_and(|uid| uid != v.target_uid)
            {
                return Err(Error::Status(NA_PERMISSION_DENIED));
            }
            if self.registered_target.is_none() {
                self.events += 1;
                self.core.event(
                    self.host,
                    &na_host_event_data {
                        r#type: NA_HOST_ENTITY_ADDED,
                        sequence: self.events,
                        world_generation: self.world,
                        entity_id: v.target_uid,
                        entity_generation: 2,
                        ..na_host_event_data::new()
                    },
                )?;
                self.registered_target = Some(v.target_uid);
            }
        }
        self.observe_validated(v, tick, sim)
    }

    fn require_idle_playthrough(&self) -> Result<()> {
        if self.playthrough_targets.is_none() {
            return Err(Error::Status(NA_UNSUPPORTED));
        }
        if self.unknown
            || self.active.is_some()
            || self.core.host_info(self.host)?.active_dispatches != 0
        {
            return Err(Error::Status(NA_BUSY));
        }
        Ok(())
    }

    /// Authorize one client-visible combat target through a fresh native observation.
    pub fn observe_playthrough_target(&mut self, v: &mut View, tick: u64, sim: u64) -> Result<()> {
        self.require_idle_playthrough()?;
        self.authorized = None;
        self.validate_view(v)?;
        if v.family != 2
            || v.flags & 8 == 0
            || v.target_uid == self.uid
            || v.target_uid > i64::MAX as u64
            || v.target_health <= 0.0
        {
            return Err(Error::Status(NA_PERMISSION_DENIED));
        }
        let targets = self.playthrough_targets.as_mut().expect("playthrough host");
        if !targets.generations.contains_key(&v.target_uid) {
            let generation = targets
                .last_generation
                .checked_add(1)
                .ok_or(Error::Status(NA_CAPACITY_EXCEEDED))?;
            self.events += 1;
            self.core.event(
                self.host,
                &na_host_event_data {
                    r#type: NA_HOST_ENTITY_ADDED,
                    sequence: self.events,
                    world_generation: self.world,
                    entity_id: v.target_uid,
                    entity_generation: generation,
                    ..na_host_event_data::new()
                },
            )?;
            targets.generations.insert(v.target_uid, generation);
            targets.last_generation = generation;
        }
        self.observe_validated(v, tick, sim)
    }

    /// Remove a registered target after the game confirms its destruction.
    pub fn retire_playthrough_target(&mut self, uid: u64) -> Result<bool> {
        self.require_idle_playthrough()?;
        let targets = self.playthrough_targets.as_mut().expect("playthrough host");
        let Some(&generation) = targets.generations.get(&uid) else {
            return Ok(false);
        };
        self.authorized = None;
        self.events += 1;
        self.core.event(
            self.host,
            &na_host_event_data {
                r#type: NA_HOST_ENTITY_DESTROYED,
                sequence: self.events,
                world_generation: self.world,
                entity_id: uid,
                entity_generation: generation,
                ..na_host_event_data::new()
            },
        )?;
        targets.generations.remove(&uid);
        Ok(true)
    }

    fn observe_validated(&mut self, v: &mut View, tick: u64, sim: u64) -> Result<()> {
        let mut o = na_observation::new();
        o.protocol.major = 1;
        o.identity = self.core.agent_info(self.agent)?.identity;
        o.sequence = self.sequence + 1;
        o.host_tick = tick;
        o.simulation_ns = sim;
        o.sampled_monotonic_ns = self.core.now_ns()?;
        o.permissions = NA_PLAYER;
        o.wall_utc_ms = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_millis() as u64;
        let m = config(1, 1, v.uid).manifest;
        for i in 0..8 {
            if matches!(i, 3 | 4 | 5) && (v.flags & 8 == 0 || (i == 4 && v.family != 2)) {
                continue;
            }
            let p = &mut o.state[o.state_count as usize];
            p.name = m.observations[i].target;
            p.value.kind = m.observations[i].kind;
            match i {
                0 | 3 => {
                    let a = if i == 0 { v.position } else { v.target };
                    p.value.vector = na_vector3 {
                        x: a[0],
                        y: a[1],
                        z: a[2],
                    };
                }
                1 => p.value.real = v.health,
                2 => p.value.integer = v.flags as i64,
                4 => p.value.real = v.target_health,
                5 => p.value.entity = v.target_uid,
                6 => p.value.integer = v.item_count as i64,
                _ => p.value.integer = v.slot,
            }
            o.state_count += 1;
        }
        self.core.observe(self.agent, &o)?;
        self.sequence = o.sequence;
        v.sequence = o.sequence;
        self.authorized = Some(*v);
        Ok(())
    }
    pub fn start(&mut self, id: u64, c: Command) -> Result<na_dispatch> {
        validate(c)?;
        if self.unknown || self.active.is_some() {
            return Err(Error::Status(NA_BUSY));
        }
        let view = self.authorized.ok_or(Error::Status(NA_STALE_OBSERVATION))?;
        if (matches!(c.kind, 2 | 3)
            && (view.family != if c.kind == 2 { 2 } else { 1 }
                || view.flags & 8 == 0
                || c.argument != view.target_uid))
            || (c.kind == 4
                && (view.slot < 0 || view.item_count == 0 || c.argument != view.slot as u64))
        {
            return Err(Error::Status(NA_PERMISSION_DENIED));
        }
        let mut a = na_action::new();
        a.protocol.major = 1;
        a.identity = self.core.agent_info(self.agent)?.identity;
        a.action_id = id;
        a.observation_sequence = self.sequence;
        a.deadline_monotonic_ns = self.core.now_ns()? + semantic::ACTION_NS;
        a.valid_until_tick = self.core.host_info(self.host)?.host_tick + 300;
        semantic::text(&mut a.capability, capability(c.kind));
        if c.kind != 0 {
            a.parameter_count = 1;
            let p = &mut a.parameters[0];
            semantic::text(&mut p.name, parameter(c.kind));
            if c.kind <= 2 {
                p.value.kind = NA_VECTOR3;
                p.value.vector = na_vector3 {
                    x: c.direction[0],
                    y: c.direction[1],
                    z: c.direction[2],
                };
            } else {
                p.value.kind = NA_INT;
                p.value.integer = c.argument as i64;
            }
            if c.kind == 2 {
                a.parameter_count = 2;
                let target = &mut a.parameters[1];
                semantic::text(&mut target.name, "target");
                target.value.kind = NA_INT;
                target.value.integer = c.argument as i64;
            }
            if c.kind == 1 {
                a.parameter_count = 2;
                let jump = &mut a.parameters[1];
                semantic::text(&mut jump.name, "jump");
                jump.value.kind = NA_BOOL;
                jump.value.integer = c.argument as i64;
            }
        }
        let handle = self.core.submit(self.agent, &a)?;
        let d = self
            .core
            .prepare(handle, NA_ADAPTER_EXECUTE, a.deadline_monotonic_ns)?;
        self.active = Some((handle, d, c, false));
        Ok(d)
    }
    pub fn deliver(&mut self, d: &na_dispatch) -> Result<bool> {
        self.core.check(d.lease)?;
        let (_, expected, _, delivered) = self
            .active
            .as_mut()
            .ok_or(Error::Status(NA_INVALID_HANDLE))?;
        if !semantic::same_identity(d.packet.identity, expected.packet.identity)
            || d.entity_id != self.uid
            || d.packet.identity.world_generation != self.world
        {
            return Err(Error::Status(NA_STALE_WORLD));
        }
        // Every packet field is numeric POD; compare named fields, not padding.
        if d.lease != expected.lease
            || d.struct_size != expected.struct_size
            || d.reserved != 0
            || d.host != expected.host
            || d.session != expected.session
            || d.agent != expected.agent
            || d.entity_generation != expected.entity_generation
            || d.packet.struct_size != expected.packet.struct_size
            || d.packet.execution_thread != expected.packet.execution_thread
            || d.packet.adapter_id != expected.packet.adapter_id
            || d.packet.deadline_monotonic_ns != expected.packet.deadline_monotonic_ns
            || d.packet.action_id != expected.packet.action_id
            || d.packet.request_id != expected.packet.request_id
            || d.packet.command != expected.packet.command
            || d.packet.capability != expected.packet.capability
            || d.packet.parameter_count != expected.packet.parameter_count
            || d.packet.operation != NA_ADAPTER_EXECUTE
        {
            return Err(Error::Status(NA_CONFLICT));
        }
        for i in 0..d.packet.parameter_count as usize {
            let a = &d.packet.parameters[i];
            let b = &expected.packet.parameters[i];
            if a.name != b.name
                || a.value.kind != b.value.kind
                || (matches!(a.value.kind, NA_INT | NA_BOOL) && a.value.integer != b.value.integer)
                || (a.value.kind == NA_VECTOR3
                    && (a.value.vector.x != b.value.vector.x
                        || a.value.vector.y != b.value.vector.y
                        || a.value.vector.z != b.value.vector.z))
            {
                return Err(Error::Status(NA_CONFLICT));
            }
        }
        if *delivered {
            return Ok(false);
        }
        *delivered = true;
        Ok(true)
    }
    pub fn complete(&mut self, tick: u64, sim: u64, success: bool) -> Result<()> {
        let (handle, d, _, delivered) = self.active.ok_or(Error::Status(NA_INVALID_HANDLE))?;
        if !delivered {
            return Err(Error::Status(NA_CONFLICT));
        }
        let mut r = na_command_reply {
            identity: d.packet.identity,
            request_id: d.packet.request_id,
            action_id: d.packet.action_id,
            state: if success { NA_SUCCEEDED } else { NA_FAILED },
            confirmed: 1,
            sequence: tick,
            host_tick: tick,
            simulation_ns: sim,
            sampled_monotonic_ns: self.core.now_ns()?,
            value_count: 1,
            ..na_command_reply::new()
        };
        semantic::text(&mut r.values[0].name, "self.uid");
        r.values[0].value.kind = NA_ENTITY;
        r.values[0].value.entity = self.uid;
        self.core.complete(d.lease, Some(&r))?;
        self.active = None;
        self.core.release(handle)?;
        Ok(())
    }
    pub fn unknown(&mut self) -> Result<()> {
        self.unknown = true;
        if let Some((handle, d, _, _)) = self.active.take() {
            // Losing the receipt intentionally returns NA_INTERNAL_ERROR while
            // consuming the lease and preserving NA_OUTCOME_UNKNOWN.
            let result = self.core.complete(d.lease, None);
            if self.core.action_info(handle)?.state != NA_OUTCOME_UNKNOWN {
                return match result {
                    Err(e) => Err(e),
                    Ok(_) => Err(Error::Status(NA_CONFLICT)),
                };
            }
            self.core.release(handle)?;
        }
        Ok(())
    }
}

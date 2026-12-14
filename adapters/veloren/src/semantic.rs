//! V02 self-only observation and controller admission. No game pointers cross FFI.
use crate::{Core, Error, Result, wire::*};
use std::path::Path;

pub const MAX_AGE_NS: u64 = 500_000_000;
pub const ACTION_NS: u64 = 10_000_000_000;
pub const BUILD: &str = "cd75076cf157d47c97bdf21c5bd7012cc4959dfc";

pub fn text<const N: usize>(out: &mut [i8; N], value: &str) {
    assert!(value.is_ascii() && value.len() < N);
    out.fill(0);
    for (dst, src) in out.iter_mut().zip(value.bytes()) {
        *dst = src as i8;
    }
}
fn named<const N: usize>(value: &[i8; N], expected: &str) -> bool {
    value
        .iter()
        .copied()
        .take_while(|v| *v != 0)
        .map(|v| v as u8)
        .eq(expected.bytes())
        && value.contains(&0)
}
pub fn same_identity(a: na_identity, b: na_identity) -> bool {
    (
        a.host_id,
        a.instance_id,
        a.world_generation,
        a.session_id,
        a.agent_id,
    ) == (
        b.host_id,
        b.instance_id,
        b.world_generation,
        b.session_id,
        b.agent_id,
    )
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Command {
    Move([f64; 2]),
    Stop,
    Primary,
}
impl Command {
    pub fn capability(self) -> &'static str {
        match self {
            Self::Move(_) => "veloren.move",
            Self::Stop => "veloren.stop",
            Self::Primary => "veloren.primary",
        }
    }
    fn decode(packet: &na_command_packet) -> Result<Self> {
        if named(&packet.capability, "veloren.move") && packet.parameter_count == 1 {
            let p = packet.parameters[0];
            let v = p.value.vector;
            if named(&p.name, "direction")
                && p.value.kind == NA_VECTOR3
                && v.z == 0.0
                && v.x.is_finite()
                && v.y.is_finite()
                && (v.x * v.x + v.y * v.y - 1.0).abs() <= 1e-6
            {
                return Ok(Self::Move([v.x, v.y]));
            }
        } else if packet.parameter_count == 0 {
            if named(&packet.capability, "veloren.stop") {
                return Ok(Self::Stop);
            }
            if named(&packet.capability, "veloren.primary") {
                return Ok(Self::Primary);
            }
        }
        Err(Error::Status(NA_INVALID_ARGUMENT))
    }
}

/// Only fields visible to the controlled player. Construction requires all fields.
#[derive(Clone, Copy, Debug)]
pub struct Snapshot {
    pub uid: u64,
    pub position: [f64; 3],
    pub velocity: [f64; 3],
    pub health: f64,
    pub energy: f64,
    pub alive: bool,
    pub attacking: bool,
    pub wielding: bool,
}

pub fn config(instance: u64, world: u64, uid: u64) -> na_host_config {
    let mut c = na_host_config::new();
    c.entity_count = 1;
    c.entities[0] = na_host_entity {
        entity_id: uid,
        entity_generation: 1,
    };
    let m = &mut c.manifest;
    *m = na_adapter_manifest::new();
    m.schema_major = 1;
    m.directions = NA_GAMER_DIRECTION;
    m.features =
        NA_HOST_OBSERVE | NA_HOST_RESULTS | NA_HOST_QUERY | NA_HOST_CANCEL | NA_HOST_LIFECYCLE;
    m.granted_permissions = NA_PLAYER;
    m.transport_kind = 1;
    m.observation_thread = NA_HOST_MAIN_THREAD;
    m.host_id = 424242;
    m.instance_id = instance;
    m.world_generation = world;
    m.max_observation_age_ns = MAX_AGE_NS;
    m.coordinate_scale = 1.0;
    text(&mut m.adapter_id, "veloren-semantic-v02");
    text(&mut m.game_build, BUILD);
    text(&mut m.host_protocol, "veloren-v02-owner");
    text(&mut m.observe_command, "veloren.self");
    text(&mut m.coordinate_frame, "veloren-xyz-z-up-voxel");
    m.mapping_count = 3;
    for (i, command) in [Command::Move([1.0, 0.0]), Command::Stop, Command::Primary]
        .into_iter()
        .enumerate()
    {
        let map = &mut m.mappings[i];
        map.directions = NA_GAMER_DIRECTION;
        text(&mut map.execute_command, command.capability());
        text(&mut map.query_command, "veloren.query");
        text(&mut map.cancel_command, "veloren.cancel");
        map.capability = na_capability::new();
        text(&mut map.capability.name, command.capability());
        map.capability.required_permissions = NA_PLAYER;
        map.capability.execution_thread = NA_HOST_MAIN_THREAD;
        map.capability.supports_query = 1;
        // All execute retries require reconciliation, including movement.
        map.capability.idempotency = NA_NOT_IDEMPOTENT;
        if i == 0 {
            map.capability.parameter_count = 1;
            let p = &mut map.capability.parameters[0];
            text(&mut p.name, "direction");
            p.kind = NA_VECTOR3;
            p.required = 1;
            p.real_min = -1.0;
            p.real_max = 1.0;
            text(&mut map.argument_names[0], "direction");
        }
        text(&mut m.requirements[i].capability, command.capability());
        m.requirements[i].directions = NA_GAMER_DIRECTION;
    }
    m.requirement_count = 3;
    m.observation_count = 8;
    for (o, (name, kind)) in m.observations.iter_mut().zip([
        ("self.position", NA_VECTOR3),
        ("self.velocity", NA_VECTOR3),
        ("self.health", NA_REAL),
        ("self.energy", NA_REAL),
        ("self.alive", NA_BOOL),
        ("self.attacking", NA_BOOL),
        ("self.wielding", NA_BOOL),
        ("self.uid", NA_ENTITY),
    ]) {
        text(&mut o.source, name);
        text(&mut o.target, name);
        o.kind = kind;
        o.permissions = NA_PLAYER;
        o.required = 1;
    }
    c
}

struct Active {
    dispatch: na_dispatch,
    command: Command,
    delivered: bool,
    start_tick: u64,
    start_simulation_ns: u64,
    started_ns: u64,
}
/// One owner, one controller action at a time. Core retains action identity high-water.
pub struct Host {
    pub core: Core,
    pub host: u64,
    pub session: u64,
    pub agent: u64,
    pub uid: u64,
    pub world: u64,
    sequence: u64,
    event_sequence: u64,
    active: Option<Active>,
    owner: bool,
    incarnation: u64,
}
impl Host {
    pub fn open(dll: &Path, instance: u64, world: u64, uid: u64) -> Result<Self> {
        let mut core = Core::open(dll, 1)?;
        let c = config(instance, world, uid);
        if core.preflight(&c.manifest, NA_GAMER_DIRECTION)?.ready != 1 {
            return Err(Error::Status(NA_UNSUPPORTED));
        }
        let host = core.attach(&c)?;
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
            session,
            agent,
            uid,
            world,
            sequence: 0,
            event_sequence: 0,
            active: None,
            owner: true,
            incarnation: 1,
        })
    }
    pub fn frame(&mut self, tick: u64, simulation_ns: u64) -> Result<()> {
        self.event_sequence += 1;
        self.core.event(
            self.host,
            &na_host_event_data {
                r#type: NA_HOST_FRAME,
                sequence: self.event_sequence,
                world_generation: self.world,
                host_tick: tick,
                simulation_ns,
                ..na_host_event_data::new()
            },
        )
    }
    pub fn observation(
        &mut self,
        s: Snapshot,
        tick: u64,
        simulation_ns: u64,
    ) -> Result<na_observation> {
        if s.uid != self.uid {
            return Err(Error::Status(NA_PERMISSION_DENIED));
        }
        if !s
            .position
            .iter()
            .chain(s.velocity.iter())
            .all(|v| v.is_finite())
            || !s.health.is_finite()
            || !s.energy.is_finite()
        {
            return Err(Error::Status(NA_INVALID_ARGUMENT));
        }
        let mut o = na_observation::new();
        o.protocol.major = 1;
        o.identity = self.core.agent_info(self.agent)?.identity;
        o.sequence = self.sequence + 1;
        o.host_tick = tick;
        o.simulation_ns = simulation_ns;
        o.sampled_monotonic_ns = self.core.now_ns()?;
        o.wall_utc_ms = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_millis() as u64;
        o.permissions = NA_PLAYER;
        o.state_count = 8;
        let m = config(1, 1, self.uid).manifest;
        for (p, map) in o.state.iter_mut().zip(m.observations) {
            p.name = map.target;
            p.value.kind = map.kind;
        }
        o.state[0].value.vector = na_vector3 {
            x: s.position[0],
            y: s.position[1],
            z: s.position[2],
        };
        o.state[1].value.vector = na_vector3 {
            x: s.velocity[0],
            y: s.velocity[1],
            z: s.velocity[2],
        };
        o.state[2].value.real = s.health;
        o.state[3].value.real = s.energy;
        o.state[4].value.integer = s.alive as i64;
        o.state[5].value.integer = s.attacking as i64;
        o.state[6].value.integer = s.wielding as i64;
        o.state[7].value.entity = s.uid;
        self.core.observe(self.agent, &o)?;
        self.sequence = o.sequence;
        Ok(o)
    }
    pub fn action(&self, id: u64, command: Command) -> Result<na_action> {
        if !self.owner {
            return Err(Error::Status(NA_PERMISSION_DENIED));
        }
        let mut a = na_action::new();
        a.protocol.major = 1;
        a.identity = self.core.agent_info(self.agent)?.identity;
        a.action_id = id;
        a.observation_sequence = self.sequence;
        a.deadline_monotonic_ns = self.core.now_ns()? + ACTION_NS;
        a.valid_until_tick = self.core.host_info(self.host)?.host_tick + 300;
        text(&mut a.capability, command.capability());
        if let Command::Move(v) = command {
            a.parameter_count = 1;
            text(&mut a.parameters[0].name, "direction");
            a.parameters[0].value.kind = NA_VECTOR3;
            a.parameters[0].value.vector = na_vector3 {
                x: v[0],
                y: v[1],
                z: 0.0,
            };
        }
        Ok(a)
    }
    pub fn begin(&mut self, action: u64) -> Result<na_dispatch> {
        if !self.owner {
            return Err(Error::Status(NA_PERMISSION_DENIED));
        }
        if self.active.is_some() {
            return Err(Error::Status(NA_BACKPRESSURE));
        }
        let dispatch =
            self.core
                .prepare(action, NA_ADAPTER_EXECUTE, self.core.now_ns()? + ACTION_NS)?;
        let command = match Command::decode(&dispatch.packet) {
            Ok(c) => c,
            Err(e) => {
                let _ = self.core.complete(dispatch.lease, None);
                return Err(e);
            }
        };
        let host = self.core.host_info(self.host)?;
        self.active = Some(Active {
            dispatch,
            command,
            delivered: false,
            start_tick: host.host_tick,
            start_simulation_ns: host.simulation_ns,
            started_ns: self.core.now_ns()?,
        });
        Ok(dispatch)
    }
    /// Call once immediately before invoking Client controller APIs. Repeated delivery does nothing.
    pub fn deliver(&mut self, d: &na_dispatch) -> Result<Option<Command>> {
        if !self.owner {
            return Err(Error::Status(NA_PERMISSION_DENIED));
        }
        self.core.check(d.lease)?;
        let active = self
            .active
            .as_mut()
            .ok_or(Error::Status(NA_INVALID_HANDLE))?;
        let expected = &active.dispatch;
        if d.struct_size != expected.struct_size
            || d.reserved != 0
            || d.packet.struct_size != expected.packet.struct_size
            || d.packet.execution_thread != expected.packet.execution_thread
            || d.packet.adapter_id != expected.packet.adapter_id
        {
            return Err(Error::Status(NA_INVALID_ARGUMENT));
        }
        if !same_identity(d.packet.identity, expected.packet.identity) || d.entity_id != self.uid {
            return Err(Error::Status(NA_STALE_WORLD));
        }
        if d.lease != expected.lease
            || d.packet.request_id != expected.packet.request_id
            || d.packet.action_id != expected.packet.action_id
            || d.host != expected.host
            || d.session != expected.session
            || d.agent != expected.agent
            || d.entity_generation != expected.entity_generation
            || d.packet.operation != NA_ADAPTER_EXECUTE
            || d.packet.command != expected.packet.command
            || d.packet.deadline_monotonic_ns != expected.packet.deadline_monotonic_ns
            || Command::decode(&d.packet)? != active.command
        {
            return Err(Error::Status(NA_CONFLICT));
        }
        if active.delivered {
            return Ok(None);
        }
        active.delivered = true;
        Ok(Some(active.command))
    }
    /// Only the isolated host judge may supply terminal receipts, after real game effects.
    pub fn receipt(&mut self, reply: &na_command_reply) -> Result<na_action_info> {
        let a = self
            .active
            .as_ref()
            .ok_or(Error::Status(NA_INVALID_HANDLE))?;
        if reply.struct_size < std::mem::size_of::<na_command_reply>() as u32
            || reply.reserved != 0
            || reply.confirmed != 1
            || reply.value_count != 1
            || !matches!(reply.state, NA_SUCCEEDED | NA_FAILED | NA_CANCELLED)
        {
            return Err(Error::Status(NA_INVALID_ARGUMENT));
        }
        if !a.delivered {
            return Err(Error::Status(NA_CONFLICT));
        }
        if !same_identity(reply.identity, a.dispatch.packet.identity) {
            return Err(Error::Status(NA_STALE_WORLD));
        }
        if reply.request_id != a.dispatch.packet.request_id
            || reply.action_id != a.dispatch.packet.action_id
        {
            return Err(Error::Status(NA_CONFLICT));
        }
        if !named(&reply.values[0].name, "self.uid")
            || reply.values[0].value.kind != NA_ENTITY
            || reply.values[0].value.entity != self.uid
        {
            return Err(Error::Status(NA_PERMISSION_DENIED));
        }
        if reply.sequence != reply.host_tick
            || reply.host_tick <= a.start_tick
            || reply.simulation_ns < a.start_simulation_ns
            || reply.sampled_monotonic_ns < a.started_ns
        {
            return Err(Error::Status(NA_STALE_OBSERVATION));
        }
        if reply.sampled_monotonic_ns > self.core.now_ns()? {
            return Err(Error::Status(NA_INVALID_ARGUMENT));
        }
        let out = self.core.complete(a.dispatch.lease, Some(reply));
        // A consumed exchange cannot be reused, including semantic rejection.
        if !self.core.leases.contains(&a.dispatch.lease) {
            self.active = None;
        }
        out
    }
    pub fn unknown(&mut self) -> Result<()> {
        if let Some(a) = self.active.take() {
            let _ = self.core.complete(a.dispatch.lease, None);
        }
        Ok(())
    }
    /// Caller first releases native inputs and verifies neutral authoritative state.
    /// A lifecycle event is never itself proof that the game has stopped.
    pub fn lifecycle(&mut self, kind: u32, world: u64) -> Result<()> {
        self.event_sequence += 1;
        let mut e = na_host_event_data {
            r#type: kind,
            sequence: self.event_sequence,
            world_generation: world,
            ..na_host_event_data::new()
        };
        if kind == NA_HOST_ENTITY_DESTROYED {
            e.entity_id = self.uid;
            e.entity_generation = self.incarnation;
        }
        self.core.event(self.host, &e)?;
        if matches!(
            kind,
            NA_HOST_WORLD_CHANGED | NA_HOST_ENTITY_DESTROYED | NA_HOST_DISCONNECTED
        ) {
            self.unknown()?;
            self.owner = false;
        }
        if kind == NA_HOST_WORLD_CHANGED {
            self.world = world;
        }
        Ok(())
    }
    /// Explicit ownership transfer after the active controller exchange is drained.
    pub fn handoff(&mut self) -> Result<()> {
        if self.active.is_some() {
            return Err(Error::Status(NA_BUSY));
        }
        if !self.owner {
            return Err(Error::Status(NA_CONFLICT));
        }
        self.core.unbind(self.agent)?;
        self.owner = false;
        Ok(())
    }
    pub fn reclaim(&mut self) -> Result<()> {
        if self.owner {
            return Err(Error::Status(NA_CONFLICT));
        }
        self.agent = self.core.bind(
            self.session,
            &na_agent_binding {
                permissions: NA_PLAYER,
                entity_id: self.uid,
                entity_generation: self.incarnation,
                ..na_agent_binding::new()
            },
        )?;
        self.sequence = 0;
        self.owner = true;
        Ok(())
    }
    /// Same persistent character, new incarnation. Old observations/leases stay retired.
    pub fn respawn(&mut self, uid: u64) -> Result<()> {
        if self.owner || self.active.is_some() {
            return Err(Error::Status(NA_CONFLICT));
        }
        self.uid = uid;
        self.incarnation += 1;
        self.event_sequence += 1;
        self.core.event(
            self.host,
            &na_host_event_data {
                r#type: NA_HOST_ENTITY_ADDED,
                sequence: self.event_sequence,
                world_generation: self.world,
                entity_id: uid,
                entity_generation: self.incarnation,
                ..na_host_event_data::new()
            },
        )?;
        self.reclaim()
    }
    pub fn close(&mut self) -> Result<()> {
        if self.active.is_some() {
            return Err(Error::Status(NA_BUSY));
        }
        if self.core.agent_info(self.agent).is_ok() {
            self.core.unbind(self.agent)?;
        }
        // World/disconnect events may already have retired the session.
        if let Err(e) = self.core.destroy_session(self.session) {
            if !matches!(e, Error::Status(NA_INVALID_HANDLE)) {
                return Err(e);
            }
        }
        self.core.detach(self.host)?;
        self.core.close()
    }
}

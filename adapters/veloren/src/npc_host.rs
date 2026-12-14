//! NPC direction host; game execution remains in the native client adapter.
use crate::{
    Core, Error, Result,
    npc::{Command, View},
    semantic::{self, Snapshot},
    wire::*,
};
use std::path::Path;
const CAPS: [&str; 8] = [
    "veloren.npc.stop",
    "veloren.npc.move",
    "veloren.npc.primary",
    "veloren.npc.barter",
    "veloren.npc.supply",
    "veloren.npc.consume",
    "veloren.npc.consent",
    "veloren.npc.roll",
];
pub fn config(instance: u64, world: u64, uid: u64) -> na_host_config {
    let mut c = semantic::config(instance, world, uid);
    let m = &mut c.manifest;
    m.directions = NA_NPC_DIRECTION;
    m.granted_permissions = NA_PLAYER | NA_TEAM;
    semantic::text(&mut m.adapter_id, "veloren-npc-v06");
    semantic::text(&mut m.host_protocol, "veloren-v06-owner");
    m.mapping_count = 8;
    m.requirement_count = 8;
    for (i, name) in CAPS.into_iter().enumerate() {
        let map = &mut m.mappings[i];
        *map = na_command_mapping::default();
        map.directions = NA_NPC_DIRECTION;
        semantic::text(&mut map.execute_command, name);
        semantic::text(&mut map.query_command, "veloren.query");
        semantic::text(&mut map.cancel_command, "veloren.cancel");
        map.capability = na_capability::new();
        semantic::text(&mut map.capability.name, name);
        map.capability.required_permissions = NA_PLAYER;
        map.capability.execution_thread = NA_HOST_MAIN_THREAD;
        map.capability.supports_query = 1;
        map.capability.idempotency = NA_NOT_IDEMPOTENT;
        map.capability.parameter_count = 2;
        for j in 0..2 {
            let p = &mut map.capability.parameters[j];
            semantic::text(&mut p.name, if j == 0 { "direction" } else { "peer" });
            p.kind = if j == 0 { NA_VECTOR3 } else { NA_INT };
            p.required = 1;
            p.real_min = -1.;
            p.real_max = 1.;
            p.integer_min = 0;
            p.integer_max = i64::MAX;
            map.argument_names[j] = p.name;
        }
        semantic::text(&mut m.requirements[i].capability, name);
        m.requirements[i].directions = NA_NPC_DIRECTION;
    }
    c
}
pub struct Host {
    pub core: Core,
    host: u64,
    session: u64,
    agent: u64,
    uid: u64,
    world: u64,
    sequence: u64,
    events: u64,
    active: Option<(u64, na_dispatch, u64, bool)>,
    unknown: bool,
}
impl Host {
    pub fn open(dll: &Path, instance: u64, world: u64, uid: u64) -> Result<Self> {
        let mut core = Core::open(dll, 1)?;
        let c = config(instance, world, uid);
        if core.preflight(&c.manifest, NA_NPC_DIRECTION)?.ready != 1 {
            return Err(Error::Status(NA_UNSUPPORTED));
        }
        let host = core.attach(&c)?;
        let session = core.session(
            host,
            &na_session_config {
                direction: NA_NPC_DIRECTION,
                permissions: NA_PLAYER | NA_TEAM,
                ..na_session_config::new()
            },
        )?;
        let agent = core.bind(
            session,
            &na_agent_binding {
                permissions: NA_PLAYER | NA_TEAM,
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
            events: 0,
            active: None,
            unknown: false,
        })
    }
    pub fn start(&mut self, v: &View, s: Snapshot, c: Command, sim: u64) -> Result<()> {
        if self.unknown || self.active.is_some() {
            return Err(Error::Status(NA_BUSY));
        }
        if v.uid != self.uid
            || s.uid != self.uid
            || v.world != self.world
            || c.kind > 7
            || (c.kind == 5 && c.peer > 1)
            || c.size != 56
            || v.now_ns < v.sampled_ns
            || v.now_ns - v.sampled_ns > 500000000
            || !c.direction.iter().all(|x| x.is_finite())
            || c.peer > i64::MAX as u64
            || (c.kind == 1 && (c.direction[0].hypot(c.direction[1]) - 1.).abs() > 1e-6)
            || (c.kind == 2 && (v.role != 1 || v.flags & 4 == 0))
            || (c.kind == 3 && v.role != 2)
            || (c.kind == 4 && v.role != 3)
            || (c.kind == 6 && v.role != 4)
            || (matches!(c.kind, 2..=4 | 6) && (v.flags & 2 == 0 || c.peer != v.peer_uid))
        {
            return Err(Error::Status(NA_PERMISSION_DENIED));
        }
        self.events += 1;
        self.core.event(
            self.host,
            &na_host_event_data {
                r#type: NA_HOST_FRAME,
                sequence: self.events,
                world_generation: self.world,
                host_tick: v.tick,
                simulation_ns: sim,
                ..na_host_event_data::new()
            },
        )?;
        let mut o = na_observation::new();
        o.protocol.major = 1;
        o.identity = self.core.agent_info(self.agent)?.identity;
        o.sequence = self.sequence + 1;
        o.host_tick = v.tick;
        o.simulation_ns = sim;
        o.sampled_monotonic_ns = v.sampled_ns;
        o.permissions = NA_PLAYER;
        o.state_count = 8;
        let m = config(1, 1, self.uid).manifest;
        for (i, map) in m.observations.iter().take(8).enumerate() {
            o.state[i].name = map.target;
            o.state[i].value.kind = map.kind;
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
        let mut a = na_action::new();
        a.protocol.major = 1;
        a.identity = o.identity;
        a.action_id = c.id;
        a.observation_sequence = o.sequence;
        a.deadline_monotonic_ns = self.core.now_ns()? + 10_000_000_000;
        a.valid_until_tick = v.tick + 300;
        semantic::text(&mut a.capability, CAPS[c.kind as usize]);
        a.parameter_count = 2;
        semantic::text(&mut a.parameters[0].name, "direction");
        a.parameters[0].value.kind = NA_VECTOR3;
        a.parameters[0].value.vector = na_vector3 {
            x: c.direction[0],
            y: c.direction[1],
            z: c.direction[2],
        };
        semantic::text(&mut a.parameters[1].name, "peer");
        a.parameters[1].value.kind = NA_INT;
        a.parameters[1].value.integer = c.peer as i64;
        let h = self.core.submit(self.agent, &a)?;
        let d = self
            .core
            .prepare(h, NA_ADAPTER_EXECUTE, a.deadline_monotonic_ns)?;
        self.core.check(d.lease)?;
        self.active = Some((h, d, v.tick, false));
        Ok(())
    }
    pub fn deliver(&mut self) -> Result<bool> {
        let (_, d, _, sent) = self
            .active
            .as_mut()
            .ok_or(Error::Status(NA_INVALID_HANDLE))?;
        self.core.check(d.lease)?;
        if *sent {
            return Ok(false);
        }
        *sent = true;
        Ok(true)
    }
    pub fn cancel(&mut self) -> Result<()> {
        let (h, _, _, _) = self.active.ok_or(Error::Status(NA_INVALID_HANDLE))?;
        self.core.cancel(h)
    }
    pub fn complete(&mut self, tick: u64, sim: u64, result: u32) -> Result<()> {
        let (h, d, start, sent) = self.active.ok_or(Error::Status(NA_INVALID_HANDLE))?;
        if !sent || tick <= start || result > 3 {
            return Err(Error::Status(NA_CONFLICT));
        }
        if result == 2 {
            self.unknown = true;
            let _ = self.core.complete(d.lease, None);
        } else {
            let mut r = na_command_reply {
                identity: d.packet.identity,
                request_id: d.packet.request_id,
                action_id: d.packet.action_id,
                state: if result == 1 {
                    NA_SUCCEEDED
                } else if result == 3 {
                    NA_CANCELLED
                } else {
                    NA_FAILED
                },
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
        }
        self.active = None;
        self.core.release(h)?;
        Ok(())
    }
    pub fn close(&mut self) -> Result<()> {
        if self.active.is_some() || self.unknown {
            return Err(Error::Status(NA_BUSY));
        }
        self.core.unbind(self.agent)?;
        self.core.destroy_session(self.session)?;
        self.core.detach(self.host)?;
        self.core.close()
    }
}

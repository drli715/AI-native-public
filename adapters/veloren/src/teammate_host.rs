//! Core owner-thread admission for V05. Native controller execution is external.
use crate::{
    Core, Error, Result, gamer, semantic,
    teammate::{self, Command, View},
    wire::*,
};
use std::path::Path;

pub fn config(instance: u64, world: u64, uid: u64, leader: u64) -> na_host_config {
    let mut c = gamer::config(instance, world, uid);
    c.entity_count = 2;
    c.entities[1] = na_host_entity {
        entity_id: leader,
        entity_generation: 1,
    };
    let m = &mut c.manifest;
    semantic::text(&mut m.adapter_id, "veloren-teammate-v05");
    semantic::text(&mut m.host_protocol, "veloren-v05-owner-1");
    m.directions = NA_TEAMMATE_DIRECTION;
    m.granted_permissions = NA_PLAYER | NA_TEAM;
    m.mapping_count = 3;
    m.requirement_count = 3;
    for i in 0..3 {
        m.mappings[i].directions = NA_TEAMMATE_DIRECTION;
        m.requirements[i].directions = NA_TEAMMATE_DIRECTION;
    }
    for (i, (name, kind, permissions, required)) in [
        ("self.position", NA_VECTOR3, NA_PLAYER, 1),
        ("self.health", NA_REAL, NA_PLAYER, 1),
        ("self.status", NA_INT, NA_PLAYER, 1),
        ("team.position", NA_VECTOR3, NA_TEAM, 0),
        ("team.uid", NA_ENTITY, NA_TEAM, 0),
        ("target.position", NA_VECTOR3, NA_PLAYER, 0),
        ("target.health", NA_REAL, NA_PLAYER, 0),
        ("target.uid", NA_ENTITY, NA_PLAYER, 0),
    ]
    .into_iter()
    .enumerate()
    {
        let o = &mut m.observations[i];
        *o = na_observation_mapping::default();
        semantic::text(&mut o.source, name);
        semantic::text(&mut o.target, name);
        o.kind = kind;
        o.permissions = permissions;
        o.required = required;
    }
    c
}
pub struct Host {
    pub core: Core,
    pub host: u64,
    pub agent: u64,
    session: u64,
    uid: u64,
    leader: u64,
    world: u64,
    sequence: u64,
    events: u64,
    owner: bool,
    unknown: bool,
    target: Option<u64>,
    authorized: Option<View>,
    active: Option<(u64, na_dispatch, Command, bool, u64)>,
}
impl Host {
    pub fn open(dll: &Path, instance: u64, world: u64, uid: u64, leader: u64) -> Result<Self> {
        if instance == 0 || world == 0 || uid == 0 || leader == 0 || uid == leader {
            return Err(Error::Status(NA_INVALID_ARGUMENT));
        }
        let mut core = Core::open(dll, 1)?;
        let cfg = config(instance, world, uid, leader);
        if core.preflight(&cfg.manifest, NA_TEAMMATE_DIRECTION)?.ready != 1 {
            return Err(Error::Status(NA_UNSUPPORTED));
        }
        let host = core.attach(&cfg)?;
        let session = core.session(
            host,
            &na_session_config {
                direction: NA_TEAMMATE_DIRECTION,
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
            agent,
            session,
            uid,
            leader,
            world,
            sequence: 0,
            events: 0,
            owner: true,
            unknown: false,
            target: None,
            authorized: None,
            active: None,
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
    pub fn observe(&mut self, v: &View, sim: u64) -> Result<()> {
        if !self.owner
            || v.uid != self.uid
            || v.leader_uid != self.leader
            || v.world != self.world
            || v.size != size_of::<View>() as u32
            || v.version != 1
            || v.flags & !31 != 0
            || v.now_ns < v.sampled_ns
            || v.now_ns - v.sampled_ns > semantic::MAX_AGE_NS
            || !v.position.iter().all(|x| x.is_finite())
            || !v.health.is_finite()
            || v.health < 0.0
            || (v.flags & 8 != 0 && ((v.flags & 6 != 6) || !v.leader.iter().all(|x| x.is_finite())))
            || (v.flags & 16 != 0
                && (v.target_uid == 0
                    || v.target_uid == self.uid
                    || v.target_uid == self.leader
                    || !v.target.iter().all(|x| x.is_finite())
                    || !v.target_health.is_finite()
                    || v.target_health < 0.0))
        {
            return Err(Error::Status(NA_PERMISSION_DENIED));
        }
        if v.flags & 16 != 0 {
            if self.target.is_some_and(|id| id != v.target_uid) {
                return Err(Error::Status(NA_PERMISSION_DENIED));
            }
            if self.target.is_none() {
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
                self.target = Some(v.target_uid);
            }
        }
        let m = config(1, self.world, self.uid, self.leader).manifest;
        let mut o = na_observation::new();
        o.protocol.major = 1;
        o.identity = self.core.agent_info(self.agent)?.identity;
        o.sequence = self.sequence + 1;
        o.host_tick = v.tick;
        o.simulation_ns = sim;
        o.sampled_monotonic_ns = v.sampled_ns;
        o.permissions = NA_PLAYER | NA_TEAM;
        for i in 0..8 {
            if ((i == 3 || i == 4) && v.flags & 8 == 0) || (i >= 5 && v.flags & 16 == 0) {
                continue;
            }
            let p = &mut o.state[o.state_count as usize];
            p.name = m.observations[i].target;
            p.value.kind = m.observations[i].kind;
            match i {
                0 | 3 | 5 => {
                    let a = if i == 0 {
                        v.position
                    } else if i == 3 {
                        v.leader
                    } else {
                        v.target
                    };
                    p.value.vector = na_vector3 {
                        x: a[0],
                        y: a[1],
                        z: a[2],
                    };
                }
                1 => p.value.real = v.health,
                2 => p.value.integer = v.flags as i64,
                4 => p.value.entity = v.leader_uid,
                6 => p.value.real = v.target_health,
                _ => p.value.entity = v.target_uid,
            }
            o.state_count += 1;
        }
        self.core.observe(self.agent, &o)?;
        self.sequence = o.sequence;
        self.authorized = Some(*v);
        Ok(())
    }
    pub fn start(&mut self, c: Command) -> Result<na_dispatch> {
        teammate::validate(c)?;
        if !self.owner {
            return Err(Error::Status(NA_PERMISSION_DENIED));
        }
        if self.unknown || self.active.is_some() {
            return Err(Error::Status(NA_BUSY));
        }
        let v = self.authorized.ok_or(Error::Status(NA_STALE_OBSERVATION))?;
        if c.owner != 1
            || (c.kind != 0 && v.flags & 7 != 7)
            || (c.kind == 2 && (v.flags & 16 == 0 || c.target_uid != v.target_uid))
        {
            return Err(Error::Status(NA_PERMISSION_DENIED));
        }
        let mut a = na_action::new();
        a.protocol.major = 1;
        a.identity = self.core.agent_info(self.agent)?.identity;
        a.action_id = c.id;
        a.observation_sequence = self.sequence;
        a.deadline_monotonic_ns = self.core.now_ns()? + semantic::ACTION_NS;
        a.valid_until_tick = v.tick + 300;
        semantic::text(
            &mut a.capability,
            ["veloren.stop", "veloren.move", "veloren.primary"][c.kind as usize],
        );
        if c.kind != 0 {
            a.parameter_count = 2;
            semantic::text(
                &mut a.parameters[0].name,
                if c.kind == 1 { "direction" } else { "aim" },
            );
            a.parameters[0].value.kind = NA_VECTOR3;
            a.parameters[0].value.vector = na_vector3 {
                x: c.direction[0],
                y: c.direction[1],
                z: c.direction[2],
            };
            let p = &mut a.parameters[1];
            semantic::text(&mut p.name, if c.kind == 1 { "jump" } else { "target" });
            p.value.kind = if c.kind == 1 { NA_BOOL } else { NA_INT };
            p.value.integer = if c.kind == 1 {
                c.jump as i64
            } else {
                c.target_uid as i64
            };
        }
        let handle = self.core.submit(self.agent, &a)?;
        let d = match self
            .core
            .prepare(handle, NA_ADAPTER_EXECUTE, a.deadline_monotonic_ns)
        {
            Ok(d) => d,
            Err(error) => {
                // No controller execution occurred. Retire the submitted action
                // instead of accumulating an unreachable handle after admission failure.
                if self
                    .core
                    .cancel(handle)
                    .and_then(|_| self.core.release(handle))
                    .is_err()
                {
                    self.unknown = true;
                }
                return Err(error);
            }
        };
        self.active = Some((handle, d, c, false, v.tick));
        Ok(d)
    }
    /// The dispatch never leaves this owner object. Only this saved validated
    /// command can be delivered; repeated calls return None without execution.
    pub fn deliver(&mut self) -> Result<Option<Command>> {
        if !self.owner || self.unknown {
            return Err(Error::Status(NA_PERMISSION_DENIED));
        }
        let (_, d, c, delivered, _) = self
            .active
            .as_mut()
            .ok_or(Error::Status(NA_INVALID_HANDLE))?;
        self.core.check(d.lease)?;
        if *delivered {
            return Ok(None);
        }
        *delivered = true;
        Ok(Some(*c))
    }
    /// This is completion, not mere host acceptance. Call only after a native
    /// bounded action effect or neutral cancellation is independently verified.
    pub fn complete(&mut self, tick: u64, sim: u64, success: bool) -> Result<()> {
        self.finish(tick, sim, if success { NA_SUCCEEDED } else { NA_FAILED })
    }
    /// Request only. The caller must release native inputs and await a real
    /// neutral receipt before calling cancelled; the lease remains outstanding.
    pub fn request_cancel(&mut self) -> Result<()> {
        let (handle, _, _, _, _) = self.active.ok_or(Error::Status(NA_INVALID_HANDLE))?;
        self.core.cancel(handle)
    }
    pub fn cancelled(&mut self, tick: u64, sim: u64) -> Result<()> {
        let (handle, _, _, _, _) = self.active.ok_or(Error::Status(NA_INVALID_HANDLE))?;
        if self.core.action_info(handle)?.cancel_requested != 1 {
            return Err(Error::Status(NA_CONFLICT));
        }
        self.finish(tick, sim, NA_CANCELLED)
    }
    fn finish(&mut self, tick: u64, sim: u64, state: u32) -> Result<()> {
        let (handle, d, _, delivered, start) =
            self.active.ok_or(Error::Status(NA_INVALID_HANDLE))?;
        if !delivered || tick <= start {
            return Err(Error::Status(NA_CONFLICT));
        }
        let mut r = na_command_reply {
            identity: d.packet.identity,
            request_id: d.packet.request_id,
            action_id: d.packet.action_id,
            state,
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
        if let Some((handle, d, _, _, _)) = self.active.take() {
            let _ = self.core.complete(d.lease, None);
            if self.core.action_info(handle)?.state != NA_OUTCOME_UNKNOWN {
                return Err(Error::Status(NA_CONFLICT));
            }
            self.core.release(handle)?;
        }
        Ok(())
    }
    /// The caller first confirms native neutral state. This method retires the
    /// Agent binding and never claims that unbinding stopped the game itself.
    pub fn handoff(&mut self) -> Result<()> {
        if self.active.is_some() || self.unknown {
            return Err(Error::Status(NA_BUSY));
        }
        if !self.owner {
            return Err(Error::Status(NA_CONFLICT));
        }
        self.core.unbind(self.agent)?;
        self.owner = false;
        self.authorized = None;
        Ok(())
    }
    pub fn reclaim(&mut self) -> Result<()> {
        if self.owner || self.active.is_some() || self.unknown {
            return Err(Error::Status(NA_CONFLICT));
        }
        self.agent = self.core.bind(
            self.session,
            &na_agent_binding {
                permissions: NA_PLAYER | NA_TEAM,
                entity_id: self.uid,
                entity_generation: 1,
                ..na_agent_binding::new()
            },
        )?;
        self.owner = true;
        self.sequence = 0;
        self.authorized = None;
        Ok(())
    }
}

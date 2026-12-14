use super::*;
use veloren_native_agent::{gamer, npc, npc_host, teammate, teammate_host};

pub enum Role {
    Gamer(gamer::Host),
    Teammate(teammate_host::Host),
    Npc(npc_host::Host),
}

impl Role {
    pub fn open(index: usize, dll: &Path, world: u64, ids: &[u64; N]) -> Result<Self> {
        let instance = index as u64 + 1;
        Ok(match index {
            0 => Self::Gamer(gamer::Host::open(dll, instance, world, ids[index])?),
            1 => Self::Teammate(teammate_host::Host::open(
                dll, instance, world, ids[index], ids[0],
            )?),
            _ => Self::Npc(npc_host::Host::open(dll, instance, world, ids[index])?),
        })
    }

    pub fn observe(
        &mut self,
        s: Snapshot,
        t: &Truth,
        world: u64,
        leader: u64,
        party: bool,
    ) -> Result<()> {
        match self {
            Self::Gamer(h) => {
                h.frame(t.tick, t.sim)?;
                let mut view = gamer::View {
                    size: size_of::<gamer::View>() as u32,
                    version: 1,
                    family: 0,
                    flags: s.alive as u32,
                    sequence: t.tick,
                    uid: s.uid,
                    target_uid: 0,
                    slot: -1,
                    item_count: 0,
                    reserved: 0,
                    position: s.position,
                    home: s.position,
                    goal: s.position,
                    target: [0.; 3],
                    health: s.health,
                    target_health: 0.,
                };
                h.observe(&mut view, t.tick, t.sim)?;
            }
            Self::Teammate(h) => {
                let now = h.core.now_ns()?;
                h.frame(t.tick, t.sim)?;
                h.observe(
                    &teammate::View {
                        size: size_of::<teammate::View>() as u32,
                        version: 1,
                        world,
                        uid: s.uid,
                        leader_uid: leader,
                        flags: s.alive as u32 | if party { 6 } else { 0 },
                        tick: t.tick,
                        now_ns: now,
                        sampled_ns: now,
                        position: s.position,
                        health: s.health,
                        ..Default::default()
                    },
                    t.sim,
                )?;
            }
            // V06 bundles its observation and frame event into Host::start.
            Self::Npc(_) => {}
        }
        Ok(())
    }

    pub fn dispatch(
        &mut self,
        index: usize,
        id: u64,
        dir: [f64; 3],
        s: Snapshot,
        t: &Truth,
        world: u64,
        faults: bool,
    ) -> Result<()> {
        let kind = u32::from(dir != [0.; 3]);
        let unique = match self {
            Self::Gamer(h) => {
                let d = h.start(
                    id,
                    gamer::Command {
                        size: size_of::<gamer::Command>() as u32,
                        kind,
                        direction: dir,
                        ..Default::default()
                    },
                )?;
                if faults {
                    let mut foreign = d;
                    foreign.packet.identity.world_generation += 1;
                    if h.deliver(&foreign).is_ok() {
                        return Err("foreign world admitted".into());
                    }
                    foreign = d;
                    foreign.packet.identity.session_id += 1;
                    if h.deliver(&foreign).is_ok() {
                        return Err("foreign session admitted".into());
                    }
                }
                h.deliver(&d)? && (!faults || !h.deliver(&d)?)
            }
            Self::Teammate(h) => {
                let c = teammate::Command {
                    size: size_of::<teammate::Command>() as u32,
                    id,
                    kind,
                    direction: dir,
                    owner: 1,
                    ..Default::default()
                };
                h.start(c)?;
                h.deliver()? == Some(c) && (!faults || h.deliver()?.is_none())
            }
            Self::Npc(h) => {
                let now = h.core.now_ns()?;
                let v = npc::View {
                    size: size_of::<npc::View>() as u64,
                    version: 1,
                    role: index as u64 - 1,
                    uid: s.uid,
                    world,
                    tick: t.tick,
                    sampled_ns: now,
                    now_ns: now,
                    position: s.position,
                    health: s.health,
                    ..Default::default()
                };
                h.start(
                    &v,
                    s,
                    npc::Command {
                        size: size_of::<npc::Command>() as u64,
                        kind: kind as u64,
                        id,
                        direction: dir,
                        ..Default::default()
                    },
                    t.sim,
                )?;
                h.deliver()? && (!faults || !h.deliver()?)
            }
        };
        if !unique {
            return Err("delivery identity/duplicate contract failed".into());
        }
        Ok(())
    }

    pub fn complete(&mut self, t: &Truth, success: bool) -> Result<()> {
        match self {
            Self::Gamer(h) => h.complete(t.tick, t.sim, success)?,
            Self::Teammate(h) => h.complete(t.tick, t.sim, success)?,
            Self::Npc(h) => h.complete(t.tick, t.sim, u32::from(success))?,
        }
        Ok(())
    }
}

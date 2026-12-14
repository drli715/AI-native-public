use super::*;
use common::vol::ReadVol;

pub(super) fn party_targeted(ecs: &specs::World, ids: &[u64; N]) -> bool {
    let uids = ecs.read_storage::<Uid>();
    let agents = ecs.read_storage::<comp::Agent>();
    let healths = ecs.read_storage::<comp::Health>();
    (&ecs.entities(), &uids, &agents)
        .join()
        .any(|(entity, uid, agent)| {
            !ids.contains(&uid.0.get())
                && healths.get(entity).is_none_or(|h| !h.is_dead)
                && agent.target.as_ref().is_some_and(|target| {
                    target.hostile
                        && uids
                            .get(target.target)
                            .is_some_and(|victim| ids.contains(&victim.0.get()))
                })
        })
}

// Capture the state behind a successful handoff before the workload starts.
// Later health events can refer back to these UIDs without scanning the AI
// on measured frames or supplying server-only observations to the clients.
pub(super) fn record_handoff_scene(
    ecs: &specs::World,
    ids: &[u64; N],
    tick: u64,
    mut log: impl Write,
) -> Result<()> {
    let entities = ecs.entities();
    let uids = ecs.read_storage::<Uid>();
    let positions = ecs.read_storage::<comp::Pos>();
    let agents = ecs.read_storage::<comp::Agent>();
    let alignments = ecs.read_storage::<comp::Alignment>();
    let healths = ecs.read_storage::<comp::Health>();
    let auras = ecs.read_storage::<comp::Auras>();
    let entered = ecs.read_storage::<comp::EnteredAuras>();
    let bodies = ecs.read_storage::<comp::Body>();
    for (entity, uid, pos) in (&entities, &uids, &positions).join() {
        let id = uid.0.get();
        let agent = agents.get(entity);
        if !ids.contains(&id) && agent.is_none() && !auras.contains(entity) {
            continue;
        }
        let target = agent.and_then(|a| a.target.as_ref());
        writeln!(
            log,
            "{}",
            json!({
                "tick": tick, "uid": id, "position": pos.0.into_array(),
                "role": ids.iter().position(|&v| v == id).map(|i| NAMES[i]),
                "body": bodies.get(entity),
                "auras": auras.get(entity).map(|a| a.auras.iter().map(|(_, aura)| json!({
                    "kind":aura.aura_kind, "radius":aura.radius
                })).collect::<Vec<_>>()),
                "entered_auras": entered.get(entity).map(|a| &a.auras),
                "alignment": alignments.get(entity), "health": healths.get(entity).map(|h| h.current()),
                "target_uid": target.and_then(|t| uids.get(t.target)).map(|u| u.0.get()),
                "target_hostile": target.map(|t| t.hostile),
                "target_aggro_on": target.map(|t| t.aggro_on),
                "search_distance": agent.map(|a| a.psyche.search_dist()),
            })
        )?;
    }
    log.flush()?;
    Ok(())
}

pub(super) fn attacker_info(ecs: &specs::World, uid: Uid) -> Option<serde_json::Value> {
    let entity = ecs.read_resource::<common::uid::IdMaps>().uid_entity(uid)?;
    Some(json!({
        "uid": uid.0.get(), "body": ecs.read_storage::<comp::Body>().get(entity),
        "position": ecs.read_storage::<comp::Pos>().get(entity).map(|p| p.0.into_array()),
        "alignment": ecs.read_storage::<comp::Alignment>().get(entity),
        "health": ecs.read_storage::<comp::Health>().get(entity).map(|h| h.current()),
    }))
}

// Local setup controllers own the roster until the measured Agent hosts bind.
// Each defender can aim only at a party member's actual damage source that the
// defender can also see in their own native client.
fn visible_delta(c: &Client, uid: u64) -> Option<vek::Vec3<f32>> {
    let ecs = c.state().ecs();
    let (e, _) = (&ecs.entities(), &ecs.read_storage::<Uid>())
        .join()
        .find(|(_, id)| id.0.get() == uid)?;
    if ecs.read_storage::<comp::Health>().get(e)?.is_dead {
        return None;
    }
    let positions = ecs.read_storage::<comp::Pos>();
    let from = positions.get(c.entity())?.0 + vek::Vec3::unit_z() * 1.0;
    let to = positions.get(e)?.0 + vek::Vec3::unit_z() * 0.5;
    let delta = to - from;
    if !matches!(
        c.state()
            .terrain()
            .ray(from, to)
            .until(|b| b.is_solid())
            .cast()
            .1,
        Ok(None)
    ) {
        return None;
    }
    Some(delta)
}

fn defense_movement(
    target: Option<vek::Vec3<f32>>,
    ally: Option<vek::Vec3<f32>>,
    under_attack: bool,
) -> [f64; 3] {
    let destination = if under_attack && ally.is_some_and(|d| d.x.hypot(d.y) > 4.0) {
        ally
    } else {
        target.or(ally)
    };
    let Some(d) = destination else { return [0.; 3] };
    let distance = d.x.hypot(d.y);
    if distance > 1.8 {
        [f64::from(d.x / distance), f64::from(d.y / distance), 0.]
    } else {
        [0.; 3]
    }
}

fn swing_can_hit_ally(offset: vek::Vec2<f32>, aim: vek::Vec2<f32>, radius: f32) -> bool {
    let distance = offset.magnitude();
    if distance <= radius {
        return true;
    }
    // The starter sword has a 3-voxel, 45-degree primary. Include the
    // humanoid bodies and a small margin for movement through the swing.
    distance <= 3.0 + 2.0 * radius
        && offset.angle_between(aim) < std::f32::consts::FRAC_PI_4 + (radius / distance).atan()
}

fn swing_clear(c: &Client, ids: &[u64; N], aim: vek::Vec3<f32>) -> bool {
    let ecs = c.state().ecs();
    let pos = ecs.read_storage::<comp::Pos>();
    let Some(origin) = pos.get(c.entity()) else {
        return false;
    };
    let oris = ecs.read_storage::<comp::Ori>();
    let Some(ori) = oris.get(c.entity()) else {
        return false;
    };
    let facing = ori.look_vec().xy();
    if aim.xy().magnitude_squared() < 0.001 || facing.magnitude_squared() < 0.001 {
        return false;
    }
    let uids = ecs.read_storage::<Uid>();
    let bodies = ecs.read_storage::<comp::Body>();
    let entities = ecs.entities();
    !(&entities, &uids, &pos, &bodies)
        .join()
        .any(|(e, u, p, b)| {
            if e == c.entity() || !ids.contains(&u.0.get()) {
                return false;
            }
            let offset = (p.0 - origin.0).xy();
            let radius = b.max_radius() + 0.5;
            swing_can_hit_ally(offset, aim.xy(), radius)
                || swing_can_hit_ally(offset, facing, radius)
        })
}

pub fn enter(g: &mut Game, folder: &Path, ids: [u64; N], goal: [f64; 3]) -> Result<()> {
    let mut evidence = File::create_new(folder.join("admission.jsonl"))?;
    let mut last_hit = [None; N];
    let mut pressed = [false; N];
    let mut threat = None;
    let mut gate = readiness::ReleaseGate::default();
    let mut targeted = false;
    let started = Instant::now();
    loop {
        if started.elapsed() >= readiness::DEADLINE {
            return Err("native admission could not drain combat in 60s".into());
        }
        let mut disturbed = false;
        for (i, c) in g.clients.iter().enumerate() {
            let ecs = c.state().ecs();
            let storage = ecs.read_storage::<comp::Health>();
            let h = storage.get(c.entity()).ok_or("admission health missing")?;
            if h.is_dead {
                return Err(format!(
                    "{} died during admission; native change {:?}",
                    NAMES[i], h.last_change
                )
                .into());
            }
            let hit = h.last_change;
            if hit.amount < 0. && last_hit[i] != Some(hit.instance) {
                last_hit[i] = Some(hit.instance);
                disturbed = true;
                let src = hit
                    .by
                    .map(|b| b.uid().0.get())
                    .filter(|id| !ids.contains(id));
                if let Some(uid) = src {
                    threat = Some((uid, i, Instant::now()));
                }
                writeln!(
                    evidence,
                    "{}",
                    json!({"event":"incoming_damage","role":NAMES[i],
                    "health":h.current(),"source":src,"native_change":hit})
                )?;
            }
        }
        let mut dirs = [[0.; 3]; N];
        let mut aims = [None; N];
        // The Gamer and Guard wield their original starter weapons. No game
        // authority, immutable flags, scripted damage or health writes are used.
        for (i, partner) in [(0, 2), (2, 0)] {
            let c = &mut g.clients[i];
            let report = threat.filter(|(_, _, t)| t.elapsed() < Duration::from_secs(8));
            let target = report.and_then(|(uid, _, _)| visible_delta(c, uid).map(|d| (uid, d)));
            let in_reach = target.filter(|(_, d)| d.magnitude() <= 3.0);
            let attack = in_reach.is_some_and(|(_, d)| swing_clear(c, &ids, d));
            if let Some((_, delta)) = target {
                disturbed = true;
                aims[i] = common::util::Dir::from_unnormalized(delta);
            }
            // A hit can land outside the other defender's melee reach or
            // behind cover. Regroup on the visible ally until both can assist.
            // An ally's report alone never authorizes a blind primary input.
            let rally = report.and_then(|(_, victim, _)| {
                let ally = if victim == i { partner } else { victim };
                visible_delta(c, ids[ally])
            });
            dirs[i] = defense_movement(
                target.map(|(_, d)| d),
                rally,
                report.is_some_and(|(_, victim, _)| victim == i),
            );
            if let Some((_, d)) = in_reach.filter(|_| !attack) {
                // Take different sides of the target instead of starting a
                // primary through another member of the native party.
                if let Some(side) = vek::Vec2::new(-d.y, d.x).try_normalized() {
                    let sign = if i == 0 { 1.0 } else { -1.0 };
                    dirs[i] = [f64::from(side.x * sign), f64::from(side.y * sign), 0.0];
                }
            }
            disturbed |= dirs[i] != [0.; 3];
            if attack != pressed[i] {
                c.handle_input(comp::InputKind::Primary, attack, None, None);
                pressed[i] = attack;
                writeln!(
                    evidence,
                    "{}",
                    json!({"event":"primary","role":NAMES[i],"down":attack,
                    "source":target.map(|(uid,_)|uid)})
                )?;
            }
        }
        g.tick_aimed(&dirs, &aims)?;
        g.draw(goal)?;
        let truth = *g.truth.lock().unwrap();
        if truth.party_targeted != targeted {
            targeted = truth.party_targeted;
            writeln!(
                evidence,
                "{}",
                json!({
                    "event":"party_targeted","active":targeted,"tick":truth.tick
                })
            )?;
        }
        for (i, a) in truth.actors.iter().enumerate() {
            if a.uid == ids[i] && !a.alive {
                return Err(format!(
                    "{} died during admission at authority tick {}, UID {}; see native-health.jsonl",
                    NAMES[i], truth.tick, a.uid
                ).into());
            }
        }
        let neutral = truth
            .actors
            .iter()
            .zip(ids)
            .all(|(a, id)| a.uid == id && a.alive && a.neutral);
        let clear =
            g.gfx.as_ref().unwrap().ready() && neutral && !disturbed && !pressed.contains(&true);
        if gate.ready(
            started.elapsed(),
            clear,
            truth.tick,
            truth.sim,
            truth.last_combat_tick,
        ) {
            // Recheck against a fresh server tick before transferring ownership.
            let (reply, ack) = mpsc::sync_channel(1);
            g.control.send(Control::Release(truth.tick, reply))?;
            let remaining = readiness::DEADLINE.saturating_sub(started.elapsed());
            let Some(released) = ack.recv_timeout(remaining)? else {
                gate = readiness::ReleaseGate::default();
                continue;
            };
            if started.elapsed() >= readiness::DEADLINE {
                return Err("native admission handoff exceeded 60s".into());
            }
            writeln!(
                evidence,
                "{}",
                json!({"event":"released","tick":released.tick,
                "observed_tick":truth.tick,"last_combat_tick":released.last_combat_tick,
                "elapsed_seconds":started.elapsed().as_secs_f64(),"uids":ids,
                "health":g.clients.iter().map(|c|c.state().ecs().read_storage::<comp::Health>()
                    .get(c.entity()).map(|h|h.current())).collect::<Vec<_>>()})
            )?;
            evidence.sync_all()?;
            return Ok(());
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn guard_holds_primary_when_a_party_member_is_in_the_swing() {
        let aim = vek::Vec2::new(1., 0.);
        assert!(swing_can_hit_ally(vek::Vec2::zero(), aim, 1.));
        assert!(swing_can_hit_ally(vek::Vec2::new(2., 0.5), aim, 1.));
        assert!(!swing_can_hit_ally(vek::Vec2::new(-2., 0.), aim, 1.));
        assert!(!swing_can_hit_ally(vek::Vec2::new(7., 0.), aim, 1.));
    }

    #[test]
    fn handoff_records_roles_and_ai_before_the_first_hit() {
        use specs::Builder;

        let mut ecs = specs::World::new();
        ecs.register::<Uid>();
        ecs.register::<comp::Pos>();
        ecs.register::<comp::Agent>();
        ecs.register::<comp::Alignment>();
        ecs.register::<comp::Health>();
        ecs.register::<comp::Auras>();
        ecs.register::<comp::EnteredAuras>();
        ecs.register::<comp::Body>();
        let uid = |id| Uid(std::num::NonZeroU64::new(id).unwrap());
        let pos = comp::Pos(vek::Vec3::new(656., 1904., 1.));
        let guard = ecs.create_entity().with(uid(3)).with(pos).build();
        let body = comp::Body::Humanoid(comp::body::humanoid::Body::iter().next().unwrap());
        let mut agent = comp::Agent::from_body(&body);
        agent.target = Some(comp::agent::Target::new(guard, true, 1., false, None));
        ecs.create_entity()
            .with(uid(41))
            .with(pos)
            .with(agent)
            .with(comp::Alignment::Enemy)
            .build();
        ecs.create_entity()
            .with(uid(201))
            .with(pos)
            .with(comp::Agent::from_body(&body))
            .build();
        ecs.create_entity().with(uid(300)).with(pos).build();
        let mut buf = Vec::new();
        record_handoff_scene(&ecs, &[1, 2, 3, 4, 5, 6], 971, &mut buf).unwrap();
        let rows: Vec<serde_json::Value> = std::str::from_utf8(&buf)
            .unwrap()
            .lines()
            .map(|line| serde_json::from_str(line).unwrap())
            .collect();
        assert_eq!(rows.len(), 3);
        assert!(rows.iter().all(|row| row["tick"] == 971));
        assert!(
            rows.iter()
                .any(|row| row["uid"] == 3 && row["role"] == "Guard")
        );
        assert!(rows.iter().any(|row| row["uid"] == 41
            && row["target_uid"] == 3
            && row["target_hostile"] == true
            && row["target_aggro_on"] == false));
        assert!(
            rows.iter()
                .any(|row| row["uid"] == 201 && row["target_uid"].is_null())
        );
    }

    #[test]
    fn separated_defenders_converge_after_a_party_hit() {
        // Native positions at the first hit in the local r3 run.
        let to_guard = vek::Vec3::new(656.9431 - 655.9226, 1905.6034 - 1898.458, 0.);
        let to_attacker = vek::Vec3::new(0., -2., 0.);
        let gamer = defense_movement(Some(to_attacker), Some(to_guard), true);
        let guard = defense_movement(None, Some(-to_guard), false);
        assert!(gamer[1] > 0.9 && guard[1] < -0.9);
        assert_eq!(defense_movement(None, None, false), [0.; 3]);
    }

    #[test]
    fn support_closes_within_sword_reach_then_stops() {
        assert_eq!(
            defense_movement(Some(vek::Vec3::new(3.4, 0., 0.)), None, false),
            [1., 0., 0.]
        );
        assert_eq!(
            defense_movement(Some(vek::Vec3::new(1.5, 0., 0.)), None, false),
            [0.; 3]
        );
    }
}

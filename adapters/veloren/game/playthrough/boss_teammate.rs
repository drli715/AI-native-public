use super::*;
use crate::teammate_support::{SupportTactics, choose_support};

const TEAMMATE_BOW_RANGE: f32 = 52.0;
const TEAMMATE_FIREBOMB_RANGE: f32 = 38.0;
const TEAMMATE_FIREBOMB_RADIUS: f32 = 4.0;

fn teammate_stride(
    client: &Client,
    player: Actor,
    boss: Actor,
    lead: Actor,
    arena_center: Vec2<f32>,
    tick: u64,
    recovering: bool,
    double_vortex: bool,
    standoff: bool,
    vortex: f32,
) -> Vec2<f32> {
    let Some(body) = BodyClearance::own(client).filter(|_| player.grounded) else { return Vec2::zero(); };
    let terrain = client.state().terrain();
    let from = player.pos.xy();
    let boss_position = boss.pos.xy();
    let lead_position = lead.pos.xy();
    let edge = mindflayer_arena_edge(from, arena_center);
    let wall = observed_wall_contact(client);
    let outward = (from - boss_position).try_normalized()
        .or_else(|| (arena_center - from).try_normalized()).unwrap_or_else(Vec2::unit_x);
    let lead_outward = (lead_position - boss_position).try_normalized().unwrap_or(-outward);
    let first_side = if (tick / 90) % 2 == 0 { 1.0 } else { -1.0 };
    let tangent = Vec2::new(-outward.y, outward.x) * first_side;
    let far_goal = mindflayer_far_arc_goal(boss_position, arena_center, -1.0, TEAMMATE_BOW_RANGE);
    let from_distance = from.distance(boss_position);
    let from_side = outward.dot(lead_outward);
    let desired_distance = if recovering || double_vortex { 35.0 } else { 30.0 };
    let maximum_distance = if standoff { TEAMMATE_BOW_RANGE - 2.0 }
        else if recovering || double_vortex { 39.0 } else { 35.0 };
    let lane_score = |point: Vec2<f32>| {
        let distance = point.distance(boss_position);
        let same_side = (point - boss_position).try_normalized().map_or(0.0, |heading| heading.dot(lead_outward));
        let separation_cost = (desired_distance - distance).max(0.0) * if double_vortex { 4.0 } else { 2.0 }
            + (distance - maximum_distance).max(0.0) * 1.2;
        let edge_cost = (mindflayer_arena_edge(point, arena_center) - 27.0).max(0.0) * 0.7;
        let lead_cost = (9.0 - point.distance(lead_position)).max(0.0) * if recovering { 1.3 } else { 0.6 };
        let arc_cost = far_goal.map_or(0.0, |goal| point.distance(goal) * 0.35);
        -separation_cost - edge_cost - lead_cost - same_side * 3.0 - arc_cost
    };
    let start_score = lane_score(from);
    let momentum = player.pos + player.vel.xy().with_z(0.0) * 0.12;
    [outward, outward + tangent, outward - tangent, tangent, -tangent,
        -outward + tangent, -outward - tangent, -outward, arena_center - from]
        .into_iter().filter_map(|heading| heading.try_normalized())
        .filter_map(|direction| {
            let point = player.pos + direction.with_z(0.0) * 2.5;
            let runway = player.pos + direction.with_z(0.0) * 3.5;
            let score = lane_score(point.xy());
            let inside = from_distance <= vortex;
            let opens_drink_lane = recovering && from_distance >= 12.0
                && direction.dot(outward) >= 0.22 && runway.xy().distance(boss_position) <= 41.0;
            let leaves_vortex = !double_vortex || (
                point.xy().distance(boss_position) >= from_distance + 0.35
                    && runway.xy().distance(boss_position) >= from_distance + 0.75
                    && ((runway.xy() - boss_position).try_normalized().is_some_and(|heading| {
                        heading.dot(lead_outward) <= from_side.max(0.0) + 0.02
                    }) || far_goal.is_some_and(|goal| runway.xy().distance(lead_position) >= 11.0
                        && runway.xy().distance_squared(goal) < from.distance_squared(goal)))
            );
            let travel = runway.xy() - from;
            let closest_to_lead = ((lead_position - from).dot(travel) / travel.magnitude_squared()).clamp(0.0, 1.0);
            let clear_of_lead = (from + travel * closest_to_lead).distance(lead_position) + 0.1
                >= from.distance(lead_position).min(4.0);
            let stable = body.supported_walk(&terrain, player.pos, momentum)
                && body.supported_walk(&terrain, momentum, runway);
            let off_wall = wall.is_some_and(|wall| player.vel.xy().magnitude_squared() <= 4.0
                && mindflayer_contact_step(&terrain, body, player.pos, point, wall)
                && body.supported_walk(&terrain, point, runway));
            ((score > start_score + 0.22 || opens_drink_lane)
                && mindflayer_arena_edge(runway.xy(), arena_center) <= edge.max(MINDFLAYER_RUNWAY_RADIUS)
                && (inside || outside_vortex_path(from, runway.xy(), boss_position, vortex)
                    && outside_vortex_path(from, momentum.xy(), boss_position, vortex)
                    && outside_vortex_path(momentum.xy(), runway.xy(), boss_position, vortex))
                && leaves_vortex && clear_of_lead
                && wall.is_none_or(|wall| direction.dot(wall) <= 0.1)
                && (stable || off_wall)).then_some((direction, opens_drink_lane, score))
        })
        .max_by(|left, right| left.1.cmp(&right.1).then_with(|| left.2.total_cmp(&right.2)))
        .map_or_else(Vec2::zero, |(direction, _, _)| direction)
}

fn boss_aimed_at_lead(client: &Client, boss: BowTarget, player: Actor, lead: Actor) -> bool {
    let ecs = client.state().ecs();
    let activity = ecs.read_storage::<comp::CharacterActivity>();
    let orientations = ecs.read_storage::<comp::Ori>();
    let look = activity.get(boss.entity).and_then(|activity| activity.look_dir)
        .or_else(|| orientations.get(boss.entity).map(|orientation| orientation.look_dir()));
    let to_lead = (lead.pos.xy() - boss.actor.pos.xy()).try_normalized();
    let to_teammate = (player.pos.xy() - boss.actor.pos.xy()).try_normalized();
    look.and_then(|look| look.xy().try_normalized()).zip(to_lead.zip(to_teammate))
        .is_some_and(|(look, (to_lead, to_teammate))| {
            look.dot(to_lead) >= 0.60 && look.dot(to_lead) >= look.dot(to_teammate) + 0.22
        })
}

pub(super) fn teammate_projectile_path(
    client: &Client,
    player: Actor,
    ally: Option<Actor>,
    target: BowTarget,
    origin: Vec3<f32>,
    aim: common::util::Dir,
    speed: f32,
) -> Option<(Vec3<f32>, f32)> {
    let velocity = *aim * speed + player.vel;
    let closing = (velocity - target.actor.vel).xy();
    let flight = (target.center - origin).xy().dot(closing) / closing.magnitude_squared().max(f32::EPSILON);
    if !(0.01..=0.65).contains(&flight) {
        return None;
    }
    let terrain = client.state().terrain();
    let at = |time: f32| origin + velocity * time
        - Vec3::unit_z() * (0.5 * common::consts::GRAVITY * time.powi(2));
    (0..4).all(|segment| {
        let start_time = flight * segment as f32 * 0.25;
        let end_time = start_time + flight * 0.25;
        let (start, end) = (at(start_time), at(end_time));
        let (distance, hit) = terrain.ray(start, end).until(|block| block.is_solid()).max_iter(128).cast();
        let clears_ally = ally.is_none_or(|ally| {
            let relative_start = start - (ally.pos + ally.vel * start_time + Vec3::unit_z());
            let relative_end = end - (ally.pos + ally.vel * end_time + Vec3::unit_z());
            let travel = relative_end - relative_start;
            let along = (-relative_start.dot(travel) / travel.magnitude_squared().max(f32::EPSILON)).clamp(0.0, 1.0);
            (relative_start + travel * along).magnitude_squared() > 1.5_f32.powi(2)
        });
        matches!(hit, Ok(None)) && distance >= start.distance(end) - 0.02
            && clears_ally
    }).then_some((at(flight), flight))
}

fn teammate_clear_aim(client: &Client, player: Actor, lead: Actor, target: BowTarget) -> Option<common::util::Dir> {
    let origin = bow_origin(client, player)?;
    if let Some(aim) = mindflayer_precision_aim(client, player, target, Some(lead)) {
        return Some(aim);
    }
    let speed = native_bow_speed(client);
    let aim = aim_bow_point(player, target, origin, target.center, speed)?;
    teammate_projectile_path(client, player, Some(lead), target, origin, aim, speed).map(|_| aim)
}

fn teammate_owned_husks(
    client: &Client,
    player: Actor,
    boss: Actor,
    focus: Option<(u64, u64)>,
) -> Vec<BowTarget> {
    let ecs = client.state().ecs();
    let mut husks: Vec<_> = (&ecs.entities(), &ecs.read_storage::<comp::Alignment>(),
        &ecs.read_storage::<comp::Body>(), &ecs.read_storage::<comp::Pos>()).join()
        .filter(|(_, alignment, body, position)| owned_mindflayer_husk(alignment, body, boss.uid)
            && (position.0.z - boss.pos.z).abs() <= 5.0
            && position.0.distance_squared(player.pos) <= TEAMMATE_BOW_RANGE.powi(2))
        .filter_map(|(entity, _, _, _)| visible_bow_target(client, player, entity, TEAMMATE_BOW_RANGE))
        .collect();
    let focused = |husk: &BowTarget| Some((boss.uid, husk.actor.uid)) == focus;
    husks.sort_unstable_by(|left, right| focused(right).cmp(&focused(left))
        .then_with(|| left.actor.health.total_cmp(&right.actor.health))
        .then_with(|| left.actor.pos.distance_squared(player.pos)
            .total_cmp(&right.actor.pos.distance_squared(player.pos))));
    husks
}

fn close_firebomb_pack(husks: &[BowTarget], player: Actor) -> bool {
    husks.iter().filter(|husk| husk.actor.pos.distance_squared(player.pos) <= 28.0_f32.powi(2)).take(2).count() == 2
}

pub(super) fn visible_firebomb_pack(client: &Client, player: Actor, boss: Actor) -> bool {
    close_firebomb_pack(&teammate_owned_husks(client, player, boss, None), player)
}

fn firebomb_covers_body(impact: Vec3<f32>, radius: f32, center: Vec3<f32>, body_radius: f32, height: f32) -> bool {
    let half_height = height / 2.0;
    let horizontal = impact.xy().distance(center.xy()) - body_radius;
    let vertical = (impact.z - (center.z + half_height)).abs() - half_height;
    horizontal.max(vertical).max(0.0) <= radius
}

#[test]
fn firebomb_blast_reaches_adjacent_husk_hulls_without_extending_the_native_radius() {
    let impact = Vec3::new(0.0, 0.0, 1.35);
    assert!(firebomb_covers_body(impact, 4.0, Vec3::new(4.0, 0.0, 1.35), 0.85, 2.7));
    assert!(!firebomb_covers_body(impact, 4.0, Vec3::new(5.0, 0.0, 1.35), 0.85, 2.7));
    assert!(!firebomb_covers_body(impact, 4.0, Vec3::new(0.0, 0.0, 6.0), 0.85, 2.7));
}

fn firebomb_aim(
    client: &Client,
    player: Actor,
    ally: Option<Actor>,
    husks: &[BowTarget],
    required_target: Option<u64>,
    minimum_hits: usize,
) -> Option<(BowTarget, common::util::Dir)> {
    use common::comp::projectile::ProjectileConstructorKind;

    if husks.len() < minimum_hits || !player.grounded || player.health <= 45.0
        || husks.iter().any(|husk| husk.actor.pos.distance_squared(player.pos) < 7.0_f32.powi(2))
    {
        return None;
    }
    let origin = bow_origin(client, player)?;
    let (base_speed, radius) = match client.current::<comp::CharacterState>() {
        Some(comp::CharacterState::BasicRanged(attack))
            if attack.static_data.projectile_body == comp::Body::Object(comp::body::object::Body::BoltFire) =>
        {
            let ProjectileConstructorKind::Explosive { radius, .. } = attack.static_data.projectile.kind else { return None; };
            (attack.static_data.projectile_speed, radius)
        }
        _ => (70.0, TEAMMATE_FIREBOMB_RADIUS),
    };
    let speed = base_speed * client.current::<comp::Stats>().map_or(1.0, |stats| stats.projectile_speed_mult);
    let player_clearance = (radius + 2.5).powi(2);
    let bodies = client.state().ecs().read_storage::<comp::Body>();
    let terrain = client.state().terrain();
    husks.iter().copied().enumerate()
        .filter(|(_, target)| required_target.is_none_or(|uid| target.actor.uid == uid)
            && target.center.distance_squared(origin) <= TEAMMATE_FIREBOMB_RANGE.powi(2))
        .filter_map(|(order, target)| {
            let estimate = (origin.distance(target.center) / speed.max(1.0)).min(0.62);
            let relative = target.actor.vel - player.vel;
            let lead_motion = relative * (estimate * 16.0 / relative.magnitude().max(16.0));
            let aim = common::comp::projectile::aim_projectile(speed, origin, target.center + lead_motion, false)?;
            let (impact, flight) = teammate_projectile_path(client, player, ally, target, origin, aim, speed)?;
            if minimum_hits == 1 {
                let body = bodies.get(target.entity)?;
                let target_feet = target.actor.pos + target.actor.vel * flight;
                if impact.xy().distance_squared(target_feet.xy()) > body.max_radius().powi(2)
                    || !(target_feet.z..=target_feet.z + body.height()).contains(&impact.z)
                {
                    return None;
                }
            }
            let allies_clear = std::iter::once(player).chain(ally).all(|actor| {
                let start = actor.pos + Vec3::unit_z();
                let travel = actor.vel * flight;
                let fraction = ((impact - start).dot(travel) / travel.magnitude_squared().max(f32::EPSILON)).clamp(0.0, 1.0);
                impact.distance_squared(start + travel * fraction) >= player_clearance
            });
            let group = husks.iter().filter(|husk| {
                let Some(body) = bodies.get(husk.entity) else { return false; };
                let height = body.height();
                let center = husk.actor.pos + husk.actor.vel * flight + Vec3::unit_z() * (height * 0.5);
                if !firebomb_covers_body(impact, radius, center, body.max_radius(), height) {
                    return false;
                }
                let (distance, hit) = terrain.ray(impact, center).until(|block| block.is_opaque()).max_iter(64).cast();
                hit.is_ok() && distance + 0.1 >= impact.distance(center)
            }).count();
            (allies_clear && group >= minimum_hits).then_some((target, aim, group, order))
        })
        .max_by(|left, right| left.2.cmp(&right.2).then_with(|| right.3.cmp(&left.3)))
        .map(|(target, aim, _, _)| (target, aim))
}

pub(super) fn native_husk_summon(
    client: &Client, boss: BowTarget,
) -> Option<(common::states::utils::StageSection, f32, f32)> {
    use common::states::{basic_summon::SummonInfo, utils::StageSection};

    let states = client.state().ecs().read_storage::<comp::CharacterState>();
    let comp::CharacterState::BasicSummon(summon) = states.get(boss.entity)? else { return None; };
    let SummonInfo::Npc { body: comp::Body::BipedSmall(body), summon_distance, .. } = &summon.static_data.summon_info
    else { return None; };
    if body.species != comp::body::biped_small::Species::Husk { return None; }
    let duration = match summon.stage_section {
        StageSection::Buildup => summon.static_data.buildup_duration,
        StageSection::Action => summon.static_data.cast_duration,
        StageSection::Recover => summon.static_data.recover_duration,
        _ => return None,
    };
    let radius = summon_distance.0.max(summon_distance.1);
    (radius.is_finite() && radius >= 0.0).then_some((summon.stage_section, radius,
        duration.saturating_sub(summon.timer).as_secs_f32()))
}

pub(super) fn visible_husk_summon(
    client: &Client, player: Actor, boss: BowTarget, native_boss: Actor, staff_active: bool,
) -> bool {
    use common::states::utils::StageSection;

    native_husk_summon(client, boss).is_some_and(|(stage, radius, remaining)| {
        let seconds = remaining.min(0.5);
        let shooter = player.pos.xy() + player.vel.xy() * seconds;
        let spawn_center = native_boss.pos.xy() + native_boss.vel.xy() * seconds;
        native_boss.uid == boss.actor.uid
            && (matches!(stage, StageSection::Buildup | StageSection::Action) || staff_active && stage == StageSection::Recover)
            && shooter.distance(spawn_center).min(player.pos.xy().distance(native_boss.pos.xy()))
                >= mindflayer_summon_distance(client, native_boss, player, radius)
    })
}

pub(super) fn firebomb_recovery_window(client: &Client, player: Actor, boss: Actor) -> bool {
    use common::states::utils::StageSection;

    if player.health <= 45.0 {
        return false;
    }
    let ecs = client.state().ecs();
    let ids = ecs.read_resource::<common::uid::IdMaps>();
    let states = ecs.read_storage::<comp::CharacterState>();
    std::num::NonZeroU64::new(boss.uid).and_then(|uid| ids.uid_entity(Uid(uid)))
        .and_then(|entity| states.get(entity)).is_some_and(|state| match state {
            comp::CharacterState::Blink(blink) if blink.stage_section == StageSection::Buildup => {
                let remaining = blink.static_data.buildup_duration.saturating_sub(blink.timer).as_secs_f32();
                let player_at_arrival = player.pos.xy() + player.vel.xy() * (remaining + 0.20).min(0.75);
                let clearance = mindflayer_vortex_clearance(client, boss.uid, player.uid) + 0.55;
                blink.static_data.ability_info.input_attr.and_then(|input| input.select_pos).is_some_and(|destination| {
                    destination.x.is_finite() && destination.y.is_finite() && destination.z.is_finite()
                        && outside_vortex_path(player.pos.xy(), player_at_arrival, destination.xy(), clearance)
                })
            }
            comp::CharacterState::BasicBeam(beam)
                if matches!(beam.stage_section, StageSection::Buildup | StageSection::Action) => {
                player.pos.distance_squared(boss.pos) > (beam.static_data.range + 3.0).powi(2)
            }
            _ => true,
        })
}

pub(crate) fn stock_firebomb_windup_aim(
    client: &Client,
    boss: Actor,
    ally: Option<Actor>,
    target_uid: u64,
    issued_ticks: u64,
) -> Option<common::util::Dir> {
    use common::states::utils::StageSection;

    let pending = match client.current::<comp::CharacterState>() {
        Some(comp::CharacterState::BasicRanged(attack)) => {
            attack.static_data.projectile_body == comp::Body::Object(comp::body::object::Body::BoltFire)
                && !attack.exhausted && matches!(attack.stage_section, StageSection::Buildup | StageSection::Recover)
        }
        Some(comp::CharacterState::Idle(_) | comp::CharacterState::Wielding(_)) => issued_ticks <= 8,
        _ => false,
    };
    if !pending || !boss.alive || boss.health <= BOSS_TEST_TEAMMATE_STOP_HP || client.current_site() != BOSS_TEST_DUNGEON
    {
        return None;
    }
    if stock_fixture_weapon(client.state().ecs(), client.entity(), EquipSlot::ActiveMainhand) != Some(BOSS_TEST_STAFF) {
        return None;
    }
    let player = actor(client.state().ecs(), client.entity()).filter(|player| player.alive && player.grounded)?;
    let vortex = mindflayer_vortex_clearance(client, boss.uid, player.uid);
    if (player.pos.z - boss.pos.z).abs() > 5.0
        || player.pos.xy().distance_squared(boss.pos.xy()) < vortex.powi(2)
        || observed_purple_impact(client, player).is_some_and(|impact| impact.seconds <= 0.60)
        || !firebomb_recovery_window(client, player, boss)
    {
        return None;
    }
    let ally = ally.filter(|ally| ally.alive && (ally.pos.z - player.pos.z).abs() <= 5.0);
    let husks = teammate_owned_husks(client, player, boss, Some((boss.uid, target_uid)));
    firebomb_aim(client, player, ally, &husks, Some(target_uid), 1).map(|(_, aim)| aim)
}

pub(super) fn lead_firebomb_aim(
    client: &Client,
    player: Actor,
    ally: Option<Actor>,
    boss: Actor,
    focus: Option<(u64, u64)>,
    required_target: Option<u64>,
) -> Option<(BowTarget, common::util::Dir)> {
    let allies = ally.filter(|ally| ally.alive && (ally.pos.z - player.pos.z).abs() <= 5.0);
    let husks = teammate_owned_husks(client, player, boss, focus);
    firebomb_aim(client, player, allies, &husks, required_target, 2)
}

pub(crate) fn stock_teammate_decision(
    client: &Client,
    boss: Actor,
    lead: Actor,
    tick: u64,
    focused_husk: Option<(u64, u64)>,
    staff_active: bool,
    staff_available: bool,
) -> (comp::ControllerInputs, Option<u64>, bool) {
    let Some(player) = actor(client.state().ecs(), client.entity()).filter(|player| player.alive) else {
        return (Default::default(), None, false);
    };
    if !lead.alive || !boss.alive || client.current_site() != BOSS_TEST_DUNGEON
        || (player.pos.z - boss.pos.z).abs() > 5.0
    {
        return (Default::default(), None, false);
    }
    choose_support(&BossTeammateTactics {
        client, player, lead, boss, tick, focused_husk, staff_active, staff_available,
        arena_center: TerrainChunkSize::center_wpos(overland::chunk(Vec2::from(BOSS_TEST_SITE))).as_::<f32>(),
        target: bow_target_by_uid(client, player, boss.uid, TEAMMATE_BOW_RANGE),
        purple: observed_purple_impact(client, player),
    })
}

struct BossTeammateTactics<'a> {
    client: &'a Client,
    player: Actor,
    lead: Actor,
    boss: Actor,
    tick: u64,
    focused_husk: Option<(u64, u64)>,
    staff_active: bool,
    staff_available: bool,
    arena_center: Vec2<f32>,
    target: Option<BowTarget>,
    purple: Option<PurpleImpact>,
}

struct BossTeammatePosition {
    inputs: comp::ControllerInputs,
    recovering: bool,
    double_vortex: bool,
    standoff_shot: bool,
    outside_vortex: bool,
}

impl SupportTactics for BossTeammateTactics<'_> {
    type Position = BossTeammatePosition;
    type Decision = (comp::ControllerInputs, Option<u64>, bool);

    fn evade(&self) -> Option<Self::Decision> {
        let Self { client, player, lead, boss, arena_center, target, purple, staff_active, .. } = *self;
        let direction = if let Some(threat) = purple.filter(|impact| impact.seconds <= 0.38) {
            Some(purple_escape_heading(client, player, threat, 2.4).unwrap_or_else(Vec2::zero))
        } else if purple.is_none() {
            target.and_then(|boss| observed_purple_windup(client, player, boss))
                .and_then(|forecast| purple_ground_escape(client, player, player, forecast, arena_center, Some(lead)))
                .map(|escape| escape.direction)
        } else {
            None
        };
        let direction = direction.or_else(|| {
            target.and_then(|target| {
                mindflayer_blink_escape(client, player, player, target, arena_center).map(|escape| escape.direction)
                    .or_else(|| mindflayer_beam_escape(client, player, player, target, arena_center, None)
                        .map(|(_, direction)| direction))
            }).or_else(|| mindflayer_husk_pack_escape(client, player, player, boss, arena_center, Some(lead), staff_active)
                .map(|escape| escape.direction))
        }).or_else(|| {
            target.and_then(|target| mindflayer_summon_spacing(client, player, player, target, boss, arena_center, Some(lead)))
                .map(|escape| escape.direction)
        }).or_else(|| {
            target.and_then(|target| mindflayer_chase_escape(client, player, player, target, boss, arena_center, Some(lead)))
                .map(|escape| escape.direction)
        })?;
        let inputs = comp::ControllerInputs { move_dir: direction, ..Default::default() };
        Some((inputs, None, staff_active))
    }

    fn position(&self) -> Self::Position {
        let Self { client, player, lead, boss, arena_center, target, staff_active, tick, .. } = *self;
        let teammate_distance = player.pos.xy().distance(boss.pos.xy());
        let vortex = mindflayer_vortex_clearance(client, boss.uid, player.uid);
        let lead_vortex = mindflayer_vortex_clearance(client, boss.uid, lead.uid);
        let lead_in_vortex = lead.pos.xy().distance_squared(boss.pos.xy()) <= lead_vortex.powi(2);
        let recovering = player.health <= 64.0;
        let ranged_recovery = (!staff_active && !recovering).then(|| {
            target.and_then(|target| mindflayer_ranged_recovery_orbit(
                client, player, player, target, boss, arena_center, Some(lead), TEAMMATE_BOW_RANGE,
            ))
        }).flatten();
        let double_vortex = ranged_recovery.is_none() && teammate_distance < vortex + 0.55 && lead_in_vortex;
        let standoff = teammate_distance >= vortex + 0.55 && lead_in_vortex
            && target.is_some_and(|boss| boss_aimed_at_lead(client, boss, player, lead));
        let arc = ranged_recovery.or_else(|| (!recovering && !double_vortex).then(|| {
            (!staff_active).then(|| mindflayer_ground_orbit(
                client, player, boss, arena_center, Some(lead), TEAMMATE_BOW_RANGE, None,
            )).flatten().or_else(|| mindflayer_far_arc_stride(
                client, player, boss, arena_center, Some(lead), -1.0, TEAMMATE_BOW_RANGE,
            ))
        }).flatten());
        let move_dir = arc.unwrap_or_else(|| {
            teammate_stride(client, player, boss, lead, arena_center, tick, recovering, double_vortex, standoff, vortex)
        });
        let inputs = comp::ControllerInputs { move_dir, ..Default::default() };
        let standoff_shot = player.health >= 48.0 && standoff
            && (!recovering || !stock_teammate_heal_safe(client, boss, &inputs));
        BossTeammatePosition { inputs, recovering, double_vortex, standoff_shot, outside_vortex: teammate_distance >= vortex }
    }

    fn hold_fire(&self) -> bool {
        self.boss.health <= BOSS_TEST_TEAMMATE_STOP_HP
    }

    fn support(&self, position: &Self::Position) -> Option<Self::Decision> {
        let Self { client, player, lead, boss, target, purple, focused_husk, staff_active, staff_available, .. } = *self;
        let BossTeammatePosition { inputs, recovering, double_vortex, standoff_shot, outside_vortex } = position;
        let staff_safe = staff_available && *outside_vortex
            && purple.is_none_or(|impact| impact.seconds > 0.60);
        let prearm = staff_safe && !double_vortex && player.grounded && player.health >= 48.0
            && target.is_some_and(|target| visible_husk_summon(client, player, target, boss, staff_active));
        if *double_vortex {
            return Some((inputs.clone(), None, prearm));
        }
        let husks = teammate_owned_husks(client, player, boss, focused_husk);
        let bow_recovery = *recovering && !standoff_shot;
        let hold_staff = staff_active && staff_safe && firebomb_recovery_window(client, player, boss)
            && close_firebomb_pack(&husks, player);
        let staff = (staff_safe && (!bow_recovery || staff_active && firebomb_recovery_window(client, player, boss)))
            .then(|| firebomb_aim(client, player, Some(lead), &husks, None, 2)).flatten();
        if let Some((shot, aim)) = staff {
            let inputs = comp::ControllerInputs { look_dir: aim, ..inputs.clone() };
            return Some((inputs, staff_active.then_some(shot.actor.uid), true));
        }
        if prearm || bow_recovery {
            return Some((inputs.clone(), None, prearm || hold_staff));
        }
        if staff_active {
            return Some((inputs.clone(), None, hold_staff));
        }
        let (shot, aim) = husks.into_iter().find_map(|husk| {
            teammate_clear_aim(client, player, lead, husk).map(|aim| (husk, aim))
        })?;
        let inputs = comp::ControllerInputs { look_dir: aim, ..inputs.clone() };
        Some((inputs, Some(shot.actor.uid), false))
    }

    fn engage(&self, position: &Self::Position) -> Option<Self::Decision> {
        let target = self.target?;
        let aim = teammate_clear_aim(self.client, self.player, self.lead, target)?;
        let inputs = comp::ControllerInputs { look_dir: aim, ..position.inputs.clone() };
        Some((inputs, Some(target.actor.uid), false))
    }

    fn move_only(&self, position: Self::Position) -> Self::Decision {
        (position.inputs, None, false)
    }
}

pub(crate) fn stock_teammate_roll_lane(
    client: &Client,
    actual: Actor,
    lead: Actor,
    boss: Actor,
    movement: Vec2<f32>,
) -> Option<Vec2<f32>> {
    let player = actor(client.state().ecs(), client.entity()).filter(|player| {
        player.uid == actual.uid && player.alive && player.grounded && actual.grounded
            && player.pos.distance_squared(actual.pos) <= 1.0
    })?;
    let body = BodyClearance::own(client)?;
    let terrain = client.state().terrain();
    let arena = TerrainChunkSize::center_wpos(overland::chunk(Vec2::from(BOSS_TEST_SITE))).as_::<f32>();
    let facing = client.current::<comp::Ori>()?.look_vec().xy().try_normalized()?;
    let impact = observed_purple_impact(client, player).filter(|impact| (0.10..=0.34).contains(&impact.seconds));
    let target = bow_target_by_uid(client, player, boss.uid, TEAMMATE_BOW_RANGE);
    if impact.is_none() && !target.is_some_and(|target| mindflayer_imminent_attack(client, player, target)) {
        return None;
    }
    let intended = impact.and_then(|impact| purple_escape_heading(client, player, impact, 7.0))
        .or_else(|| movement.try_normalized())?;
    if intended.dot(facing) < 0.5 || !can_dodge_mindflayer(client, player, intended) {
        return None;
    }
    let runway_safe = [intended, facing, (intended + facing).normalized()].into_iter().all(|heading| {
        let partner_offset = actual.pos.xy() - lead.pos.xy();
        let partner_velocity = lead.vel.xy() - heading * 14.0;
        [player, actual].into_iter().all(|actor| {
            let start = actor.pos + actor.vel.xy().with_z(0.0) * 0.10;
            let end = start + heading.with_z(0.0) * 7.0;
            let max_edge = mindflayer_arena_edge(actor.pos.xy(), arena).max(MINDFLAYER_RUNWAY_RADIUS);
            mindflayer_arena_edge(end.xy(), arena) <= max_edge
                && body.supported_walk(&terrain, actor.pos, start)
                && body.supported_walk(&terrain, start, end)
                && impact.is_none_or(|impact| end.distance_squared(impact.position)
                    > actor.pos.distance_squared(impact.position))
        }) && (!lead.alive || closest_relative_separation(partner_offset, partner_velocity, 0.5) + 0.1
            >= partner_offset.magnitude().min(7.0))
    });
    runway_safe.then_some(intended)
}

pub(crate) fn stock_teammate_heal_safe(client: &Client, boss: Actor, inputs: &comp::ControllerInputs) -> bool {
    use common::states::utils::StageSection;

    let Some(player) = actor(client.state().ecs(), client.entity()).filter(|player| player.alive && player.grounded) else {
        return false;
    };
    let Some(direction) = inputs.move_dir.try_normalized() else { return false; };
    let outward = player.pos.xy() - boss.pos.xy();
    let distance = outward.magnitude();
    if distance < 12.0 || outward.dot(direction) < 0.2 * distance
        || observed_purple_impact(client, player).is_some_and(|impact| impact.seconds <= 0.60)
    {
        return false;
    }
    let ecs = client.state().ecs();
    let states = ecs.read_storage::<comp::CharacterState>();
    let ids = ecs.read_resource::<common::uid::IdMaps>();
    let boss_state = std::num::NonZeroU64::new(boss.uid)
        .and_then(|uid| ids.uid_entity(Uid(uid))).and_then(|entity| states.get(entity));
    if matches!(boss_state, Some(comp::CharacterState::Blink(blink)) if blink.stage_section == StageSection::Buildup)
        || matches!(boss_state, Some(comp::CharacterState::BasicBeam(beam))
            if matches!(beam.stage_section, StageSection::Buildup | StageSection::Action)
                && distance <= beam.static_data.range + 5.0)
    {
        return false;
    }
    let terrain = client.state().terrain();
    let Some(body) = BodyClearance::own(client) else { return false; };
    let momentum = player.pos + player.vel.xy().with_z(0.0) * 0.12;
    let end = player.pos + direction.with_z(0.0) * 3.0;
    if !body.supported_walk(&terrain, player.pos, momentum) || !body.supported_walk(&terrain, momentum, end) {
        return false;
    }
    !(&ecs.read_storage::<comp::Alignment>(), &ecs.read_storage::<comp::Body>(),
        &ecs.read_storage::<comp::Pos>(), &ecs.read_storage::<comp::Health>()).join()
        .any(|(alignment, body, position, health)| {
            let along = (position.0 - player.pos).xy().dot(direction).clamp(0.0, 3.0);
            let closest = player.pos + direction.with_z(0.0) * along;
            !health.is_dead && owned_mindflayer_husk(alignment, body, boss.uid)
                && position.0.distance_squared(closest) <= 9.0_f32.powi(2)
        })
}

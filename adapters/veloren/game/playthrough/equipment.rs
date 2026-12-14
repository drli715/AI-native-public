use super::*;
use super::progression::{BodyClearance, dry_floor};
use common::{
    comp::{
        Inventory, InventoryUpdateEvent, Item,
        item::{ItemKind, ToolKind},
        slot::{EquipSlot, Slot},
    },
    mounting::VolumePos,
    terrain::{CoordinateConversions, SpriteKind, TerrainGrid, sprite::UnlockKind},
    vol::ReadVol,
};
use std::collections::HashSet;
use veloren_client::Event;

const STOCK_CHESTS: [SpriteKind; 2] = [SpriteKind::Chest, SpriteKind::DungeonChest5];
const STOCK_INTERACTION_RANGE: f32 = 4.0;
const REPAIR_DISCOVERY_RANGE: i32 = 22;
const TOWN_REPAIR_DISCOVERY_RANGE: i32 = 36;

#[derive(Clone, Copy, Debug, PartialEq)]
pub(super) struct BowProfile {
    pub(super) item_hash: u64,
    pub(super) power: f32,
    pub(super) speed: f32,
    pub(super) range: f32,
    pub(super) durability_multiplier: f32,
}

impl BowProfile {
    pub(super) fn is_upgrade_over(self, active: Self) -> bool {
        use crate::game_behaviors::EquipmentChoice;
        let improves = self.power > active.power && self.throughput() > active.throughput();
        EquipmentChoice::choose(false, self.item_hash == active.item_hash, improves) == EquipmentChoice::Upgrade
    }

    pub(super) fn from_item(item: &Item) -> Option<Self> {
        let kind = item.kind();
        let ItemKind::Tool(tool) = &*kind else {
            return None;
        };
        if tool.kind != ToolKind::Bow {
            return None;
        }
        let durability = item.stats_durability_multiplier();
        let stats = tool.stats(durability);
        [stats.power, stats.speed, stats.range, durability.0]
            .into_iter()
            .all(|stat| stat.is_finite() && stat > 0.0)
            .then_some(Self {
                item_hash: item.item_hash(),
                power: stats.power,
                speed: stats.speed,
                range: stats.range,
                durability_multiplier: durability.0,
            })
    }

    pub(super) fn throughput(self) -> f64 {
        f64::from(self.power) * f64::from(self.speed)
    }

    pub(super) fn record(self) -> Value {
        json!({"item_hash":self.item_hash,"power":self.power,"speed":self.speed,"range":self.range,
            "durability_multiplier":self.durability_multiplier})
    }
}

pub(super) fn equipped_bow(ecs: &specs::World, entity: specs::Entity) -> Option<BowProfile> {
    let inventories = ecs.read_storage::<Inventory>();
    BowProfile::from_item(
        inventories
            .get(entity)?
            .equipped(EquipSlot::ActiveMainhand)?,
    )
}

fn visible_stock_sprite(
    client: &Client,
    player: Actor,
    position: Vec3<i32>,
    allowed: &[SpriteKind],
) -> Option<SpriteKind> {
    stock_sprite_from(
        &client.state().terrain(),
        player.pos,
        position,
        allowed,
        STOCK_INTERACTION_RANGE,
    )
}

fn stock_sprite_from(
    terrain: &TerrainGrid,
    feet: Vec3<f32>,
    position: Vec3<i32>,
    allowed: &[SpriteKind],
    range: f32,
) -> Option<SpriteKind> {
    let eye = feet + Vec3::unit_z() * 1.45;
    let center = position.as_::<f32>() + Vec3::broadcast(0.5);
    let range_squared = range.powi(2);
    if feet.distance_squared(center) >= range_squared
        || eye.distance_squared(center) >= range_squared
    {
        return None;
    }
    let block = terrain.get(position).ok()?;
    let kind = block.get_sprite().filter(|kind| allowed.contains(kind))?;
    if STOCK_CHESTS.contains(&kind)
        && (!block.is_directly_collectible()
            || block.is_owned()
            || kind
                .unlock_condition(terrain.sprite_cfg_at(position))
                .is_some_and(|condition| !matches!(condition.as_ref(), UnlockKind::Free)))
    {
        return None;
    }
    // A clear ray hits the solid target sprite's own voxel first.
    let mut last = None;
    let (_, hit) = terrain
        .ray(eye, center)
        .for_each(|_, position| last = Some(position))
        .until(|block| block.is_solid())
        .cast();
    (matches!(hit, Ok(Some(block)) if block.get_sprite() == Some(kind)) && last == Some(position))
        .then_some(kind)
}

pub(super) fn nearby_unowned_chest(
    client: &Client,
    player: Actor,
    attempted: &HashSet<(i32, i32, i32)>,
) -> Option<Vec3<i32>> {
    nearby_stock_sprite(client, player, attempted, &STOCK_CHESTS)
}

pub(super) fn nearby_repair_bench(
    client: &Client,
    player: Actor,
    attempted: &HashSet<(i32, i32, i32)>,
) -> Option<Vec3<i32>> {
    nearby_stock_sprite(client, player, attempted, &[SpriteKind::RepairBench])
}

pub(super) fn visible_repair_bench(client: &Client, player: Actor, bench: Vec3<i32>) -> bool {
    stock_sprite_from(
        &client.state().terrain(), player.pos, bench, &[SpriteKind::RepairBench],
        TOWN_REPAIR_DISCOVERY_RANGE as f32,
    ).is_some()
}

pub(super) fn loaded_repair_bench(client: &Client, bench: Vec3<i32>) -> bool {
    let terrain = client.state().terrain();
    terrain.contains_key_real(bench.xy().wpos_to_cpos())
        && terrain.get(bench).is_ok_and(|block| block.get_sprite() == Some(SpriteKind::RepairBench))
}

pub(super) fn visible_unowned_chest(client: &Client, player: Actor, chest: Vec3<i32>) -> bool {
    stock_sprite_from(&client.state().terrain(), player.pos, chest, &STOCK_CHESTS, 16.0).is_some()
}

pub(super) fn chest_approach(
    client: &Client,
    player: Actor,
    attempted: &HashSet<(i32, i32, i32)>,
) -> Option<(Vec3<i32>, Vec3<f32>)> {
    stock_approach(client, player, attempted, &STOCK_CHESTS, 16, 12, false).2
}

/// Finds a native bench and a foothold from which the normal interaction is visible.
/// Town surveys may use already loaded terrain to decide which foothold to visit.
pub(super) fn repair_bench_approach(
    client: &Client,
    player: Actor,
    attempted: &HashSet<(i32, i32, i32)>,
    town_survey: bool,
) -> (bool, bool, Option<(Vec3<i32>, Vec3<f32>)>) {
    let range = if town_survey { TOWN_REPAIR_DISCOVERY_RANGE } else { REPAIR_DISCOVERY_RANGE };
    let vertical = if town_survey { 16 } else { range };
    stock_approach(client, player, attempted, &[SpriteKind::RepairBench], range, vertical, town_survey)
}

fn stock_approach(
    client: &Client,
    player: Actor,
    attempted: &HashSet<(i32, i32, i32)>,
    allowed: &[SpriteKind],
    range: i32,
    vertical: i32,
    use_loaded_hints: bool,
) -> (bool, bool, Option<(Vec3<i32>, Vec3<f32>)>) {
    let Some(body) = BodyClearance::own(client) else { return (false, false, None); };
    let terrain = client.state().terrain();
    let origin = player.pos.map(|coordinate| coordinate.floor() as i32);
    let mut best = None;
    let mut visible = false;
    let mut loaded = false;
    for x in -range..=range {
        for y in -range..=range {
            let column = origin.xy() + Vec2::new(x, y);
            if !terrain.contains_key_real(column.wpos_to_cpos()) {
                continue;
            }
            for z in -vertical..=vertical {
                let position = column.with_z(origin.z + z);
                let center = position.as_::<f32>() + Vec3::broadcast(0.5);
                let distance = player.pos.distance_squared(center);
                if distance >= (range as f32).powi(2)
                    || !terrain.get(position).is_ok_and(|block| {
                        block.get_sprite().is_some_and(|sprite| allowed.contains(&sprite))
                    })
                {
                    continue;
                }
                loaded = true;
                let visible_from_here = stock_sprite_from(
                    &terrain, player.pos, position, allowed, range as f32,
                ).is_some();
                visible |= visible_from_here;
                if (visible_from_here || use_loaded_hints)
                    && best.is_none_or(|(nearest, _, _)| nearest > distance)
                    && !attempted.contains(&(position.x, position.y, position.z))
                    && let Some(foot) = stock_foothold(&terrain, player.pos, position, allowed, body)
                {
                    best = Some((distance, position, foot));
                }
            }
        }
    }
    (visible, loaded, best.map(|(_, bench, foot)| (bench, foot)))
}

fn stock_foothold(
    terrain: &TerrainGrid,
    player_position: Vec3<f32>,
    fixture: Vec3<i32>,
    allowed: &[SpriteKind],
    body: BodyClearance,
) -> Option<Vec3<f32>> {
    let mut best = None;
    // All possible centered feet and eye positions in the strict four-metre range.
    for x in -3..=3 {
        for y in -3..=3 {
            for z in -3..=3 {
                let foot = fixture + Vec3::new(x, y, z);
                let point = foot.as_::<f32>() + Vec3::new(0.5, 0.5, 0.0);
                let distance = point.distance_squared(player_position);
                if best.is_some_and(|(nearest, _)| nearest <= distance)
                    || !dry_floor(terrain, foot)
                    || stock_sprite_from(
                        terrain,
                        point,
                        fixture,
                        allowed,
                        STOCK_INTERACTION_RANGE,
                    )
                    .is_none()
                    || !body.clear(terrain, point.xy(), foot.z, foot.z)
                {
                    continue;
                }
                best = Some((distance, point));
            }
        }
    }
    best.map(|(_, point)| point)
}

fn nearby_stock_sprite(
    client: &Client,
    player: Actor,
    attempted: &HashSet<(i32, i32, i32)>,
    allowed: &[SpriteKind],
) -> Option<Vec3<i32>> {
    let terrain = client.state().terrain();
    let origin = player.pos.map(|position| position.floor() as i32);
    let mut best = None;
    for x in -4..=4 {
        for y in -4..=4 {
            for z in -4..=4 {
                let position = origin + Vec3::new(x, y, z);
                let distance = player
                    .pos
                    .distance_squared(position.as_::<f32>() + Vec3::broadcast(0.5));
                if best.is_none_or(|(last_distance, _)| distance < last_distance)
                    && !attempted.contains(&(position.x, position.y, position.z))
                    && stock_sprite_from(
                        &terrain,
                        player.pos,
                        position,
                        allowed,
                        STOCK_INTERACTION_RANGE,
                    )
                    .is_some()
                {
                    best = Some((distance, position));
                }
            }
        }
    }
    best.map(|(_, position)| position)
}

fn quiet_player(game: &NativeGame, player: Actor, before: Authority) -> Option<Actor> {
    let actual = before
        .player
        .filter(|actor| actor.uid == player.uid && actor.alive && actor.grounded)?;
    (player.alive
        && player.grounded
        && !player.attacking
        && !actual.attacking
        && player.health.min(actual.health) >= 55.0
        && !game.client.is_trading()
        && game
            .recent_threat
            .is_none_or(|threat| before.tick.saturating_sub(threat.tick) > 60))
    .then_some(actual)
}

fn interrupted(events: &[Event], sample: Authority, before: Actor) -> bool {
    sample.player.is_none_or(|actor| actor.uid != before.uid || !actor.alive || actor.health < before.health)
        || events.iter().any(|event| matches!(event,
            Event::Outcome(Outcome::HealthChange { info, .. }) if info.target.0.get() == before.uid && info.amount < 0.0))
}

/// Native container interaction plus a stock inventory receipt and synced block change.
pub(super) fn collect_chest(
    game: &mut NativeGame,
    player: Actor,
    chest: Vec3<i32>,
    ticks: u64,
    trace: &mut Trace,
) -> Result<(u64, bool)> {
    let limit = ticks.min(120);
    let before = game.authority()?;
    let Some(actual) = quiet_player(game, player, before) else {
        return Ok((0, false));
    };
    if limit < 105 {
        return Ok((0, false));
    }
    let Some(kind) = visible_stock_sprite(&game.client, player, chest, &STOCK_CHESTS) else {
        return Ok((0, false));
    };
    trace.add(
        json!({"type":"native_chest_requested","server_tick":before.tick,"uid":player.uid,
        "position":[chest.x,chest.y,chest.z],"sprite":format!("{kind:?}")}),
    )?;
    game.client.collect_block(chest);
    let mut collected = false;
    let mut used = 0;
    let mut reason = "timeout";
    for elapsed in 1..limit {
        used = elapsed;
        let events = game.tick(comp::ControllerInputs::default())?;
        let sample = game.authority()?;
        if interrupted(&events, sample, actual) {
            reason = "player_took_damage_or_became_unavailable";
            break;
        }
        let updates = events
            .iter()
            .filter_map(|event| match event {
                Event::InventoryUpdated(updates) => Some(updates),
                _ => None,
            })
            .flatten();
        let mut failed = false;
        for event in updates {
            match event {
                InventoryUpdateEvent::Collected(_) => collected = true,
                InventoryUpdateEvent::BlockCollectFailed { pos, .. } if *pos == chest => {
                    failed = true
                }
                _ => {}
            }
        }
        let removed = game
            .client
            .state()
            .terrain()
            .get(chest)
            .is_ok_and(|block| block.get_sprite() != Some(kind));
        if sample.tick > before.tick && collected && removed {
            trace.add(
                json!({"type":"native_chest_confirmed","server_tick":sample.tick,"uid":player.uid,
                "position":[chest.x,chest.y,chest.z],"sprite":format!("{kind:?}"),"stock_inventory_receipt":true}),
            )?;
            return Ok((used, true));
        }
        if failed {
            reason = "native_collection_rejected";
            break;
        }
    }
    // A normal jump cancels the native sprite interaction if it is still active.
    if game
        .player()
        .is_some_and(|actor| actor.alive && actor.grounded)
        && matches!(
            game.client.current::<comp::CharacterState>(),
            Some(comp::CharacterState::Interact(_))
        )
    {
        game.client
            .handle_input(comp::InputKind::Jump, true, None, None);
        let cancellation = game.tick(comp::ControllerInputs::default());
        game.client
            .handle_input(comp::InputKind::Jump, false, None, None);
        cancellation?;
        used += 1;
    }
    trace.add(
        json!({"type":"native_chest_stopped","server_tick":game.authority()?.tick,"uid":player.uid,
        "position":[chest.x,chest.y,chest.z],"reason":reason}),
    )?;
    Ok((used, false))
}

/// Equip a better already-owned bow and wait for matching client and server mainhand profiles.
pub(super) fn equip_stronger_bow(
    game: &mut NativeGame,
    player: Actor,
    ticks: u64,
    trace: &mut Trace,
) -> Result<(u64, bool)> {
    let limit = ticks.min(30);
    let before = game.authority()?;
    let Some(actual) = quiet_player(game, player, before) else {
        return Ok((0, false));
    };
    let Some(active) = before.bow else {
        return Ok((0, false));
    };
    let selected = {
        let entity = game.client.entity();
        let inventory = game.client.inventories();
        let Some(bag) = inventory.get(entity) else {
            return Ok((0, false));
        };
        if limit < 8
            || bag
                .equipped(EquipSlot::ActiveMainhand)
                .and_then(BowProfile::from_item)
                != Some(active)
        {
            return Ok((0, false));
        }
        bag.slots_with_id()
            .filter_map(|(slot, item)| Some((slot, BowProfile::from_item(item.as_ref()?)?)))
            .filter(|(_, bow)| bow.is_upgrade_over(active))
            .max_by(|(_, a), (_, b)| a.throughput().total_cmp(&b.throughput()))
    };
    let Some((slot, upgrade)) = selected else {
        return Ok((0, false));
    };
    trace.add(
        json!({"type":"native_bow_equip_requested","server_tick":before.tick,"uid":player.uid,
        "before":active.record(),"candidate":upgrade.record()}),
    )?;
    game.client.swap_slots(
        Slot::Inventory(slot),
        Slot::Equip(EquipSlot::ActiveMainhand),
    );
    for used in 1..=limit {
        let events = game.tick(comp::ControllerInputs::default())?;
        let sample = game.authority()?;
        if interrupted(&events, sample, actual) {
            trace.add(
                json!({"type":"native_bow_equip_stopped","server_tick":sample.tick,"uid":player.uid,
                "reason":"player_took_damage_or_became_unavailable"}),
            )?;
            return Ok((used, false));
        }
        if sample.tick > before.tick
            && sample.bow == Some(upgrade)
            && equipped_bow(game.client.state().ecs(), game.client.entity()) == Some(upgrade)
        {
            trace.add(json!({"type":"native_bow_equip_confirmed","server_tick":sample.tick,"uid":player.uid,
                "before":active.record(),"after":upgrade.record()}))?;
            return Ok((used, true));
        }
    }
    trace.add(json!({"type":"native_bow_equip_stopped","server_tick":game.authority()?.tick,"uid":player.uid,
        "reason":"timeout"}))?;
    Ok((limit, false))
}

/// Use a stock station to restore the equipped bow and verify its native stats.
pub(super) fn repair_worn_bow(
    game: &mut NativeGame,
    player: Actor,
    bench: Vec3<i32>,
    ticks: u64,
    trace: &mut Trace,
) -> Result<(u64, bool)> {
    let limit = ticks.min(30);
    let before = game.authority()?;
    let Some(actual) = quiet_player(game, player, before) else {
        return Ok((0, false));
    };
    let Some(active) = before.bow.filter(|bow| bow.durability_multiplier < 1.0) else {
        return Ok((0, false));
    };
    if limit < 8
        || equipped_bow(game.client.state().ecs(), game.client.entity()) != Some(active)
        || visible_stock_sprite(&game.client, player, bench, &[SpriteKind::RepairBench]).is_none()
    {
        return Ok((0, false));
    }
    let position = [bench.x, bench.y, bench.z];
    if !game.client.repair_item(
        Slot::Equip(EquipSlot::ActiveMainhand),
        VolumePos::terrain(bench),
    ) {
        return Ok((0, false));
    }
    trace.add(
        json!({"type":"native_bow_repair_requested","server_tick":before.tick,"uid":player.uid,
        "position":position,"before":active.record()}),
    )?;
    let mut exit_tick = before.tick;
    let mut reason = "timeout";
    let mut used = 0;
    for elapsed in 1..=limit {
        used = elapsed;
        let events = game.tick(comp::ControllerInputs::default())?;
        let sample = game.authority()?;
        exit_tick = sample.tick;
        if interrupted(&events, sample, actual) {
            reason = "player_took_damage_or_became_unavailable";
            break;
        }
        if sample.tick > before.tick
            && let Some(repaired) = sample.bow.filter(|bow| {
                bow.item_hash == active.item_hash
                    && bow.durability_multiplier == 1.0
                    && bow.power > active.power
                    && bow.speed >= active.speed
                    && bow.range >= active.range
            })
            && equipped_bow(game.client.state().ecs(), game.client.entity()) == Some(repaired)
        {
            trace.add(json!({"type":"native_bow_repair_confirmed","server_tick":sample.tick,"uid":player.uid,
                "position":position,"before":active.record(),"after":repaired.record()}))?;
            return Ok((used, true));
        }
    }
    trace.add(
        json!({"type":"native_bow_repair_stopped","server_tick":exit_tick,"uid":player.uid,
        "position":position,"reason":reason}),
    )?;
    Ok((used, false))
}

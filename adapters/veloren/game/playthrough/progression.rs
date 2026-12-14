use super::*;
use crate::game_behaviors::{ActivityBudget, InteractionReadiness, RecipePreparation, RecoveryMode, SustainedUse, WaypointPursuit};
use common::{
    comp::misc::Object,
    map::MarkerKind,
    outcome::Outcome,
    path::{Chaser, TraversalConfig},
    resources::Time,
    terrain::{CoordinateConversions, SiteKindMeta, SpriteKind, TerrainChunkSize, TerrainGrid, site::DungeonKindMeta},
    vol::ReadVol,
};
use veloren_native_agent::route_recovery::{RouteConfig, RouteDecision, RouteRecovery, TAG};

#[path = "boss_teammate.rs"]
mod boss_teammate;
pub(super) use boss_teammate::{
    stock_firebomb_windup_aim, stock_teammate_decision, stock_teammate_heal_safe,
    stock_teammate_roll_lane,
};

const MINOR_POTION: &str = "common.items.consumable.potion_minor";
const TOWN_RESTOCK_TICKS: u64 = 6000;
const CULTIST_STARTER_BOW_POWER: f32 = 0.6;

pub(super) const SUPPLIES: [(SpriteKind, &str); 10] = [
    (SpriteKind::Apple, "common.items.food.apple"),
    (SpriteKind::Mushroom, "common.items.food.mushroom"),
    (SpriteKind::Wood, "common.items.log.wood"),
    (SpriteKind::Lettuce, "common.items.food.lettuce"),
    (SpriteKind::Coconut, "common.items.food.coconut"),
    (SpriteKind::Twigs, "common.items.crafting_ing.twigs"),
    (SpriteKind::Stones, "common.items.crafting_ing.stones"),
    (SpriteKind::Beehive, "common.items.crafting_ing.honey"),
    (
        SpriteKind::VialEmpty,
        "common.items.crafting_ing.empty_vial",
    ),
    (SpriteKind::PotionMinor, MINOR_POTION),
];

fn minor_potion_index() -> usize {
    SUPPLIES
        .iter()
        .position(|(kind, _)| *kind == SpriteKind::PotionMinor)
        .expect("stock supplies include the Minor Potion")
}

fn nearby_town(client: &Client, position: Vec2<f32>, range: f32) -> Option<Vec2<f32>> {
    client
        .sites()
        .values()
        .filter(|site| site.marker.kind == MarkerKind::Town)
        .map(|site| site.marker.wpos)
        .filter(|town| town.distance_squared(position) <= range.powi(2))
        .min_by(|a, b| {
            a.distance_squared(position)
                .total_cmp(&b.distance_squared(position))
        })
}

struct BowPreparation {
    town: Vec2<f32>,
    require_potion: bool,
    travel_ticks: u64,
    best_distance: f32,
    improved_at: u64,
    arrived_at: Option<u64>,
    visited: std::collections::HashSet<Vec2<i32>>,
    scout_index: usize,
    scout_target: Option<(Vec3<f32>, u64)>,
    scouted_waypoints: std::collections::HashSet<u64>,
}

impl BowPreparation {
    const TRAVEL_TICKS: u64 = 90_000;
    const SCOUT_TICKS: u64 = 22_500;
    const SCOUT_RADII: [f32; 3] = [24.0, 48.0, 76.0];
    const SCOUT_HEADINGS: [(f32, f32); 8] = [
        (1.0, 0.0), (1.0, 1.0), (0.0, 1.0), (-1.0, 1.0),
        (-1.0, 0.0), (-1.0, -1.0), (0.0, -1.0), (1.0, -1.0),
    ];

    fn update(&mut self, actual: Actor, elapsed: u64, sample: Authority, trace: &mut Trace) -> Result<Option<&'static str>> {
        let achieved = sample.bow.is_some_and(|bow| bow.power >= 0.45)
            && (!self.require_potion || sample.supplies[minor_potion_index()] > 0);
        if !achieved {
            let distance = actual.pos.xy().distance(self.town);
            if self.best_distance - distance >= 12.0 {
                self.best_distance = distance;
                self.improved_at = elapsed;
            }
            if actual.grounded && self.visited.insert(overland::chunk(actual.pos.xy())) {
                self.improved_at = elapsed;
            }
            if actual.grounded && distance <= 66.0 && self.arrived_at.is_none() {
                self.arrived_at = Some(elapsed);
                trace.add(json!({"type":"native_bow_preparation_town_reached","server_tick":sample.tick,
                    "town":[self.town.x,self.town.y],"position":xyz(actual.pos),"distance":distance}))?;
            }
        }
        let scouting = self.arrived_at.is_some();
        let exhausted = scouting && self.scout_target.is_none()
            && self.scout_index > Self::SCOUT_RADII.len() * Self::SCOUT_HEADINGS.len();
        let time_limit = self.arrived_at.map_or(elapsed >= self.travel_ticks, |at| elapsed.saturating_sub(at) >= Self::SCOUT_TICKS);
        let idle_limit = !scouting && elapsed.saturating_sub(self.improved_at) >= 18_000;
        Ok(match ActivityBudget::choose(achieved, exhausted, time_limit, idle_limit) {
            ActivityBudget::Complete => Some(if self.require_potion { "native_town_supplies_confirmed" } else { "authoritative_bow_improved" }),
            ActivityBudget::Exhausted => Some("town_search_exhausted"),
            ActivityBudget::TimedOut if scouting => Some("town_search_exhausted"),
            ActivityBudget::TimedOut => Some("travel_budget_exhausted"),
            ActivityBudget::Stalled => Some("no_native_town_progress"),
            ActivityBudget::KeepWorking => None,
        })
    }

    fn scout(&mut self, client: &Client, actual: Actor, elapsed: u64, sample: Authority,
        attempted_trades: &std::collections::HashSet<u64>, trace: &mut Trace)
        -> Result<Option<Vec3<f32>>>
    {
        if self.arrived_at.is_none() {
            return Ok(None);
        }
        if let Some((point, started)) = self.scout_target {
            let reached = actual.grounded && actual.pos.distance_squared(point) <= 9.0;
            if WaypointPursuit::choose(reached, true, elapsed.saturating_sub(started) >= 900) == WaypointPursuit::Pursue {
                return Ok(Some(point));
            }
            self.scout_target = None;
        }
        if self.require_potion && sample.supplies[minor_potion_index()] == 0 && attempted_trades.len() < 3
            && let Some((merchant, position)) = trade::potion_merchant(client, actual, attempted_trades, 28.0)
            && let Some(point) = [Vec2::unit_x(), -Vec2::unit_x(), Vec2::unit_y(), -Vec2::unit_y()]
                .into_iter().filter_map(|direction| foothold(client, position.z, position.xy() + direction * 2.4))
                .filter(|point| point.distance_squared(position) < trade::RANGE.powi(2))
                .min_by(|left, right| actual.pos.distance_squared(*left).total_cmp(&actual.pos.distance_squared(*right)))
        {
            self.scout_target = Some((point, elapsed));
            trace.add(json!({"type":"native_potion_merchant_approach","server_tick":sample.tick,
                "merchant_uid":merchant.0.get(),"merchant_position":xyz(position),"point":xyz(point)}))?;
            return Ok(Some(point));
        }
        let terrain = client.state().terrain();
        if self.scouted_waypoints.len() < 12
            && let Some((uid, waypoint)) = visible_campfire(
                client, actual, &self.scouted_waypoints, 125.0, |position| {
                    terrain.get_key_real(overland::chunk(position.xy())).is_some_and(|chunk| {
                        matches!(chunk.meta().site(), Some(SiteKindMeta::Settlement(_)))
                    })
                },
            )
        {
            self.scouted_waypoints.insert(uid);
            let progress = CheckpointProgress { waypoint: None, goal: self.town };
            if let Some(point) = campfire_foothold(client, actual, waypoint, progress)
                && actual.pos.distance_squared(point) > 9.0
            {
                self.scout_target = Some((point, elapsed));
                trace.add(json!({"type":"native_bow_preparation_waypoint_scout","server_tick":sample.tick,
                    "waypoint_uid":uid,"waypoint_position":xyz(waypoint),
                    "point":xyz(point),"position":xyz(actual.pos)}))?;
                return Ok(Some(point));
            }
        }
        while self.scout_index <= Self::SCOUT_RADII.len() * Self::SCOUT_HEADINGS.len() {
            let index = self.scout_index;
            self.scout_index += 1;
            let offset = if let Some(ring_index) = index.checked_sub(1) {
                let (east, north) = Self::SCOUT_HEADINGS[ring_index % Self::SCOUT_HEADINGS.len()];
                Vec2::new(east, north) * Self::SCOUT_RADII[ring_index / Self::SCOUT_HEADINGS.len()]
            } else {
                Vec2::zero()
            };
            if let Some(point) = foothold(client, actual.pos.z, self.town + offset)
                && actual.pos.distance_squared(point) > 9.0
            {
                self.scout_target = Some((point, elapsed));
                trace.add(json!({"type":"native_bow_preparation_scout","server_tick":sample.tick,
                    "index":index,"point":xyz(point),"position":xyz(actual.pos),
                    "client_site":format!("{:?}",client.current_site()),
                    "server_site":sample.site.map(|site|format!("{site:?}"))}))?;
                return Ok(Some(point));
            }
        }
        Ok(None)
    }
}

fn is_healing_supply(kind: SpriteKind) -> bool {
    matches!(
        kind,
        SpriteKind::PotionMinor
            | SpriteKind::Apple
            | SpriteKind::Lettuce
            | SpriteKind::Mushroom
            | SpriteKind::Coconut
    )
}

#[derive(Clone, Copy)]
struct WantedSupplies {
    potion: bool,
    apples: bool,
    healing: bool,
    materials: bool,
}

impl WantedSupplies {
    fn wants(self, kind: SpriteKind) -> bool {
        if kind == SpriteKind::VialEmpty {
            false
        } else if kind == SpriteKind::PotionMinor {
            self.potion
        } else if kind == SpriteKind::Apple {
            self.apples || self.healing
        } else if is_healing_supply(kind) {
            self.healing
        } else {
            self.materials
        }
    }
}

#[derive(Clone, Copy)]
struct PotionStock {
    potions: u32,
    apples: u32,
    honey: u32,
    vials: u32,
}

impl PotionStock {
    fn read(counts: [u32; SUPPLIES.len()]) -> Self {
        let count = |kind| {
            SUPPLIES
                .iter()
                .position(|(current, _)| *current == kind)
                .map_or(0, |index| counts[index])
        };
        Self {
            potions: count(SpriteKind::PotionMinor),
            apples: count(SpriteKind::Apple),
            honey: count(SpriteKind::Beehive),
            vials: count(SpriteKind::VialEmpty),
        }
    }

    fn preparing(self) -> bool {
        matches!(self.plan(), RecipePreparation::GatherIngredients | RecipePreparation::Craft)
    }

    fn recipe_inputs(self) -> bool {
        self.plan() == RecipePreparation::Craft
    }

    fn plan(self) -> RecipePreparation {
        RecipePreparation::choose(self.potions > 0, self.honey >= 1 && self.vials >= 1, self.apples >= 4)
    }

    fn evidence(self) -> Value {
        json!({"minor_potions":self.potions,"apples":self.apples,"honey":self.honey,"empty_vials":self.vials})
    }
}

fn visible_stock_voxel(
    terrain: &common::terrain::TerrainGrid,
    eyes: Vec3<f32>,
    target: Vec3<i32>,
) -> bool {
    let center = target.as_::<f32>() + Vec3::broadcast(0.5);
    let mut last_voxel = None;
    let (_, obstruction) = terrain
        .ray(eyes, center)
        .for_each(|_, voxel| last_voxel = Some(voxel))
        .until(|block| block.is_solid())
        .cast();
    match obstruction {
        Ok(None) => true,
        Ok(Some(_)) => last_voxel == Some(target),
        Err(_) => false,
    }
}

pub(super) fn supply_counts(ecs: &specs::World, entity: specs::Entity) -> [u32; SUPPLIES.len()] {
    let inventory = ecs.read_storage::<comp::Inventory>();
    let mut counts = [0; SUPPLIES.len()];
    if let Some(inventory) = inventory.get(entity) {
        for item in inventory.slots().flatten() {
            if let Some(index) = SUPPLIES
                .iter()
                .position(|(_, id)| item.item_definition_id().itemdef_id() == Some(*id))
            {
                counts[index] += item.amount();
            }
        }
    }
    counts
}

fn nearby_supply(
    client: &Client,
    player: Actor,
    attempted: &std::collections::HashSet<(i32, i32, i32)>,
    radius: i32,
    wanted: WantedSupplies,
) -> Option<(Vec3<i32>, usize)> {
    let terrain = client.state().terrain();
    let origin = player.pos.map(|coordinate| coordinate.floor() as i32);
    let eyes = player.pos + Vec3::unit_z() * 1.45;
    let mut closest = None;
    let outer_range = (radius as f32).powi(2);
    let mut best = (u8::MAX, outer_range);
    for x in -radius..=radius {
        for y in -radius..=radius {
            for z in -2..=4 {
                let position = origin + Vec3::new(x, y, z);
                if attempted.contains(&(position.x, position.y, position.z)) {
                    continue;
                }
                let center = position.as_::<f32>() + Vec3::broadcast(0.5);
                let distance = eyes.distance_squared(center);
                if distance >= outer_range {
                    continue;
                }
                let Ok(block) = terrain.get(position) else {
                    continue;
                };
                let Some(kind) = block
                    .get_sprite()
                    .filter(|_| block.is_directly_collectible())
                else {
                    continue;
                };
                let Some(index) = SUPPLIES.iter().position(|(sprite, _)| *sprite == kind) else {
                    continue;
                };
                let priority = if kind == SpriteKind::PotionMinor {
                    0
                } else if kind == SpriteKind::Apple && wanted.apples {
                    1
                } else if is_healing_supply(kind) {
                    2
                } else {
                    3
                };
                let score = (priority, distance);
                if !wanted.wants(kind) || score >= best {
                    continue;
                }
                // Several stock foods and materials are solid sprites. The
                // visible target itself is a valid first hit, unlike a wall.
                if !visible_stock_voxel(&terrain, eyes, position) {
                    continue;
                }
                closest = Some((position, index));
                best = score;
            }
        }
    }
    closest
}

#[derive(Default)]
struct SupplySearch {
    target: Option<(Vec3<i32>, usize, u64)>,
    next_scan: u64,
    scout: Option<(Vec3<f32>, u64)>,
    next_scout: usize,
}

impl SupplySearch {
    fn seek(
        &mut self,
        game: &NativeGame,
        player: Actor,
        home: Vec3<f32>,
        sample: Authority,
        attempts: &mut std::collections::HashSet<(i32, i32, i32)>,
        wanted: WantedSupplies,
        trace: &mut Trace,
    ) -> Result<Option<Vec3<f32>>> {
        if let Some((position, _, deadline)) = self.target
            && sample.tick >= deadline
        {
            self.reject(attempts);
            trace.add(
                json!({"type":"native_supply_approach_expired","server_tick":sample.tick,
                "position":[position.x,position.y,position.z]}),
            )?;
        }
        if self.target.is_none() && sample.tick >= self.next_scan {
            self.next_scan = sample.tick + 45;
            if let Some((position, item)) =
                nearby_supply(&game.client, player, attempts, 24, wanted)
            {
                self.target = Some((position, item, sample.tick + 180));
                self.scout = None;
                trace.add(
                    json!({"type":"native_supply_target_seen","server_tick":sample.tick,
                    "position":[position.x,position.y,position.z],"definition":SUPPLIES[item].1}),
                )?;
            }
        }
        if let Some((position, _, _)) = self.target {
            let center = position.as_::<f32>() + Vec3::broadcast(0.5);
            return Ok(Some(
                center.with_z(center.z.clamp(player.pos.z - 3.0, player.pos.z + 3.0)),
            ));
        }
        if player.pos.xy().distance_squared(home.xy()) > 52.0_f32.powi(2) {
            self.scout = None;
            return Ok(None);
        }
        if let Some((position, deadline)) = self.scout {
            if sample.tick < deadline && player.pos.distance_squared(position) > 6.25 {
                return Ok(Some(position));
            }
            self.scout = None;
        }
        // Inspect ordinary viewpoints around the original settlement before
        // committing to the long walk. Every candidate uses client terrain.
        const STARTER_WALKS: [(f32, f32); 6] = [
            (-12.0, -12.0),
            (14.0, -10.0),
            (23.0, 8.0),
            (-14.0, 18.0),
            (0.0, 29.0),
            (-26.0, 0.0),
        ];
        while let Some(&(east, north)) = STARTER_WALKS.get(self.next_scout) {
            self.next_scout += 1;
            let target = home.xy() + Vec2::new(east, north);
            if let Some(position) = foothold(&game.client, player.pos.z, target) {
                self.scout = Some((position, sample.tick + 240));
                trace.add(
                    json!({"type":"native_supply_scout_waypoint","server_tick":sample.tick,
                    "position":xyz(position),"waypoint":self.next_scout}),
                )?;
                return Ok(Some(position));
            }
        }
        Ok(None)
    }

    fn reject(&mut self, attempts: &mut std::collections::HashSet<(i32, i32, i32)>) {
        if let Some((position, _, _)) = self.target.take() {
            attempts.insert((position.x, position.y, position.z));
        }
        self.scout = None;
    }
}

fn foothold(client: &Client, player_height: f32, near: Vec2<f32>) -> Option<Vec3<f32>> {
    let column = near.map(|value| value.floor() as i32);
    let reference = client
        .world_data()
        .alt_at(column.wpos_to_cpos())
        .unwrap_or(player_height)
        .clamp(player_height - 18.0, player_height + 18.0) as i32;
    let terrain = client.state().terrain();
    let height = ((reference - 16)..=(reference + 16))
        .filter(|&height| {
            terrain
                .get(column.with_z(height - 1))
                .is_ok_and(|block| block.is_solid())
                && (0..2).all(|offset| {
                    terrain
                        .get(column.with_z(height + offset))
                        .is_ok_and(|block| !block.is_solid() && !block.is_liquid())
                })
        })
        .min_by_key(|height| (height.abs_diff(reference), *height))?;
    Some((column.as_::<f32>() + Vec2::broadcast(0.5)).with_z(height as f32))
}

#[derive(Default)]
struct ConnectedSearch {
    target: Option<Vec3<f32>>,
    first_step: Option<Vec3<f32>>,
    path: std::collections::VecDeque<Vec3<f32>>,
    seeds: usize,
    visited: usize,
}

#[derive(Clone, Copy)]
enum FootholdSearch<'a> {
    Lane { uphill: bool },
    Ascent(Vec3<f32>, &'a [Vec3<f32>]),
    CultistViewpoint(Vec3<f32>, &'a [Vec3<f32>]),
    DungeonFloor {
        explored: &'a std::collections::HashSet<(i32, i32, i32)>,
        shaft_limit: Option<(Vec2<f32>, f32)>,
    },
    PlateauDetour(&'a std::collections::HashSet<Vec3<i32>>),
}

fn connected_overland_foothold(
    client: &Client,
    player: Actor,
    lane: Vec2<f32>,
    horizon: f32,
    search: FootholdSearch<'_>,
) -> ConnectedSearch {
    const RADIUS: i32 = 15;
    const MAX_NODES: usize = 760;
    let terrain = client.state().terrain();
    let clear = |pos| {
        terrain
            .get(pos)
            .is_ok_and(|block| !block.is_solid() && !block.is_liquid())
    };
    let surface = |pos: Vec3<i32>| -> Option<f32> {
        for depth in 1..=common::terrain::Block::MAX_HEIGHT.ceil() as i32 {
            let block = terrain.get(pos - Vec3::unit_z() * depth).ok()?;
            if block.is_liquid() {
                return None;
            }
            if !block.is_solid() {
                continue;
            }
            if block.is_filled() {
                return (depth == 1).then_some(pos.z as f32);
            }
            return block
                .get_sprite()
                .and_then(|sprite| sprite.solid_height())
                .filter(|height| ((depth - 1) as f32) < *height && *height <= depth as f32)
                .map(|height| (pos.z - depth) as f32 + height);
        }
        None
    };
    let track_path = matches!(search, FootholdSearch::Ascent(..) | FootholdSearch::DungeonFloor { shaft_limit: Some(_), .. });
    let path_body = track_path.then(|| BodyClearance::own(client)).flatten();
    let path_position = |pos: Vec3<i32>| {
        let offsets = [0.5, 0.35, 0.65];
        offsets.into_iter().flat_map(|x| offsets.into_iter().map(move |y| (x, y)))
            .map(|(x, y)| pos.as_::<f32>() + Vec3::new(x, y, 0.0))
            .find(|point| path_body.is_none_or(|body| body.clear(&terrain, point.xy(), pos.z, pos.z)))
    };
    let supports = |pos: Vec3<i32>| {
        surface(pos).is_some() && clear(pos) && clear(pos + Vec3::unit_z())
            && (!track_path || path_position(pos).is_some())
    };
    let allowed_floor = |pos: Vec3<i32>| match search {
        FootholdSearch::Lane { uphill: true } => pos.z as f32 >= player.pos.z - 6.0,
        FootholdSearch::CultistViewpoint(..) => {
            pos.z as f32 >= player.pos.z - 2.0
                && terrain.get_key_real(pos.xy().wpos_to_cpos()).is_some_and(|chunk| {
                    chunk.meta().site() == Some(SiteKindMeta::Dungeon(DungeonKindMeta::Cultist))
                })
        }
        FootholdSearch::DungeonFloor { shaft_limit, .. } => {
            (pos.z as f32 - player.pos.z).abs() <= 2.0
                && shaft_limit.is_none_or(|(center, radius)| {
                    (pos.xy().as_::<f32>() + Vec2::broadcast(0.5)).distance_squared(center) >= radius.powi(2)
                })
                && terrain.get_key_real(pos.xy().wpos_to_cpos()).is_some_and(|chunk| {
                    chunk.meta().site() == Some(SiteKindMeta::Dungeon(DungeonKindMeta::Cultist))
                })
        }
        FootholdSearch::PlateauDetour(_) => pos.z as f32 >= player.pos.z - 3.0,
        _ => true,
    };
    let foot = player.pos.map(|value| value.floor() as i32);
    let desired = player.pos.xy() + lane * horizon.min(RADIUS as f32);
    let initial = player.pos.xy().distance(desired);
    let mut frontier = std::collections::VecDeque::new();
    let mut visited = std::collections::HashSet::new();
    let mut parents = std::collections::HashMap::new();
    if player.grounded
        && let Some(body) = client.current::<comp::Body>()
    {
        let scale = client.current::<comp::Scale>().map_or(1.0, |scale| scale.0);
        let radius = body.max_radius() * scale;
        if radius.is_finite() && radius > 0.0 && radius <= 4.0 {
            let center = player.pos.xy();
            let minimum = (center - Vec2::broadcast(radius)).map(|value| value.floor() as i32);
            let maximum = (center + Vec2::broadcast(radius)).map(|value| value.floor() as i32);
            for x in minimum.x..=maximum.x {
                for y in minimum.y..=maximum.y {
                    let cell = Vec2::new(x as f32, y as f32);
                    let nearest =
                        center.map2(cell, |center, lower| center.clamp(lower, lower + 1.0));
                    if nearest.distance_squared(center) > radius.powi(2) {
                        continue;
                    }
                    for dz in [0, 1, -1] {
                        let pos = Vec3::new(x, y, foot.z + dz);
                        if clear(pos)
                            && clear(pos + Vec3::unit_z())
                            && allowed_floor(pos)
                            && surface(pos)
                                .is_some_and(|height| (height - player.pos.z).abs() <= 0.55)
                            && visited.insert(pos)
                        {
                            frontier.push_back((pos, 0u8, None));
                        }
                    }
                }
            }
        }
    }
    let seeds = visited.len();
    let detour_body = matches!(search, FootholdSearch::PlateauDetour(_))
        .then(|| BodyClearance::own(client)).flatten();
    let mut best = None;
    let mut best_first = None;
    let mut score = f32::INFINITY;
    while let Some((pos, steps, first)) = frontier.pop_front() {
        let point = pos.as_::<f32>() + Vec3::new(0.5, 0.5, 0.0);
        let distance = point.xy().distance(desired);
        let height_gain = point.z - player.pos.z;
        let value = match search {
            FootholdSearch::Ascent(goal, attempted) => {
                let goal_gain = player.pos.distance(goal) - point.distance(goal);
                let ground_gain = player.pos.xy().distance(goal.xy()) - point.xy().distance(goal.xy());
                (height_gain >= 4.0
                    && point.z <= goal.z
                    && goal_gain >= 2.0
                    && ground_gain >= -3.0
                    && attempted.iter().all(|previous| previous.distance_squared(point) > 9.0))
                    .then_some(distance + f32::from(steps) * 0.055 - height_gain * 0.45)
            }
            FootholdSearch::CultistViewpoint(center, attempted) => {
                let sideways = (point.xy() - player.pos.xy()).dot(lane);
                (sideways >= 3.0 && (-1.5..=6.0).contains(&height_gain)
                    && point.xy().distance(center.xy()) <= player.pos.xy().distance(center.xy()) + 4.0
                    && attempted.iter().all(|previous| previous.distance_squared(point) > 9.0))
                    .then_some(distance + f32::from(steps) * 0.055 + height_gain.abs() * 0.12)
            }
            FootholdSearch::Lane { uphill } => {
                let vertical = if uphill {
                    (-height_gain).max(0.0) * 0.8 - height_gain.clamp(0.0, 9.0) * 0.35
                } else {
                    height_gain.abs() * 0.12
                };
                (initial - distance > 1.0).then_some(distance + f32::from(steps) * 0.055 + vertical)
            }
            FootholdSearch::DungeonFloor { explored, .. } => {
                let cell = (point / 4.0).map(|value| value.floor() as i32);
                (initial - distance >= 3.0 && !explored.contains(&(cell.x, cell.y, cell.z)))
                    .then_some(distance + f32::from(steps) * 0.1 + height_gain.abs())
            }
            FootholdSearch::PlateauDetour(attempted) => {
                let travel = point.xy().distance(player.pos.xy());
                (travel >= 4.0 && dry_floor(&terrain, pos)
                    && detour_body.is_some_and(|body| body.clear(&terrain, point.xy(), pos.z, pos.z))
                    && attempted.iter().all(|old| old.as_::<f32>().distance_squared(point) > 9.0))
                    .then_some(-travel - height_gain * 0.65 + f32::from(steps) * 0.08)
            }
        };
        if let Some(value) = value.filter(|value| *value < score) {
            best = Some(point);
            best_first = first;
            score = value;
        }
        if visited.len() >= MAX_NODES || steps >= 30 {
            continue;
        }
        for (dx, dy) in [(1, 0), (0, 1), (-1, 0), (0, -1)] {
            let next = pos + Vec3::new(dx, dy, 0);
            if (next.xy() - foot.xy()).magnitude_squared() > RADIUS.pow(2) {
                continue;
            }
            for rise in [0, 1, -1, 2, -2, -3] {
                if track_path && rise < -1 {
                    continue;
                }
                let neighbor = next + Vec3::unit_z() * rise;
                if visited.len() >= MAX_NODES {
                    break;
                }
                if !supports(neighbor)
                    || !allowed_floor(neighbor)
                    || (rise > 0 && !(2..=rise + 1).all(|z| clear(pos + Vec3::unit_z() * z)))
                    || (rise < 0 && !(rise..=1).all(|z| clear(next + Vec3::unit_z() * z)))
                {
                    continue;
                }
                if visited.insert(neighbor) {
                    if track_path {
                        parents.insert(neighbor, pos);
                    }
                    frontier.push_back((neighbor, steps + 1, first.or(Some(neighbor))));
                }
            }
        }
    }
    let mut path = std::collections::VecDeque::new();
    if track_path && let Some(point) = best {
        let mut child = point.map(|value| value.floor() as i32);
        while let Some(&parent) = parents.get(&child) {
            if let Some(footing) = path_position(child) {
                path.push_front(footing);
            }
            child = parent;
        }
    }
    ConnectedSearch {
        target: best,
        first_step: best_first.map(|block| block.as_::<f32>() + Vec3::new(0.5, 0.5, 0.0)),
        path,
        seeds,
        visited: visited.len(),
    }
}

fn collect_supply(
    game: &mut NativeGame,
    player: Actor,
    position: Vec3<i32>,
    item: usize,
    ticks: u64,
    trace: &mut Trace,
) -> Result<(u64, bool)> {
    let before = game.authority()?;
    let definition = SUPPLIES[item].1;
    game.client.collect_block(position);
    trace.add(
        json!({"type":"native_collect_requested","server_tick":before.tick,
        "uid":player.uid,"position":[position.x,position.y,position.z],"definition":definition}),
    )?;
    for elapsed in 1..=ticks {
        game.tick(comp::ControllerInputs::default())?;
        let after = game.authority()?;
        if after.supplies[item] > before.supplies[item]
            && after.player.is_some_and(|actor| actor.uid == player.uid)
        {
            trace.add(json!({"type":"server_supply","server_tick":after.tick,"uid":player.uid,
                "definition":definition,"before":before.supplies[item],"after":after.supplies[item],"source":"pickup"}))?;
            return Ok((elapsed, true));
        }
    }
    Ok((ticks, false))
}

fn healing_item(
    client: &Client,
    health: f32,
    reserve_apples: bool,
    reserve_large_potions: bool,
) -> Option<(comp::slot::InvSlotId, String)> {
    let ecs = client.state().ecs();
    let inventory = ecs.read_storage::<comp::Inventory>();
    let inv = inventory.get(client.entity())?;
    inv.slots_with_id()
        .filter_map(|(slot, item)| {
            let item = item.as_ref()?;
            let definition = item.item_definition_id();
            let asset = definition.itemdef_id()?;
            if (reserve_apples && asset == "common.items.food.apple")
                || (reserve_large_potions && asset == BOSS_TEST_POTION)
            {
                return None;
            }
            let potion = asset.starts_with("common.items.consumable.potion");
            let restorative_food = matches!(
                asset,
                "common.items.food.cheese"
                    | "common.items.food.apple"
                    | "common.items.food.lettuce"
                    | "common.items.food.coconut"
                    | "common.items.food.mushroom"
            );
            if (health <= 63.0 && potion) || (health <= 80.0 && restorative_food) {
                Some((u8::from(!potion), slot, asset.to_owned()))
            } else {
                None
            }
        })
        .min_by_key(|(priority, _, _)| *priority)
        .map(|(_, slot, item)| (slot, item))
}

fn nearby_cauldron(client: &Client, player: Actor, radius: f32) -> Option<Vec3<i32>> {
    let terrain = client.state().terrain();
    let eyes = player.pos + Vec3::unit_z() * 1.45;
    let at = player.pos.map(|value| value.floor() as i32);
    let mut nearest = None;
    let mut range = radius.powi(2);
    let steps = radius.ceil() as i32;
    for x in -steps..=steps {
        for y in -steps..=steps {
            for z in -3..=4 {
                let pos = at + Vec3::new(x, y, z);
                let distance = eyes.distance_squared(pos.as_::<f32>() + Vec3::broadcast(0.5));
                if distance < range
                    && terrain
                        .get(pos)
                        .is_ok_and(|block| block.get_sprite() == Some(SpriteKind::Cauldron))
                    && visible_stock_voxel(&terrain, eyes, pos)
                {
                    range = distance;
                    nearest = Some(pos);
                }
            }
        }
    }
    nearest
}

fn visible_cauldron(client: &Client, player: Actor, station: Vec3<i32>) -> bool {
    let terrain = client.state().terrain();
    let eyes = player.pos + Vec3::unit_z() * 1.45;
    terrain
        .get(station)
        .is_ok_and(|block| block.get_sprite() == Some(SpriteKind::Cauldron))
        && eyes.distance_squared(station.as_::<f32>() + Vec3::broadcast(0.5)) <= 18.0_f32.powi(2)
        && visible_stock_voxel(&terrain, eyes, station)
}

fn cauldron_foothold(client: &Client, player: Actor, station: Vec3<i32>) -> Option<Vec3<f32>> {
    let center = station.as_::<f32>() + Vec3::broadcast(0.5);
    let near = (player.pos.xy() - center.xy())
        .try_normalized()
        .unwrap_or_else(Vec2::unit_x);
    let side = Vec2::new(-near.y, near.x);
    [near, side, -side, -near]
        .into_iter()
        .filter_map(|heading| foothold(client, center.z, center.xy() + heading * 2.4))
        .filter(|point| {
            (point.z - center.z).abs() <= 2.0 && point.distance_squared(center) <= 4.0_f32.powi(2)
        })
        .min_by(|a, b| {
            a.distance_squared(player.pos)
                .total_cmp(&b.distance_squared(player.pos))
        })
}

fn craft_minor_potion(
    game: &mut NativeGame,
    player: Actor,
    station: Vec3<i32>,
    ticks: u64,
    trace: &mut Trace,
) -> Result<u64> {
    const RECIPE: &str = "potion_minor";
    let baseline = game.authority()?;
    let before = PotionStock::read(baseline.supplies);
    if !before.recipe_inputs()
        || !baseline
            .player
            .is_some_and(|actual| actual.uid == player.uid && actual.alive)
    {
        return Ok(0);
    }
    let slots = {
        let ecs = game.client.state().ecs();
        let inventory = ecs.read_storage::<comp::Inventory>();
        let manifest = ecs.read_resource::<common::recipe::RecipeBookManifest>();
        inventory.get(game.client.entity()).and_then(|inventory| {
            inventory
                .get_recipe(RECIPE, &manifest)?
                .inventory_contains_ingredients(inventory, 1)
                .ok()
        })
    };
    let Some(slots) = slots else {
        return Ok(0);
    };
    let station_pos = common::mounting::VolumePos::terrain(station);
    if !game
        .client
        .craft_recipe(RECIPE, slots, Some((station_pos, SpriteKind::Cauldron)), 1)
    {
        return Ok(0);
    }
    trace.add(json!({"type":"native_potion_craft_requested","server_tick":baseline.tick,"uid":player.uid,
        "recipe":RECIPE,"definition":MINOR_POTION,"station":[station.x,station.y,station.z],"stock_before":before.evidence()}))?;
    for used in 1..=ticks {
        game.tick(comp::ControllerInputs::default())?;
        let sample = game.authority()?;
        if !sample
            .player
            .is_some_and(|actual| actual.uid == player.uid && actual.alive)
        {
            return Ok(used);
        }
        let after = PotionStock::read(sample.supplies);
        if sample.tick > baseline.tick
            && after.potions == before.potions + 1
            && after.apples == before.apples - 4
            && after.honey == before.honey - 1
            && after.vials == before.vials - 1
        {
            trace.add(
                json!({"type":"server_potion_crafted","server_tick":sample.tick,"uid":player.uid,
                "recipe":RECIPE,"definition":MINOR_POTION,"station":[station.x,station.y,station.z],
                "stock_before":before.evidence(),"stock_after":after.evidence()}),
            )?;
            return Ok(used);
        }
    }
    Ok(ticks)
}

fn healing_threat(client: &Client, player: Actor) -> Option<Actor> {
    const RANGE: f32 = 15.0;
    let ecs = client.state().ecs();
    let entities = ecs.entities();
    let alignments = ecs.read_storage::<comp::Alignment>();
    let positions = ecs.read_storage::<comp::Pos>();
    (&entities, &alignments, &positions)
        .join()
        .filter(|(_, alignment, pos)| {
            **alignment == comp::Alignment::Enemy
                && pos.0.distance_squared(player.pos) <= RANGE.powi(2)
        })
        .filter_map(|(entity, _, _)| {
            visible_bow_target(client, player, entity, RANGE).map(|target| target.actor)
        })
        .min_by(|a, b| {
            a.pos
                .distance_squared(player.pos)
                .total_cmp(&b.pos.distance_squared(player.pos))
        })
}

fn use_healing_item(
    game: &mut NativeGame,
    player: Actor,
    slot: comp::slot::InvSlotId,
    item: &str,
    ticks: u64,
    trace: &mut Trace,
) -> Result<u64> {
    let baseline = game.authority()?;
    let mut used = 0;
    let mut interruption = None;
    let mut roll_requested = false;
    let mut previous_health = baseline
        .player
        .filter(|actor| actor.uid == player.uid)
        .map(|actor| actor.health);
    game.client.use_slot(comp::slot::Slot::Inventory(slot));
    for _ in 0..ticks {
        game.tick(comp::ControllerInputs::default())?;
        used += 1;
        let sample = game.authority()?;
        let health = sample
            .player
            .filter(|actor| actor.uid == player.uid)
            .map(|actor| actor.health);
        let own_hit = game
            .recent_threat
            .as_ref()
            .is_some_and(|threat| threat.tick > baseline.tick)
            || previous_health
                .zip(health)
                .is_some_and(|(prior, after)| after + 0.01 < prior);
        previous_health = health.or(previous_health);
        let local = game.player().filter(|actor| actor.alive);
        let enemy = local.and_then(|actor| healing_threat(&game.client, actor));
        if own_hit || enemy.is_some() {
            interruption = Some(if own_hit {
                "native_own_hit"
            } else {
                "visible_close_hostile"
            });
            if used < ticks
                && let Some((actor, enemy)) = local.zip(enemy)
                && matches!(
                    game.client.current::<comp::CharacterState>(),
                    Some(comp::CharacterState::UseItem(_))
                )
                && let Some(direction) = (actor.pos.xy() - enemy.pos.xy()).try_normalized()
                && foothold(&game.client, actor.pos.z, actor.pos.xy() + direction * 2.0)
                    .is_some_and(|point| (point.z - actor.pos.z).abs() < 1.5)
            {
                game.client
                    .handle_input(comp::InputKind::Roll, true, None, None);
                game.tick(comp::ControllerInputs {
                    move_dir: direction,
                    ..Default::default()
                })?;
                game.client
                    .handle_input(comp::InputKind::Roll, false, None, None);
                used += 1;
                roll_requested = true;
            }
            break;
        }
    }
    let after = game.authority()?;
    trace.add(json!({"type":"native_heal_sample","server_tick":after.tick,"uid":player.uid,"item":item,
        "health_before":baseline.player.filter(|actor| actor.uid == player.uid).map(|actor|actor.health),
        "health_after":after.player.filter(|actor| actor.uid == player.uid).map(|actor|actor.health),
        "elapsed_client_ticks":used,"interrupted_by":interruption,"native_roll_requested":roll_requested}))?;
    Ok(used)
}

#[derive(Default)]
struct MovingPotion {
    pending: Option<PotionUse>,
    next_request: u64,
}

struct PotionUse {
    uid: u64,
    action: u64,
    tick: u64,
    quantity: u32,
    health: f32,
    drink_seen: bool,
}

impl MovingPotion {
    fn begin(
        &mut self,
        game: &mut NativeGame,
        sample: Authority,
        action: u64,
        trace: &mut Trace,
    ) -> Result<bool> {
        if self.pending.is_some() || sample.tick < self.next_request {
            return Ok(false);
        }
        let Some(player) = sample
            .player
            .filter(|actual| actual.alive && actual.grounded && actual.health <= 63.0)
        else {
            return Ok(false);
        };
        let quantity = sample.supplies[minor_potion_index()];
        if quantity == 0
            || !matches!(
                game.client.current::<comp::CharacterState>(),
                Some(comp::CharacterState::Idle(_) | comp::CharacterState::Wielding(_))
            )
        {
            return Ok(false);
        }
        let slot = {
            let ecs = game.client.state().ecs();
            let inventories = ecs.read_storage::<comp::Inventory>();
            inventories.get(game.client.entity()).and_then(|inventory| {
                inventory.slots_with_id().find_map(|(slot, item)| {
                    (item.as_ref()?.item_definition_id().itemdef_id() == Some(MINOR_POTION))
                        .then_some(slot)
                })
            })
        };
        let Some(slot) = slot else {
            return Ok(false);
        };
        game.client.use_slot(comp::slot::Slot::Inventory(slot));
        self.next_request = sample.tick + 180;
        self.pending = Some(PotionUse {
            uid: player.uid,
            action,
            tick: sample.tick,
            quantity,
            health: player.health,
            drink_seen: false,
        });
        trace.add(json!({"type":"native_moving_potion_requested","server_tick":sample.tick,"uid":player.uid,
            "action_id":action,"definition":MINOR_POTION,"native_quantity_before":quantity,"health_before":player.health}))?;
        Ok(true)
    }

    fn observe(&mut self, game: &NativeGame, sample: Authority, trace: &mut Trace) -> Result<()> {
        let Some(pending) = &mut self.pending else {
            return Ok(());
        };
        let Some(player) = sample
            .player
            .filter(|actual| actual.uid == pending.uid && sample.tick > pending.tick)
        else {
            return Ok(());
        };
        use common::{comp::inventory::item::ConsumableKind, states::use_item::ItemUseKind};
        let drinking = matches!(game.client.current::<comp::CharacterState>(),
            Some(comp::CharacterState::UseItem(data))
            if data.static_data.item_kind == ItemUseKind::Consumable(ConsumableKind::Drink));
        pending.drink_seen |= drinking;
        if sample.tick.saturating_sub(pending.tick) >= 48 || !player.alive {
            let quantity = sample.supplies[minor_potion_index()];
            trace.add(json!({"type":"native_moving_potion_receipt","server_tick":sample.tick,"uid":player.uid,
                "action_id":pending.action,"definition":MINOR_POTION,"native_drink_observed":pending.drink_seen,
                "native_quantity_before":pending.quantity,"native_quantity_after":quantity,
                "consumed":pending.drink_seen && quantity < pending.quantity,
                "health_before":pending.health,"health_after":player.health,"alive":player.alive}))?;
            self.pending = None;
        }
        Ok(())
    }
}

#[derive(Default)]
struct BossMovingPotion {
    pending: Option<BossPotionUse>,
    retry_after_tick: u64,
    last_stock_use_ns: Option<u64>,
    last_boss_tick: Option<u64>,
}

struct BossPotionUse {
    action: Option<u64>,
    slot: comp::slot::InvSlotId,
    tick: u64,
    quantity: u32,
    health: f32,
    drink_seen: bool,
    interrupted_by: Option<&'static str>,
    critical_escape_until: Option<u64>,
    critical_escape_ticks: u64,
}

struct BossPotionStep {
    direction: Vec2<f32>,
    ticks: u64,
}

fn native_potion_drinking(client: &Client, slot: comp::slot::InvSlotId) -> bool {
    use common::{comp::inventory::item::ConsumableKind, states::use_item::ItemUseKind};
    matches!(client.current::<comp::CharacterState>(), Some(comp::CharacterState::UseItem(data))
        if data.static_data.inv_slot == slot
            && data.static_data.item_kind == ItemUseKind::Consumable(ConsumableKind::Drink))
}

pub(super) fn large_potion_stock(client: &Client) -> Option<(Option<comp::slot::InvSlotId>, u32)> {
    let inventories = client.state().ecs().read_storage::<comp::Inventory>();
    let inventory = inventories.get(client.entity())?;
    let mut first = None;
    let mut quantity = 0;
    for (slot, item) in inventory.slots_with_id() {
        if let Some(item) = item.as_ref().filter(|item| {
            item.item_definition_id().itemdef_id() == Some(BOSS_TEST_POTION)
        }) {
            first.get_or_insert(slot);
            quantity += item.amount();
        }
    }
    Some((first, quantity))
}

fn boss_potion_lane(client: &Client, player: Actor, actual: Actor, boss: Actor, action: u64) -> Option<Vec2<f32>> {
    let body = BodyClearance::own(client)?;
    let outward = (actual.pos.xy() - boss.pos.xy()).try_normalized()?;
    let tangent = Vec2::new(-outward.y, outward.x) * if action % 2 == 0 { 1.0 } else { -1.0 };
    let terrain = client.state().terrain();
    let boss_eye = boss.pos + Vec3::unit_z() * 2.0;
    [outward, outward + tangent, outward - tangent, tangent, -tangent]
        .into_iter().filter_map(|direction| direction.try_normalized())
        .filter_map(|direction| {
            let step = direction.with_z(0.0) * 2.4;
            let end = actual.pos + step;
            (body.supported_walk(&terrain, player.pos, player.pos + step)
                && body.supported_walk(&terrain, actual.pos, end))
                .then(|| (direction, terrain_covers_actor(&terrain, boss_eye, end, 1.7)))
        })
        .max_by(|(left, left_covered), (right, right_covered)| {
            left_covered.cmp(right_covered).then_with(|| left.dot(outward).total_cmp(&right.dot(outward)))
        })
        .map(|(direction, _)| direction)
}

fn critical_potion_escape_lane(
    client: &Client, player: Actor, actual: Actor, impact: PurpleImpact, ticks: u64,
) -> Option<(Vec2<f32>, f32)> {
    if !player.grounded || !actual.grounded || player.pos.distance_squared(actual.pos) > 1.0 {
        return None;
    }
    let body = BodyClearance::own(client)?;
    let terrain = client.state().terrain();
    let away = (actual.pos.xy() - impact.position.xy()).try_normalized()?;
    let side = Vec2::new(-away.y, away.x);
    let seconds = impact.seconds.clamp(DT.as_secs_f32(), ticks as f32 * DT.as_secs_f32());
    let gain = |actor: Actor, heading: Vec2<f32>| {
        let predicted = actor.pos + actor.vel.xy().with_z(0.0) * seconds;
        let step = heading.with_z(0.0);
        let projected = predicted + step * (5.0 * seconds);
        let improved = projected.distance(impact.position)
            - predicted.distance(impact.position).max(actor.pos.distance(impact.position));
        (improved >= 0.10 && body.supported_walk(&terrain, actor.pos, predicted)
            && body.supported_walk(&terrain, predicted, predicted + step * 1.2)).then_some(improved)
    };
    [away, away + side, away - side, side, -side].into_iter()
        .filter_map(|direction| direction.try_normalized())
        .filter_map(|direction| Some((direction, gain(player, direction)?.min(gain(actual, direction)?))))
        .max_by(|left, right| left.1.total_cmp(&right.1))
}

fn boss_potion_recovery(client: &Client, target: BowTarget) -> Option<(&'static str, Option<f32>)> {
    use common::states::utils::StageSection;

    let states = client.state().ecs().read_storage::<comp::CharacterState>();
    let state = states.get(target.entity)?;
    match state {
        comp::CharacterState::Idle(_) => Some(("idle", None)),
        comp::CharacterState::Wielding(_) => Some(("wielding", None)),
        state if state.stage_section() == Some(StageSection::Recover) => {
            let remaining = state.durations()?.recover?.saturating_sub(state.timer()?);
            (remaining >= Duration::from_millis(150)).then_some(("recover", Some(remaining.as_secs_f32())))
        }
        _ => None,
    }
}

fn boss_summon_heal_window(
    client: &Client,
    player: Actor,
    actual: Actor,
    boss: BowTarget,
    direction: Vec2<f32>,
) -> Option<(&'static str, Option<f32>)> {
    use common::states::{basic_summon::SummonInfo, utils::StageSection};

    if actual.pos.distance_squared(player.pos) > 4.0
        || actual.pos.distance_squared(boss.actor.pos) < 14.0_f32.powi(2)
        || healing_threat(client, player).is_some_and(|enemy| enemy.uid != boss.actor.uid)
    {
        return None;
    }
    let ecs = client.state().ecs();
    let states = ecs.read_storage::<comp::CharacterState>();
    let Some(comp::CharacterState::BasicSummon(summon)) = states.get(boss.entity) else {
        return None;
    };
    if !matches!(&summon.static_data.summon_info,
        SummonInfo::Npc { body: comp::Body::BipedSmall(body), .. }
        if body.species == comp::body::biped_small::Species::Husk)
    {
        return None;
    }
    let (phase, duration) = match summon.stage_section {
        StageSection::Buildup => ("summon_buildup", summon.static_data.buildup_duration),
        StageSection::Recover => ("summon_recover", summon.static_data.recover_duration),
        _ => return None,
    };
    let remaining = duration.saturating_sub(summon.timer);
    if remaining < Duration::from_millis(150) {
        return None;
    }
    let alignments = ecs.read_storage::<comp::Alignment>();
    let bodies = ecs.read_storage::<comp::Body>();
    let positions = ecs.read_storage::<comp::Pos>();
    let healths = ecs.read_storage::<comp::Health>();
    let pack_near_lane = (&alignments, &bodies, &positions, &healths).join()
        .any(|(alignment, body, position, health)| {
            let along = (position.0 - actual.pos).xy().dot(direction).clamp(0.0, 2.4);
            let closest = actual.pos + direction.with_z(0.0) * along;
            !health.is_dead && matches!(alignment, comp::Alignment::Owned(owner) if owner.0.get() == boss.actor.uid)
                && matches!(body, comp::Body::BipedSmall(body)
                    if body.species == comp::body::biped_small::Species::Husk)
                && position.0.distance_squared(closest) <= 12.0_f32.powi(2)
        });
    (!pack_near_lane).then_some((phase, Some(remaining.as_secs_f32())))
}

impl BossMovingPotion {
    fn ready(&self, sample: Authority, health: f32, room_to_heal: f32, quantity: u32) -> bool {
        let stocked = quantity >= 12 && room_to_heal >= 20.0;
        let ordinary_threshold = if stocked { 74.0 } else { 64.0 };
        let ordinary_delay = Duration::from_secs(if stocked { 18 } else { 25 });
        let critical_delay = Duration::from_secs(if stocked { 6 } else { 8 });
        health <= ordinary_threshold && sample.tick >= self.retry_after_tick
            && self.last_stock_use_ns.is_none_or(|last| {
                let since = Duration::from_nanos(sample.simulation_ns.saturating_sub(last));
                since >= ordinary_delay || (health <= 32.0 && since >= critical_delay)
            })
    }

    fn summon_ready(&self, sample: Authority, health: f32) -> bool {
        health <= 80.0 && sample.tick >= self.retry_after_tick
            && self.last_stock_use_ns.is_none_or(|last| {
                sample.simulation_ns.saturating_sub(last) >= 16_000_000_000
            })
    }

    fn observe(
        &mut self,
        game: &NativeGame,
        sample: Authority,
        interrupted_by: Option<&'static str>,
        trace: &mut Trace,
    ) -> Result<()> {
        let Some((pending, actual)) = self.pending.as_mut().zip(sample.player) else { return Ok(()) };
        if sample.tick <= pending.tick { return Ok(()) }
        let drinking = native_potion_drinking(&game.client, pending.slot);
        pending.drink_seen |= drinking;
        pending.interrupted_by = pending.interrupted_by.or(interrupted_by);
        let quantity = large_potion_stock(&game.client).map(|(_, quantity)| quantity);
        let used_stock = quantity.is_some_and(|quantity| quantity.checked_add(1) == Some(pending.quantity));
        let consumed = pending.drink_seen && used_stock;
        let elapsed = sample.tick.saturating_sub(pending.tick);
        let interrupted = !actual.alive || (pending.interrupted_by.is_some() && !drinking && elapsed >= 12);
        if SustainedUse::choose(interrupted, used_stock && !drinking, elapsed >= 60) != SustainedUse::ContinueUse {
            let retry = if pending.interrupted_by.is_some() && !used_stock && !drinking && actual.health <= 30.0 {
                6
            } else { 24 };
            trace.add(json!({"type":"native_boss_potion_receipt","server_tick":sample.tick,
                "simulation_ns":sample.simulation_ns,"uid":actual.uid,
                "action_id":pending.action,"definition":BOSS_TEST_POTION,"native_drink_observed":pending.drink_seen,
                "native_quantity_before":pending.quantity,"native_quantity_after":quantity,
                "consumed":consumed,"stock_decremented":used_stock,"health_before":pending.health,
                "health_after":actual.health,"alive":actual.alive,"interrupted_by":pending.interrupted_by,
                "critical_escape_client_ticks_reserved":pending.critical_escape_ticks,"retry_delay_ticks":retry}))?;
            if used_stock {
                self.last_stock_use_ns = Some(sample.simulation_ns);
            }
            self.retry_after_tick = sample.tick + retry;
            self.pending = None;
        }
        Ok(())
    }

    fn step(
        &mut self,
        game: &mut NativeGame,
        sample: Authority,
        player: Actor,
        boss: Option<Actor>,
        action: u64,
        trace: &mut Trace,
    ) -> Result<Option<BossPotionStep>> {
        let Some(actual) = sample.player.filter(|actor| actor.uid == player.uid && actor.alive) else {
            return Ok(None);
        };
        let health = player.health.min(actual.health);
        let stock = (boss.is_some() && self.pending.is_none() && health <= 80.0)
            .then(|| large_potion_stock(&game.client)).flatten().filter(|(slot, _)| slot.is_some());
        let room_to_heal = stock.and_then(|_| game.client.current::<comp::Health>())
            .map_or(0.0, |native| native.maximum() - health);
        let ordinary_ready = stock.is_some_and(|(_, quantity)| self.ready(sample, health, room_to_heal, quantity));
        if self.pending.is_none() && (stock.is_none()
            || (!ordinary_ready && !self.summon_ready(sample, health)))
        {
            return Ok(None);
        }
        let impact = observed_purple_impact(&game.client, player);
        let target = boss.and_then(|boss| {
            bow_target_by_uid(&game.client, player, boss.uid, CombatReason::Mindflayer.range())
        });
        let recovery = target.and_then(|target| boss_potion_recovery(&game.client, target));
        let close_attack = recovery.is_none() && boss.is_some_and(|boss| {
            boss.attacking && boss.pos.distance_squared(player.pos) <= 6.0_f32.powi(2)
        });
        let stationary = self.pending.as_ref().is_some_and(|pending| pending.action.is_none());
        let imminent_purple = impact.filter(|impact| stationary || impact.seconds <= 0.25);
        if !close_attack
            && let Some((impact, pending)) = imminent_purple.zip(self.pending.as_mut())
            && pending.interrupted_by.is_none() && native_potion_drinking(&game.client, pending.slot)
        {
            let until = pending.critical_escape_until.unwrap_or(sample.tick + 12);
            let ticks = (12 - pending.critical_escape_ticks).min(until.saturating_sub(sample.tick)).min(4);
            if ticks > 0 && let Some((direction, gain)) = critical_potion_escape_lane(&game.client, player, actual, impact, ticks) {
                pending.critical_escape_until = Some(until);
                pending.critical_escape_ticks += ticks;
                trace.add(json!({"type":"native_boss_potion_critical_escape","server_tick":sample.tick,
                    "uid":actual.uid,"action_id":action,"projectile_uid":impact.projectile_uid,
                    "health":actual.health,"position":xyz(actual.pos),"forecast_impact":xyz(impact.position),
                    "forecast_clearance_gain":gain,"direction":[direction.x,direction.y],"client_tick_limit":ticks}))?;
                self.observe(game, sample, None, trace)?;
                return Ok(Some(BossPotionStep { direction, ticks }));
            }
        }
        let interruption = if imminent_purple.is_some() { Some("native_purple_impact") }
            else if close_attack { Some("native_close_boss_attack") } else { None };
        self.observe(game, sample, interruption, trace)?;
        if interruption.is_some() || self.pending.as_ref().is_some_and(|use_item| use_item.interrupted_by.is_some()) {
            return Ok(None);
        }
        let direction = boss.filter(|_| player.grounded && actual.grounded)
            .and_then(|boss| boss_potion_lane(&game.client, player, actual, boss, action));
        if let Some(pending) = &self.pending {
            if direction.is_none() && pending.critical_escape_ticks > 0 {
                self.observe(game, sample, Some("critical_escape_lane_lost"), trace)?;
                return Ok(None);
            }
            return Ok(Some(BossPotionStep { direction: direction.unwrap_or_else(Vec2::zero), ticks: 4 }));
        }
        let Some(target) = target else { return Ok(None) };
        let summon_window = direction.filter(|_| impact.is_none() && self.summon_ready(sample, health))
            .and_then(|direction| boss_summon_heal_window(&game.client, player, actual, target, direction));
        if !ordinary_ready && summon_window.is_none() { return Ok(None) }
        let emergency = direction.is_none() && player.grounded && actual.grounded
            && health <= 45.0 && impact.is_none() && recovery.is_some()
            && healing_threat(&game.client, player).is_none_or(|enemy| enemy.uid == target.actor.uid);
        if direction.is_none() && !emergency { return Ok(None) }
        let movement = direction.unwrap_or_else(Vec2::zero);
        let action_id = direction.map(|_| action);
        let Some((Some(slot), quantity)) = stock else { return Ok(None) };
        if !ordinary_ready && quantity < 2 { return Ok(None) }
        game.client.handle_input(comp::InputKind::Primary, false, None, None);
        if matches!(game.client.current::<comp::CharacterState>(),
            Some(comp::CharacterState::Idle(_) | comp::CharacterState::Wielding(_)))
        {
            game.client.use_slot(comp::slot::Slot::Inventory(slot));
            self.pending = Some(BossPotionUse {
                action:action_id, slot, tick: sample.tick, quantity, health: actual.health, drink_seen: false,
                interrupted_by: None, critical_escape_until: None, critical_escape_ticks: 0,
            });
            trace.add(json!({"type":"native_boss_potion_requested","server_tick":sample.tick,
                "simulation_ns":sample.simulation_ns,"uid":actual.uid,
                "boss_uid":target.actor.uid,"action_id":action_id,"definition":BOSS_TEST_POTION,"native_quantity_before":quantity,
                "health_before":actual.health,"started_from":xyz(actual.pos),"direction":[movement.x,movement.y],
                "native_missing_health":room_to_heal,"well_stocked":quantity >= 12,
                "method":if emergency { "trapped_native_recovery" } else if summon_window.is_some() {
                    "native_husk_summon_window"
                } else { "supported_retreat" },
                "boss_phase":summon_window.or(recovery).map(|(phase, _)| phase),
                "boss_recovery_seconds":recovery.and_then(|(_, time)| time),
                "boss_summon_window_seconds":summon_window.and_then(|(_, time)| time)}))?;
        }
        Ok(Some(BossPotionStep { direction: movement, ticks: 4 }))
    }
}

#[test]
fn boss_potion_cooldown_uses_actual_simulation_time_and_critical_health() {
    let mut sample = Authority { tick: 10_000, simulation_ns: 24_000_000_000, ..Default::default() };
    let potion = BossMovingPotion { last_stock_use_ns: Some(0), ..Default::default() };
    assert!(!potion.ready(sample, 60.0, 40.0, 4));
    assert!(potion.ready(sample, 32.0, 68.0, 4));
    assert!(potion.ready(sample, 73.0, 27.0, 96));
    assert!(!potion.ready(sample, 73.0, 12.0, 96));
    sample.simulation_ns = 7_000_000_000;
    assert!(!potion.ready(sample, 30.0, 70.0, 4));
    assert!(potion.ready(sample, 30.0, 70.0, 96));
    sample.simulation_ns = 25_000_000_000;
    assert!(potion.ready(sample, 64.0, 36.0, 4));
    assert!(!potion.ready(sample, 65.0, 35.0, 4));
    sample.simulation_ns = 15_000_000_000;
    assert!(!potion.summon_ready(sample, 79.0));
    sample.simulation_ns = 16_000_000_000;
    assert!(potion.summon_ready(sample, 80.0));
    assert!(!potion.summon_ready(sample, 81.0));
}

#[derive(Default)]
struct GlideDescent {
    pending: Option<DescentAttempt>,
    directed_landing: Option<Vec3<f32>>,
    goal_progress: Option<(f32, u64)>,
    next_launch_probe: u64,
    passive_landing: Option<(Vec3<f32>, Vec3<f32>)>,
    observed_glide: Option<(Vec3<f32>, Vec3<f32>)>,
}

struct DescentAttempt {
    begun: Authority,
    glide_seen: bool,
    requires_glide: bool,
}

fn stock_glider_equipped(client: &Client) -> bool {
    client
        .state()
        .ecs()
        .read_storage::<comp::Inventory>()
        .get(client.entity())
        .is_some_and(|inventory| inventory.equipped(comp::slot::EquipSlot::Glider).is_some())
}

#[derive(Default)]
struct GlideProbe {
    landing: Option<Vec3<f32>>,
    clear_approaches: u8,
    open_drops: u8,
    open_at_depth_limit: u8,
    dry_surfaces: u8,
    supported_pads: u8,
}

fn loaded_glide_landing(client: &Client, from: Vec3<f32>, goal: Vec2<f32>) -> GlideProbe {
    let mut probe = GlideProbe::default();
    let Some(heading) = (goal - from.xy()).try_normalized() else {
        return probe;
    };
    let lateral = Vec2::new(-heading.y, heading.x);
    let terrain = client.state().terrain();
    let air = |point| {
        terrain
            .get(point)
            .is_ok_and(|block| !block.is_solid() && !block.is_liquid())
    };
    let clear_ray = |start: Vec3<f32>, end: Vec3<f32>| {
        let (distance, hit) = terrain
            .ray(start, end)
            .until(|block| block.is_solid() || block.is_liquid())
            .max_iter(256)
            .cast();
        matches!(hit, Ok(None)) && distance >= start.distance(end)
    };
    let initial_distance = from.xy().distance(goal);
    let base_height = from.z.floor() as i32;
    let depth_limit = base_height - 65;
    for angle in [0.0_f32, -24.0, 24.0, -42.0, 42.0] {
        let (side, forward) = angle.to_radians().sin_cos();
        let direction = heading * forward + lateral * side;
        let across = Vec2::new(-direction.y, direction.x).with_z(0.0);
        let lip = from + direction.with_z(0.0) * 4.0;
        let offsets = [-0.45, 0.0, 0.45];
        if !offsets.into_iter().all(|side| {
            let offset = across * side;
            [0.2, 1.9].into_iter().all(|height| {
                let above = offset + Vec3::unit_z() * height;
                clear_ray(from + above, lip + above)
            })
        }) {
            continue;
        }
        probe.clear_approaches += 1;
        if !offsets.into_iter().all(|side| {
            let offset = across * side;
            clear_ray(
                lip + offset + Vec3::unit_z() * 0.2,
                lip + offset - Vec3::unit_z() * 16.0,
            )
        }) {
            continue;
        }
        probe.open_drops += 1;
        for range in [20.0, 28.0, 38.0, 48.0] {
            let column = (from.xy() + direction * range).map(|value| value.floor() as i32);
            let mut foot = None;
            for height in (depth_limit..=(base_height + 2)).rev() {
                let Ok(block) = terrain.get(column.with_z(height)) else {
                    break;
                };
                if block.is_liquid() {
                    break;
                }
                if block.is_solid() {
                    if block.is_filled() {
                        foot = Some(column.with_z(height + 1));
                    }
                    break;
                }
                if height == depth_limit {
                    probe.open_at_depth_limit += 1;
                }
            }
            let Some(foot) = foot.filter(|foot| from.z - foot.z as f32 >= 22.0) else {
                continue;
            };
            probe.dry_surfaces += 1;
            let landing = foot.as_::<f32>() + Vec3::new(0.5, 0.5, 0.0);
            let remaining = landing.xy().distance(goal);
            if initial_distance - remaining < 16.0
                || probe
                    .landing
                    .is_some_and(|current| remaining >= current.xy().distance(goal))
                || !(-1..=1).all(|x| {
                    (-1..=1).all(|y| {
                        let pad = foot + Vec3::new(x, y, 0);
                        terrain.get(pad - Vec3::unit_z()).is_ok_and(|block| {
                            block.is_solid() && block.is_filled() && !block.is_liquid()
                        }) && (0..3).all(|height| air(pad + Vec3::unit_z() * height))
                    })
                })
            {
                continue;
            }
            probe.supported_pads += 1;
            if offsets.into_iter().all(|side| {
                [0.25, 1.9].into_iter().all(|height| {
                    let offset = across * side + Vec3::unit_z() * height;
                    clear_ray(lip + offset, landing + offset)
                })
            }) {
                probe.landing = Some(landing);
            }
        }
    }
    probe
}

fn verified_observed_glide_landing(
    client: &Client, from: Vec3<f32>, observed: (Vec3<f32>, Vec3<f32>),
) -> Option<Vec3<f32>> {
    let (origin, recorded) = observed;
    if from.distance_squared(origin) > 16.0_f32.powi(2)
        || !(8.0..=65.0).contains(&(from.z - recorded.z))
    {
        return None;
    }
    let heading = (recorded.xy() - from.xy()).try_normalized()?;
    let lateral = Vec2::new(-heading.y, heading.x).with_z(0.0);
    let body = BodyClearance::own(client)?;
    let terrain = client.state().terrain();
    let foot = recorded.map(|value| value.floor() as i32);
    let landing = recorded.with_z(foot.z as f32);
    if !terrain.contains_key_real(foot.xy().wpos_to_cpos())
        || !dry_floor(&terrain, foot)
        || !body.clear(&terrain, landing.xy(), foot.z, foot.z)
    {
        return None;
    }
    [-body.radius, 0.0, body.radius].into_iter().all(|side| {
        [0.25, body.height].into_iter().all(|height| {
            let offset = lateral * side + Vec3::unit_z() * height;
            let (distance, hit) = terrain.ray(from + offset, landing + offset)
                .until(|block| block.is_solid() || block.is_liquid()).max_iter(256).cast();
            matches!(hit, Ok(None)) && distance >= from.distance(landing)
        })
    }).then_some(landing)
}

impl GlideDescent {
    fn try_launch(
        &mut self,
        game: &mut NativeGame,
        player: Actor,
        sample: Authority,
        goal: Vec2<f32>,
        ground_target: Option<(Vec3<f32>, bool)>,
        trace: &mut Trace,
    ) -> Result<bool> {
        let Some(actual) = sample
            .player
            .filter(|actual| actual.uid == player.uid && actual.alive)
        else {
            return Ok(false);
        };
        let distance = actual.pos.xy().distance(goal);
        let retreat = ground_target
            .filter(|(_, connected)| *connected)
            .map(|(point, _)| point.xy().distance(goal) - distance);
        if self
            .goal_progress
            .is_none_or(|(best, _)| best - distance >= 24.0)
        {
            self.goal_progress = Some((distance, sample.tick));
        }
        if self.pending.is_some()
            || (ground_target.is_some() && retreat.is_none_or(|distance| distance < 8.0))
            || !player.grounded
            || !actual.grounded
            || player.attacking
            || actual.attacking
            || actual.pos.distance_squared(player.pos) > 1.0
            || self
                .goal_progress
                .is_none_or(|(_, tick)| sample.tick.saturating_sub(tick) < 3_600)
            || sample.tick < self.next_launch_probe
            || healing_threat(&game.client, player).is_some()
            || !stock_glider_equipped(&game.client)
        {
            return Ok(false);
        }
        self.next_launch_probe = sample.tick + 600;
        let probe = loaded_glide_landing(&game.client, player.pos, goal);
        let Some(landing) = probe.landing else {
            trace.add(
                json!({"type":"native_glide_no_loaded_landing","server_tick":sample.tick,
                "position":xyz(actual.pos),"goal":[goal.x,goal.y],"ground_route_retreat":retreat,
                "clear_approaches":probe.clear_approaches,"open_drops":probe.open_drops,
                "open_at_depth_limit":probe.open_at_depth_limit,"dry_surfaces":probe.dry_surfaces,
                "supported_pads":probe.supported_pads}),
            )?;
            return Ok(false);
        };
        if !game
            .client
            .current::<comp::CharacterState>()
            .is_some_and(|state| state.is_glide_wielded())
        {
            game.client.toggle_glide();
        }
        self.directed_landing = Some(landing);
        self.pending = Some(DescentAttempt {
            begun: sample,
            glide_seen: false,
            requires_glide: true,
        });
        self.next_launch_probe = sample.tick + 2_700;
        trace.add(
            json!({"type":"native_glide_launch_requested","server_tick":sample.tick,
            "uid":actual.uid,"position":xyz(actual.pos),"landing_target":xyz(landing),
            "ground_route_retreat":retreat,
            "estimated_goal_advance":distance - landing.xy().distance(goal)}),
        )?;
        Ok(true)
    }

    fn update(&mut self, game: &mut NativeGame, trace: &mut Trace) -> Result<()> {
        let Some(player) = game.player().filter(|player| player.alive) else {
            return Ok(());
        };
        let Some(physics) = game.client.current::<comp::PhysicsState>() else {
            return Ok(());
        };
        let sample = game.authority()?;
        let Some(actual) = sample.player.filter(|actual| actual.uid == player.uid) else {
            return Ok(());
        };
        if let Some(pending) = &mut self.pending {
            pending.glide_seen |= game.client.is_gliding();
            let begun = pending
                .begun
                .player
                .ok_or("missing native descent baseline")?;
            let directed = self.directed_landing;
            let age = sample.tick.saturating_sub(pending.begun.tick);
            let drop = begun.pos.z - actual.pos.z;
            let directed_descent = drop >= 3.0 && (!pending.requires_glide || pending.glide_seen);
            if sample.tick > pending.begun.tick
                && physics.on_ground.is_some()
                && actual.vel.z.abs() < 1.0
                && (directed.is_none() || directed_descent)
            {
                trace.add(json!({"type":"native_glide_landing","server_tick":sample.tick,"uid":actual.uid,
                    "drop":begun.pos.z - actual.pos.z,"health_before":begun.health,"health_after":actual.health,
                    "gliding_observed":pending.glide_seen,"alive":actual.alive,
                    "position":xyz(actual.pos),"landing_target":directed.map(xyz)}))?;
                if directed.is_none() && actual.alive && drop >= 24.0 {
                    self.passive_landing = Some((begun.pos, actual.pos));
                }
                self.pending = None;
                self.directed_landing = None;
            } else if age > 900 || (directed.is_some() && age > 75 && !directed_descent) {
                if directed.is_some()
                    && physics.on_ground.is_some()
                    && game
                        .client
                        .current::<comp::CharacterState>()
                        .is_some_and(|state| state.is_glide_wielded())
                {
                    game.client.toggle_glide();
                }
                self.pending = None;
                self.directed_landing = None;
            }
            return Ok(());
        }
        if physics.on_ground.is_some() || player.vel.z >= -3.0 {
            return Ok(());
        }
        let deploy = {
            let state = game.client.current::<comp::CharacterState>();
            let already_deployed = matches!(
                state,
                Some(comp::CharacterState::Glide(_) | comp::CharacterState::GlideWield(_))
            );
            let terrain = game.client.state().terrain();
            let below = player.pos - Vec3::unit_z() * 12.0;
            stock_glider_equipped(&game.client)
                && !already_deployed
                && matches!(
                    terrain
                        .ray(player.pos, below)
                        .until(|block| block.is_solid())
                        .cast()
                        .1,
                    Ok(None)
                )
        };
        if deploy {
            game.client.toggle_glide();
            if !actual.grounded && actual.pos.distance_squared(player.pos) <= 2.0_f32.powi(2)
                && let Some(history) = self.observed_glide
                && let Some(landing) = verified_observed_glide_landing(&game.client, player.pos, history)
            {
                self.observed_glide = None;
                self.directed_landing = Some(landing);
                trace.add(json!({"type":"native_observed_glide_target","server_tick":sample.tick,
                    "uid":actual.uid,"position":xyz(actual.pos),"observed_origin":xyz(history.0),
                    "actual_landing_target":xyz(landing)}))?;
            }
            self.pending = Some(DescentAttempt {
                begun: sample,
                glide_seen: false,
                requires_glide: self.directed_landing.is_some(),
            });
            trace.add(
                json!({"type":"native_glide_requested","server_tick":sample.tick,"uid":actual.uid,
                "health_before":actual.health,"position":xyz(actual.pos)}),
            )?;
        }
        Ok(())
    }
}

pub(super) fn nearby_mindflayer(
    ecs: &specs::World,
    position: Vec3<f32>,
    maximum: f32,
) -> Option<Actor> {
    let entities = ecs.entities();
    let bodies = ecs.read_storage::<comp::Body>();
    let positions = ecs.read_storage::<comp::Pos>();
    (&entities, &bodies, &positions).join()
        .filter(|(_, body, pos)| {
            matches!(body, comp::Body::BipedLarge(body) if body.species == comp::body::biped_large::Species::Mindflayer)
                && position.distance_squared(pos.0) <= maximum.powi(2)
        })
        .filter_map(|(entity, _, _)| actor(ecs, entity))
        .filter(|target| target.alive)
        .min_by(|a, b| a.pos.distance_squared(position).total_cmp(&b.pos.distance_squared(position)))
}

#[derive(Clone, Copy)]
struct Portal {
    entity: specs::Entity,
    uid: u64,
    position: Vec3<f32>,
    destination: Vec3<f32>,
    requires_no_aggro: bool,
}

#[derive(Clone, Copy)]
struct CultistPortalRoute {
    entrance: Portal,
    boss_gate: Portal,
}

impl CultistPortalRoute {
    fn entrance_tier(self) -> f32 {
        // Each entry lands in its mini-boss room, 30 blocks below the ring passage.
        self.entrance.destination.z + 30.0
    }
}

fn grounded_at_entrance_tier(player: Actor, center: Vec2<f32>, tier: f32) -> bool {
    player.alive && player.grounded && (player.pos.z - tier).abs() <= 5.0
        && player.pos.xy().distance_squared(center) <= 48.0_f32.powi(2)
}

struct GroundShockwaveCue {
    owner: u64,
    origin: Vec3<f32>,
    arrival: f32,
}

fn ground_wave_arrival(distance: f32, radius: f32, speed: f32, duration: f32, age: f32) -> Option<f32> {
    if !speed.is_finite() || speed <= 0.0 || !(0.0..=duration).contains(&age) {
        return None;
    }
    let contact = (distance - radius).max(0.0) / speed;
    let remaining = contact - age;
    (contact <= duration && (-0.035..=0.45).contains(&remaining)).then_some(remaining)
}

#[test]
fn ground_wave_arrival_rejects_a_spent_or_out_of_range_wave() {
    assert!(ground_wave_arrival(8.5, 0.5, 8.0, 2.5, 0.8).is_some());
    assert!(ground_wave_arrival(8.5, 0.5, 8.0, 2.5, 1.25).is_none());
    assert!(ground_wave_arrival(24.0, 0.5, 8.0, 2.5, 2.3).is_none());
    assert!(ground_wave_arrival(8.5, 0.5, 8.0, 2.5, 0.0).is_none());
}

fn observed_ground_shockwave(client: &Client, player: Actor) -> Option<GroundShockwaveCue> {
    let state = client.state();
    let ecs = state.ecs();
    let uids = ecs.read_resource::<common::uid::IdMaps>();
    let alignments = ecs.read_storage::<comp::Alignment>();
    let waves = ecs.read_storage::<comp::Shockwave>();
    let positions = ecs.read_storage::<comp::Pos>();
    let orientations = ecs.read_storage::<comp::Ori>();
    let body = BodyClearance::own(client)?;
    let now = state.get_time();
    (&waves, &positions, &orientations).join().filter_map(|(wave, origin, orientation)| {
        let owner = wave.owner?;
        if !matches!(wave.dodgeable, comp::ability::Dodgeable::Jump)
            || !matches!(alignments.get(uids.uid_entity(owner)?), Some(comp::Alignment::Enemy))
        {
            return None;
        }
        let age = (now - wave.creation?) as f32;
        let offset = player.pos - origin.0;
        let distance = offset.xy().magnitude();
        let heading = offset.xy().try_normalized()?;
        let arrival = ground_wave_arrival(distance, body.radius, wave.speed, wave.duration.as_secs_f32(), age)?;
        let allowed_angle = (wave.angle.to_radians() * 0.5)
            + (body.radius / distance).min(1.0).asin();
        let wave_heading = orientation.look_dir().xy().try_normalized()?;
        let front = origin.0 + heading.with_z(0.0) * (wave.speed * age);
        (wave_heading.angle_between(heading) <= allowed_angle
            && offset.z.abs().atan2(distance) <= wave.vertical_angle.to_radians()
            && visible(client, player.pos, front + Vec3::unit_z() * 0.35, 16.0))
            .then_some(GroundShockwaveCue { owner: owner.0.get(), origin: origin.0, arrival })
    }).min_by(|left, right| left.arrival.total_cmp(&right.arrival))
}

fn grounded_hop_clearance(client: &Client, actor: Actor) -> bool {
    let Some(body) = BodyClearance::own(client) else { return false; };
    let terrain = client.state().terrain();
    let floor = actor.pos.z.floor() as i32;
    (0..=4).all(|step| {
        let point = actor.pos.xy() + actor.vel.xy() * (step as f32 / 4.0);
        body.clear(&terrain, point, floor, floor + 4)
            && body.columns(point).any(|column| dry_floor(&terrain, column.with_z(floor)))
    })
}

#[test]
fn entrance_tier_requires_grounding_near_the_native_ring() {
    let center = Vec2::new(22704.0, 23408.0);
    let mut player = Actor {
        uid: 1,
        pos: Vec3::new(22698.35, 23390.68, 1988.0),
        vel: Vec3::zero(),
        health: 20.5,
        alive: true,
        grounded: true,
        attacking: false,
        wielding: false,
    };
    assert!(grounded_at_entrance_tier(player, center, 1990.0));
    player.grounded = false;
    assert!(!grounded_at_entrance_tier(player, center, 1990.0));
    player.grounded = true;
    player.pos.z = 1928.0;
    assert!(!grounded_at_entrance_tier(player, center, 1990.0));
    player.pos = Vec3::new(22842.0, 23388.0, 1990.0);
    assert!(!grounded_at_entrance_tier(player, center, 1990.0));
}

fn portal_floor(terrain: &TerrainGrid, foot: Vec3<i32>) -> bool {
    // The native portal can settle on the bottom of a one-block basin.
    dry_floor(terrain, foot)
        && terrain.get(foot).is_ok_and(|block| !block.is_solid())
        && dry_air(terrain, foot + Vec3::unit_z())
}

fn synced_portals(client: &Client) -> Vec<Portal> {
    let ecs = client.state().ecs();
    let entities = ecs.entities();
    let positions = ecs.read_storage::<comp::Pos>();
    let objects = ecs.read_storage::<Object>();
    let ids = ecs.read_storage::<Uid>();
    (&entities, &positions, &objects, &ids)
        .join()
        .filter_map(|(entity, pos, object, uid)| {
            if let Object::Portal {
                requires_no_aggro, target, ..
            } = object
            {
                Some(Portal {
                    entity,
                    uid: uid.0.get(),
                    position: pos.0,
                    destination: *target,
                    requires_no_aggro: *requires_no_aggro,
                })
            } else {
                None
            }
        })
        .collect()
}

fn cultist_portal_route(portals: &[Portal], center: Vec2<f32>) -> Option<CultistPortalRoute> {
    let hub = portals.iter()
        .filter(|portal| {
            portal.position.xy().distance_squared(center) <= 24.0_f32.powi(2)
                && portal.destination.z > portal.position.z + 100.0
        })
        .min_by(|left, right| {
            left.position.xy().distance_squared(center)
                .total_cmp(&right.position.xy().distance_squared(center))
        })?;
    // The inner upward exit confirms which of the buried destinations is the
    // boss room, as opposed to the one-way exit hub used by the other gates.
    let inner_exit = portals.iter().find(|portal| {
        portal.position.xy().distance_squared(hub.position.xy()) <= 4.0_f32.powi(2)
            && (24.0..=38.0).contains(&(portal.destination.z - portal.position.z))
            && (portal.destination.z - hub.position.z).abs() <= 6.0
            && portal.destination.xy().distance_squared(hub.position.xy()) <= 18.0_f32.powi(2)
    })?;
    portals.iter().find_map(|boss_gate| {
        if boss_gate.position.xy().distance_squared(hub.position.xy()) < 36.0_f32.powi(2)
            || (boss_gate.destination.z - inner_exit.position.z).abs() > 6.0
            || boss_gate.destination.xy().distance_squared(inner_exit.position.xy()) > 18.0_f32.powi(2)
        {
            return None;
        }
        let entrance = portals.iter().find(|entry| {
            entry.position.z > boss_gate.position.z + 12.0
                && entry.position.xy().distance_squared(boss_gate.position.xy()) <= 4.0_f32.powi(2)
                && entry.destination.xy().distance_squared(boss_gate.position.xy()) <= 18.0_f32.powi(2)
                && (entry.destination.z - boss_gate.position.z).abs() <= 6.0
        })?;
        Some(CultistPortalRoute {
            entrance: *entrance,
            boss_gate: *boss_gate,
        })
    })
}

#[cfg(test)]
#[test]
fn cultist_portal_route_selects_the_boss_pair_on_either_tier() {
    use specs::Builder;

    let mut world = specs::World::new();
    let mut portal = |uid, position, destination| Portal {
        entity: world.create_entity().build(),
        uid,
        position: Vec3::from(position),
        destination: Vec3::from(destination),
        requires_no_aggro: true,
    };
    let hub = portal(1, [0.0, 0.0, 1000.0], [-20.0, -20.0, 1305.0]);
    let inner = portal(2, [0.0, 0.0, 970.0], [-10.0, -10.0, 1000.0]);
    let wrong = portal(3, [-55.0, -55.0, 1060.0], [-10.0, -10.0, 1000.0]);
    let wrong_entry = portal(4, [-55.0, -55.0, 1113.0], [-45.0, -45.0, 1060.0]);
    for gate_height in [1000.0, 1060.0] {
        let boss_gate = portal(5, [55.0, 55.0, gate_height], [-10.0, -10.0, 970.0]);
        let entrance = portal(6, [55.0, 55.0, gate_height + 53.0], [65.0, 65.0, gate_height]);
        let route = cultist_portal_route(
            &[hub, inner, wrong, wrong_entry, boss_gate, entrance],
            Vec2::zero(),
        ).expect("visible hub and distinct boss door identify the route");
        assert_eq!(route.entrance.uid, entrance.uid);
        assert_eq!(route.boss_gate.uid, boss_gate.uid);
        assert_eq!(route.entrance_tier(), gate_height + 30.0);
    }
    assert!(cultist_portal_route(&[hub, inner, wrong, wrong_entry], Vec2::zero()).is_none());
}

fn visible_portal(
    client: &Client,
    player: Actor,
    visited: &std::collections::HashSet<u64>,
    route: Option<CultistPortalRoute>,
    returning: bool,
) -> Option<Portal> {
    if !returning && route.is_none() {
        return None;
    }
    synced_portals(client)
        .into_iter()
        .filter(|portal| {
            let correct_direction = if returning {
                portal.destination.z > portal.position.z + 5.0
            } else {
                route.is_some_and(|route| {
                    let next = if visited.contains(&route.entrance.uid) {
                        route.boss_gate
                    } else {
                        route.entrance
                    };
                    portal.uid == next.uid
                })
            };
            correct_direction && !visited.contains(&portal.uid)
                && visible(client, player.pos, portal.position, 26.0)
        })
        .min_by(|a, b| {
            a.position
                .distance_squared(player.pos)
                .total_cmp(&b.position.distance_squared(player.pos))
        })
}

fn portal_foothold(client: &Client, player: Actor, portal: Portal) -> Option<Vec3<f32>> {
    let terrain = client.state().terrain();
    let origin = portal.position.map(|value| value.floor() as i32);
    let stable_range = common::consts::TELEPORTER_RADIUS - 0.25;
    (-2..=2)
        .flat_map(|x| {
            (-2..=2).flat_map(move |y| (-2..=2).map(move |z| origin + Vec3::new(x, y, z)))
        })
        .filter_map(|foot| {
            let point = foot.as_::<f32>() + Vec3::new(0.5, 0.5, 0.0);
            (portal_floor(&terrain, foot) && point.distance_squared(portal.position) <= stable_range.powi(2))
                .then_some(point)
        })
        .min_by(|a, b| {
            a.distance_squared(player.pos)
                .total_cmp(&b.distance_squared(player.pos))
        })
}

fn portal_approach_input(client: &Client, player: Actor, target: Vec3<f32>) -> Option<gamer::Command> {
    let offset = target.xy() - player.pos.xy();
    let direction = offset.try_normalized()?;
    if offset.magnitude_squared() > 4.0_f32.powi(2) || (player.pos.z - target.z).abs() > 0.8 {
        return None;
    }
    let terrain = client.state().terrain();
    let lateral = Vec2::new(-direction.y, direction.x) * BodyClearance::own(client)?.radius;
    (0..=8).all(|step| {
        let point = player.pos.xy() + offset * (step as f32 / 8.0);
        [-lateral, Vec2::zero(), lateral].into_iter().all(|side| {
            let foot = (point + side).map(|value| value.floor() as i32).with_z(target.z as i32);
            portal_floor(&terrain, foot)
        })
    }).then_some(gamer::Command {
        size: size_of::<gamer::Command>() as u32,
        kind: 1,
        direction: [direction.x.into(), direction.y.into(), 0.0],
        ..Default::default()
    })
}

fn visible(client: &Client, from: Vec3<f32>, to: Vec3<f32>, limit: f32) -> bool {
    let eyes = from + Vec3::unit_z() * 1.5;
    let terrain = client.state().terrain();
    eyes.distance_squared(to) <= limit.powi(2)
        && matches!(
            terrain
                .ray(eyes, to)
                .until(|block| block.is_solid())
                .max_iter(256)
                .cast()
                .1,
            Ok(None)
        )
}

fn alligator_body(body: &comp::Body) -> bool {
    matches!(body, comp::Body::QuadrupedLow(body)
        if body.species == comp::body::quadruped_low::Species::Alligator)
}

fn stock_crossbow(body: comp::Body) -> bool {
    matches!(body, comp::Body::Object(comp::body::object::Body::Crossbow))
}

fn crossbow_muzzle(client: &Client, shooter: Actor, body: comp::Body) -> Option<Vec3<f32>> {
    stock_crossbow(body).then_some(())?;
    projectile_origin(client, shooter, body)
}

fn projectile_origin(client: &Client, shooter: Actor, body: comp::Body) -> Option<Vec3<f32>> {
    let ecs = client.state().ecs();
    let uid = Uid(std::num::NonZeroU64::new(shooter.uid)?);
    let entity = ecs.read_resource::<common::uid::IdMaps>().uid_entity(uid)?;
    let orientation = ecs.read_storage::<comp::Ori>();
    let scale = ecs.read_storage::<comp::Scale>().get(entity).map_or(1.0, |scale| scale.0);
    Some(shooter.pos + body.projectile_offsets(orientation.get(entity)?.look_vec(), scale))
}

fn terrain_covers_actor(terrain: &TerrainGrid, origin: Vec3<f32>, point: Vec3<f32>, height: f32) -> bool {
    [0.5, 0.85].into_iter().all(|factor| {
        let body = point + Vec3::unit_z() * (height * factor);
        let (distance, hit) = terrain.ray(origin, body)
            .until(|block| block.is_solid()).max_iter(128).cast();
        distance + 0.4 < origin.distance(body)
            && hit.is_ok_and(|block| block.is_some_and(|block| block.is_filled() && !block.is_liquid()))
    })
}

fn needs_wide_bypass(body: &comp::Body) -> bool {
    alligator_body(body)
        || matches!(body, comp::Body::BipedSmall(body)
            if matches!(body.species, comp::body::biped_small::Species::Husk
                | comp::body::biped_small::Species::OchreLegoom
                | comp::body::biped_small::Species::PurpleLegoom
                | comp::body::biped_small::Species::RedLegoom))
        || matches!(body, comp::Body::BipedLarge(body)
            if matches!(body.species,
                comp::body::biped_large::Species::Ogre
                    | comp::body::biped_large::Species::Huskbrute))
        || matches!(body, comp::Body::QuadrupedMedium(body)
            if matches!(body.species,
                comp::body::quadruped_medium::Species::Bear
                    | comp::body::quadruped_medium::Species::Snowleopard
                    | comp::body::quadruped_medium::Species::Frostfang))
}

fn navigation_range(wide_bypass: bool) -> f32 {
    if wide_bypass { 54.0 } else { 35.0 }
}

fn navigation_ray(
    client: &Client,
    player: Actor,
    target: Vec3<f32>,
    body: &comp::Body,
    scale: f32,
    limit: f32,
) -> bool {
    let visible_height = (body.height() * scale * 0.6).clamp(0.6, 4.0);
    visible(
        client,
        player.pos,
        target + Vec3::unit_z() * visible_height,
        limit,
    )
}

fn visible_navigation_actor(
    client: &Client,
    player: Actor,
    uid: u64,
    limit: Option<f32>,
) -> Option<Actor> {
    let uid = Uid(std::num::NonZeroU64::new(uid)?);
    let ecs = client.state().ecs();
    let entity = ecs.read_resource::<common::uid::IdMaps>().uid_entity(uid)?;
    let target = actor(ecs, entity).filter(|target| target.alive && target.uid != player.uid)?;
    let bodies = ecs.read_storage::<comp::Body>();
    let scales = ecs.read_storage::<comp::Scale>();
    let body = bodies.get(entity)?;
    let scale = scales.get(entity).map_or(1.0, |scale| scale.0);
    navigation_ray(
        client,
        player,
        target.pos,
        body,
        scale,
        limit.unwrap_or_else(|| navigation_range(needs_wide_bypass(body))),
    )
    .then_some(target)
}

fn visible_navigation_enemies(
    client: &Client,
    player: Actor,
    limit: Option<f32>,
) -> Vec<(Actor, comp::Body)> {
    let ecs = client.state().ecs();
    let entities = ecs.entities();
    let alignments = ecs.read_storage::<comp::Alignment>();
    let bodies = ecs.read_storage::<comp::Body>();
    let scales = ecs.read_storage::<comp::Scale>();
    let positions = ecs.read_storage::<comp::Pos>();
    (&entities, &alignments, &bodies, &positions)
        .join()
        .filter_map(|(entity, alignment, body, position)| {
            let range = limit.unwrap_or_else(|| navigation_range(needs_wide_bypass(body)));
            if !matches!(alignment, comp::Alignment::Enemy)
                || position.0.xy().distance_squared(player.pos.xy()) > range.powi(2)
                || !navigation_ray(
                    client,
                    player,
                    position.0,
                    body,
                    scales.get(entity).map_or(1.0, |scale| scale.0),
                    range,
                )
            {
                return None;
            }
            let enemy = actor(ecs, entity).filter(|actor| actor.alive && actor.uid != player.uid)?;
            Some((enemy, *body))
        })
        .collect()
}

fn lane_clears_other_enemies(
    from: Vec3<f32>,
    to: Vec3<f32>,
    primary: u64,
    enemies: &[(Actor, comp::Body)],
) -> bool {
    const CLEARANCE: f32 = 12.0;
    let step = to - from;
    let length_squared = step.magnitude_squared().max(f32::EPSILON);
    enemies
        .iter()
        .filter(|(enemy, _)| enemy.uid != primary)
        .all(|(enemy, _)| {
            let offset = enemy.pos - from;
            let initial = offset.magnitude();
            let projection = (offset.dot(step) / length_squared).clamp(0.0, 1.0);
            let clearance = (offset - step * projection).magnitude();
            clearance >= initial.min(CLEARANCE)
                && (initial >= CLEARANCE || to.distance(enemy.pos) >= initial + 2.0)
        })
}

#[derive(Clone, Copy)]
struct PrecontactBlock {
    uid: u64,
    visibility_range: f32,
}

#[derive(Default)]
struct PrecontactRoute {
    waypoint: Option<(Vec3<f32>, u64, u64)>,
    preferred_side: f32,
    blocked_enemy: Option<u64>,
}

impl PrecontactRoute {
    fn choose(
        &mut self,
        client: &Client,
        player: Actor,
        approach: Vec2<f32>,
        goal: Vec2<f32>,
        tick: u64,
        preparing_bow: bool,
        trace: &mut Trace,
    ) -> Result<(Option<Vec3<f32>>, Option<PrecontactBlock>)> {
        let enemies = visible_navigation_enemies(client, player, preparing_bow.then_some(54.0));
        if let Some((point, expiry, uid)) = self.waypoint
            && tick < expiry
            && player.pos.distance_squared(point) > 6.25
            && lane_clears_other_enemies(player.pos, point, uid, &enemies)
        {
            return Ok((Some(point), None));
        }
        self.waypoint = None;
        let Some(heading) = (approach - player.pos.xy()).try_normalized() else {
            return Ok((None, None));
        };
        let lateral = Vec2::new(-heading.y, heading.x);
        let nearest = enemies
            .iter()
            .filter_map(|(enemy, body)| {
                let gear_pursuer = preparing_bow && (matches!(body, comp::Body::QuadrupedMedium(body)
                    if body.species == comp::body::quadruped_medium::Species::Wolf)
                    || matches!(body, comp::Body::BipedSmall(body)
                        if matches!(body.species,
                            comp::body::biped_small::Species::GoblinRuffian
                                | comp::body::biped_small::Species::PurpleLegoom)));
                let wide_bypass = needs_wide_bypass(body) || gear_pursuer;
                if preparing_bow
                    && enemy.pos.distance_squared(player.pos) > navigation_range(wide_bypass).powi(2)
                {
                    return None;
                }
                let offset = enemy.pos.xy() - player.pos.xy();
                let ahead = offset.dot(heading);
                let cross = offset.dot(lateral).abs();
                let corridor = if wide_bypass {
                    15.0 + ahead * 0.42
                } else {
                    7.0 + ahead * 0.32
                };
                (ahead > 1.0 && cross <= corridor).then_some((*enemy, *body, offset, wide_bypass))
            })
            .min_by(|a, b| a.2.magnitude_squared().total_cmp(&b.2.magnitude_squared()));
        let Some((enemy, body, enemy_offset, wide_bypass)) = nearest else {
            self.blocked_enemy = None;
            return Ok((None, None));
        };
        let alligator = alligator_body(&body);
        let terrain = client.state().terrain();
        let cover_from = crossbow_muzzle(client, enemy, body)
            .zip(BodyClearance::own(client).map(|body| body.height));
        let mut selected = None;
        let mut best = f32::NEG_INFINITY;
        let mut group_rejections = 0;
        let (sidesteps, minimum_clearance, endpoint_clearance, height_limit) = if wide_bypass {
            ([22.0, 32.0, 42.0], 30.0, 40.0, 10.0)
        } else {
            ([14.0, 20.0, 26.0], 17.0, 24.0, 8.0)
        };
        for side in [-1.0, 1.0] {
            for forward in [10.0, 16.0, 22.0] {
                for sidestep in sidesteps {
                    let estimate =
                        player.pos.xy() + heading * forward + lateral * (side * sidestep);
                    let Some(point) = foothold(client, player.pos.z, estimate) else {
                        continue;
                    };
                    let step = point.xy() - player.pos.xy();
                    let relative = enemy_offset.dot(step) / step.magnitude_squared();
                    let clearance = (step * relative.clamp(0.0, 1.0) - enemy_offset).magnitude();
                    let forward_progress =
                        player.pos.xy().distance(goal) - point.xy().distance(goal);
                    if clearance < minimum_clearance
                        || point.xy().distance(enemy.pos.xy()) < endpoint_clearance
                        || forward_progress <= 1.0
                        || (point.z - player.pos.z).abs() > height_limit
                    {
                        continue;
                    }
                    if !lane_clears_other_enemies(player.pos, point, enemy.uid, &enemies) {
                        group_rejections += 1;
                        continue;
                    }
                    let high_dry_ground = if alligator {
                        let middle = (point + player.pos) * 0.5;
                        if foothold(client, middle.z, middle.xy())
                            .is_none_or(|support| (support.z - middle.z).abs() > 5.0)
                        {
                            continue;
                        }
                        (point.z - enemy.pos.z).clamp(0.0, 14.0) * 0.8
                    } else {
                        0.0
                    };
                    let covered = cover_from.is_some_and(|(muzzle, height)| {
                        terrain_covers_actor(&terrain, muzzle, point, height)
                    });
                    let score = forward_progress + clearance.min(24.0) * 0.4
                        - (point.z - player.pos.z).abs()
                        + high_dry_ground
                        + if covered { 10.0 } else { 0.0 }
                        + if side == self.preferred_side {
                            3.0
                        } else {
                            0.0
                        };
                    if score > best {
                        best = score;
                        selected = Some((point, side, clearance, covered));
                    }
                }
            }
        }
        if let Some((point, side, clearance, covered)) = selected {
            self.waypoint = Some((point, tick + 150, enemy.uid));
            self.preferred_side = side;
            self.blocked_enemy = None;
            trace.add(json!({"type":"native_precontact_detour","server_tick":tick,
                "enemy_uid":enemy.uid,"enemy_body":format!("{body:?}"),"enemy_position":xyz(enemy.pos),
                "position":xyz(point),"estimated_clearance":clearance,"crossbow_cover":covered,
                "group_lane_rejections":group_rejections}))?;
            Ok((Some(point), None))
        } else {
            let visibility_range = navigation_range(wide_bypass);
            if self.blocked_enemy != Some(enemy.uid) {
                self.blocked_enemy = Some(enemy.uid);
                trace.add(json!({"type":"native_precontact_no_safe_lane","server_tick":tick,
                    "enemy_uid":enemy.uid,"enemy_body":format!("{body:?}"),"enemy_position":xyz(enemy.pos),
                    "group_lane_rejections":group_rejections,"visibility_range":visibility_range}))?;
            }
            Ok((None, Some(PrecontactBlock { uid: enemy.uid, visibility_range })))
        }
    }
}

#[derive(Default)]
struct BypassSneak {
    confirmed: bool,
    pending: Option<(u64, bool)>,
    next_entry: u64,
}

impl BypassSneak {
    fn engaged(&self) -> bool {
        self.confirmed || self.pending.is_some()
    }

    fn update(
        &mut self,
        game: &mut NativeGame,
        want_sneak: bool,
        tick: u64,
        trace: &mut Trace,
    ) -> Result<bool> {
        let Some(state) = game.client.current::<comp::CharacterState>() else {
            return Ok(false);
        };
        let sneaking = state.is_stealthy();
        if let Some((requested, expected)) = self.pending {
            if sneaking == expected {
                self.pending = None;
                self.confirmed = sneaking;
                trace.add(json!({"type":"native_bypass_sneak_observed","server_tick":tick,"sneaking":sneaking}))?;
            } else if tick.saturating_sub(requested) >= 12 {
                self.pending = None;
            }
        }
        if !sneaking {
            self.confirmed = false;
        }
        if sneaking != want_sneak
            && self.pending.is_none()
            && (!want_sneak || tick >= self.next_entry)
        {
            game.client.toggle_sneak();
            self.pending = Some((tick, want_sneak));
            if want_sneak {
                self.next_entry = tick + 120;
            }
            trace.add(json!({"type":"native_bypass_sneak_requested","server_tick":tick,"sneaking":want_sneak}))?;
        }
        Ok(!want_sneak && (sneaking || self.pending.is_some()))
    }
}

fn safe_sneak_bypass(game: &NativeGame, player: Actor, sample: Authority, enemy: u64) -> bool {
    player.alive
        && player.grounded
        && !player.attacking
        && sample
            .player
            .is_some_and(|actual| actual.uid == player.uid && actual.grounded && !actual.attacking)
        && game
            .recent_threat
            .as_ref()
            .is_none_or(|threat| sample.tick.saturating_sub(threat.tick) > 120)
        && visible_navigation_actor(&game.client, player, enemy, None).is_some_and(|actor| {
            player.pos.xy().distance_squared(actor.pos.xy()) > 22.0_f32.powi(2)
        })
}

#[derive(Default)]
struct VisibleHostileCosts {
    observed: std::collections::BTreeMap<u64, (u64, u8)>,
    active: Vec<HostileCost>,
}

struct HostileCost {
    uid: u64,
    position: Vec2<f32>,
    expires: u64,
    own_hit: bool,
}

impl VisibleHostileCosts {
    fn expire(&mut self, tick: u64) -> bool {
        self.observed
            .retain(|_, (seen, _)| tick.saturating_sub(*seen) < 720);
        let before = self.active.len();
        self.active.retain(|cost| tick < cost.expires);
        before != self.active.len()
    }

    fn observe(
        &mut self,
        game: &NativeGame,
        player: Actor,
        uid: u64,
        tick: u64,
        trace: &mut Trace,
    ) -> Result<bool> {
        if self.active.len() >= 8 || self.active.iter().any(|cost| cost.uid == uid) {
            return Ok(false);
        }
        let Some(actor) = visible_navigation_actor(&game.client, player, uid, None) else {
            return Ok(false);
        };
        if self.observed.len() >= 16 && !self.observed.contains_key(&uid) {
            return Ok(false);
        }
        let observation = self
            .observed
            .entry(uid)
            .or_insert((tick.saturating_sub(90), 0));
        if observation.1 != 0 && tick.saturating_sub(observation.0) < 90 {
            return Ok(false);
        }
        observation.0 = tick;
        observation.1 += 1;
        if observation.1 < 3 {
            return Ok(false);
        }
        self.observed.remove(&uid);
        let expires = tick + 2400;
        self.active.push(HostileCost {
            uid,
            position: actor.pos.xy(),
            expires,
            own_hit: false,
        });
        trace.add(
            json!({"type":"native_visible_hostile_cost","server_tick":tick,
            "enemy_uid":uid,"observed_position":xyz(actor.pos),"expires_server_tick":expires,
            "distinct_observations":3}),
        )?;
        Ok(true)
    }

    fn observe_own_hit(
        &mut self,
        game: &NativeGame,
        player: Actor,
        tick: u64,
        trace: &mut Trace,
    ) -> Result<bool> {
        let Some(threat) = game
            .recent_threat
            .as_ref()
            .filter(|threat| threat.amount < 0.0 && tick.saturating_sub(threat.tick) <= 27)
        else {
            return Ok(false);
        };
        if self
            .active
            .iter()
            .any(|cost| cost.uid == threat.attacker && cost.own_hit)
        {
            return Ok(false);
        }
        let Some(attacker) = visible_navigation_actor(&game.client, player, threat.attacker, None)
        else {
            return Ok(false);
        };
        self.active.retain(|cost| cost.uid != attacker.uid);
        if self.active.len() >= 8 {
            if let Some(index) = self.active.iter().position(|cost| !cost.own_hit) {
                self.active.remove(index);
            } else {
                return Ok(false);
            }
        }
        let expires = tick + 2400;
        self.active.push(HostileCost {
            uid: attacker.uid,
            position: attacker.pos.xy(),
            expires,
            own_hit: true,
        });
        trace.add(json!({"type":"native_own_damage_hostile_cost","server_tick":tick,"enemy_uid":attacker.uid,
            "own_damage_tick":threat.tick,"own_damage":threat.amount,
            "observed_position":xyz(attacker.pos),"expires_server_tick":expires}))?;
        Ok(true)
    }
}

fn observed_overland_leg(
    client: &Client,
    opts: &Options,
    planner: &mut overland::OverlandRoute,
    player: Actor,
    destination: Vec2<f32>,
    tick: u64,
    deaths: &[Vec2<f32>],
    hostiles: &VisibleHostileCosts,
    preferred_elevation: Option<f32>,
    trace: &mut Trace,
) -> Result<Vec2<f32>> {
    let costs = deaths
        .iter()
        .copied()
        .chain(hostiles.active.iter().map(|cost| cost.position))
        .collect::<Vec<_>>();
    if opts.replay_observed_path
        && let Some((point, index, changed)) = planner.recorded_step(
            player.pos.xy(), destination, tick, opts.recorded_path(destination), &costs,
        )
    {
        if changed {
            trace.add(json!({"type":"native_recorded_path_step","server_tick":tick,"index":index,
                "point":[point.x,point.y],"destination":[destination.x,destination.y],
                "authoritative_start":xyz(player.pos)}))?;
        }
        return Ok(point);
    }
    let observed = opts.observed_chunks(&destination);
    let (leg, planned) = planner.aim(
        client.world_data(),
        player.pos.xy(),
        destination,
        tick,
        &costs,
        &observed,
        preferred_elevation,
    );
    if let Some((length, revisited_chunk)) = planned {
        let own_hits = hostiles.active.iter().filter(|cost| cost.own_hit).count();
        trace.add(json!({"type":"native_overland_planned","server_tick":tick,
            "chunk_legs":length,"own_death_hazards":deaths.len(),
            "visible_hostile_costs":hostiles.active.len() - own_hits,"own_damage_hostile_costs":own_hits,
            "preferred_elevation":preferred_elevation,
            "observed_route_chunks":observed.len(),"revisited_chunk":revisited_chunk,
            "destination":[destination.x,destination.y]}))?;
    }
    Ok(leg)
}

#[derive(Default)]
struct EscapeRoute {
    target: Option<(u64, Vec3<f32>)>,
    disengaging: Option<u64>,
    precontact: Option<PrecontactBlock>,
    lane: usize,
}

#[derive(Default)]
struct EscapeRoll {
    next_request: u64,
    pending: Option<(u64, u64, u64)>,
}

impl EscapeRoll {
    fn begin(
        &mut self,
        game: &mut NativeGame,
        sample: Authority,
        enemy: u64,
        action: u64,
        heading: Vec2<f32>,
    ) -> bool {
        if sample.tick < self.next_request || self.pending.is_some() {
            return false;
        }
        let Some(player) = game
            .player()
            .filter(|player| player.alive && player.grounded)
        else {
            return false;
        };
        let Some(attacker) = visible_navigation_actor(&game.client, player, enemy, Some(9.0))
            .filter(|actor| actor.attacking)
        else {
            return false;
        };
        // Stock idle/wield roll costs 10 energy and requires ground contact.
        // Reserve a little energy and only roll along the already leased move.
        let facing_away = (player.pos.xy() - attacker.pos.xy()).dot(heading) > 0.0;
        let stock_ready = matches!(
            game.client.current::<comp::CharacterState>(),
            Some(comp::CharacterState::Idle(_) | comp::CharacterState::Wielding(_))
        ) && game
            .client
            .current::<comp::Energy>()
            .is_some_and(|energy| energy.current() >= 18.0);
        let supported = foothold(&game.client, player.pos.z, player.pos.xy() + heading * 3.5)
            .is_some_and(|point| (point.z - player.pos.z).abs() < 1.5);
        if !facing_away || !stock_ready || !supported {
            return false;
        }
        game.client
            .handle_input(comp::InputKind::Roll, true, None, None);
        self.next_request = sample.tick + 45;
        self.pending = Some((sample.tick, enemy, action));
        true
    }

    fn observe(
        &mut self,
        game: &NativeGame,
        tick: u64,
        escape_enemy: Option<u64>,
        trace: &mut Trace,
    ) -> Result<()> {
        let Some((requested, enemy, action)) = self.pending else {
            return Ok(());
        };
        if escape_enemy == Some(enemy)
            && tick > requested
            && matches!(
                game.client.current::<comp::CharacterState>(),
                Some(comp::CharacterState::Roll(_))
            )
        {
            trace.add(
                json!({"type":"native_escape_roll_observed","server_tick":tick,"action_id":action,
                "attacker_uid":enemy,"position":game.player().map(|actor|xyz(actor.pos)),
                "energy":game.client.current::<comp::Energy>().map(|energy|energy.current())}),
            )?;
            self.pending = None;
        } else if tick.saturating_sub(requested) >= 18 {
            self.pending = None;
        }
        Ok(())
    }
}

impl EscapeRoute {
    fn choose(
        &mut self,
        game: &NativeGame,
        player: Actor,
        sample: Authority,
        cultist_hit: Option<NativeThreat>,
        approaching_cultist: Option<u64>,
        preserve_elevation: bool,
        trace: &mut Trace,
    ) -> Result<Option<Vec3<f32>>> {
        let cultist_withdrawal = cultist_hit.is_some() || approaching_cultist.is_some();
        let threat = cultist_hit.or_else(|| {
            game.recent_threat
                .filter(|threat| sample.tick.saturating_sub(threat.tick) <= 120)
        });
        let Some(uid) = cultist_hit.map(|threat| threat.attacker).or(approaching_cultist)
            .or_else(|| threat.map(|threat| threat.attacker)).or(self.disengaging)
        else {
            self.target = None;
            self.precontact = None;
            return Ok(None);
        };
        let enemies = visible_navigation_enemies(&game.client, player, Some(32.0));
        let crossbow_hit = game.recent_projectile_hit.is_some_and(|hit| {
            hit.attacker == uid && sample.tick.saturating_sub(hit.tick) <= 120
                && enemies.iter().any(|(actor, body)| actor.uid == uid && stock_crossbow(*body))
        });
        let uid = if crossbow_hit && !cultist_withdrawal {
            self.disengaging.filter(|previous| {
                enemies.iter().any(|(actor, body)| {
                    actor.uid == *previous && !stock_crossbow(*body)
                        && actor.pos.distance_squared(player.pos) <= 12.0_f32.powi(2)
                })
            }).unwrap_or(uid)
        } else {
            uid
        };
        let precontact_range = self.precontact
            .filter(|observed| observed.uid == uid)
            .map(|observed| observed.visibility_range);
        let escape_range = precontact_range.unwrap_or(32.0);
        let Some(attacker) = visible_navigation_actor(&game.client, player, uid, precontact_range)
            .filter(|actor| actor.pos.xy().distance_squared(player.pos.xy()) <= escape_range.powi(2))
        else {
            self.target = None;
            self.disengaging = None;
            self.precontact = None;
            return Ok(None);
        };
        self.disengaging = Some(attacker.uid);
        let separation = attacker.pos.xy().distance(player.pos.xy());
        let supported = |target| {
            !cultist_withdrawal || supported_cultist_withdrawal(&game.client, player.pos, target)
        };
        if let Some((uid, target)) = self.target
            && uid == attacker.uid
            && target.distance_squared(player.pos) > 6.25
            && target.xy().distance(attacker.pos.xy()) > separation + 1.0
            && lane_clears_other_enemies(player.pos, target, attacker.uid, &enemies)
            && supported(target)
        {
            return Ok(Some(target));
        }
        self.target = None;
        let away = (player.pos.xy() - attacker.pos.xy()).try_normalized();
        let overlap = away.is_none();
        if overlap && !player.grounded {
            return Ok(None);
        }
        let away = away.unwrap_or_else(Vec2::unit_x);
        const STEERING: [f32; 7] = [0.0, 38.0, -38.0, 60.0, -60.0, 76.0, -76.0];
        const OVERLAP_STEERING: [f32; 8] = [0.0, 45.0, 90.0, 135.0, 180.0, 225.0, 270.0, 315.0];
        let headings = if overlap {
            OVERLAP_STEERING.as_slice()
        } else {
            STEERING.as_slice()
        };
        let distances = if overlap || cultist_withdrawal {
            [9.0, 6.0, 4.5]
        } else {
            [20.0, 14.0, 8.0]
        };
        let terrain = game.client.state().terrain();
        let crossbow = enemies.iter().filter(|(_, body)| stock_crossbow(*body))
            .min_by(|(left, _), (right, _)| {
                player.pos.distance_squared(left.pos).total_cmp(&player.pos.distance_squared(right.pos))
            })
            .and_then(|(crossbow, body)| {
                crossbow_muzzle(&game.client, *crossbow, *body).map(|muzzle| (crossbow.uid, muzzle))
            });
        let recent_shooter = game.recent_projectile_hit.filter(|hit| sample.tick.saturating_sub(hit.tick) <= 90)
            .and_then(|hit| enemies.iter().find(|(enemy, _)| enemy.uid == hit.attacker))
            .and_then(|(enemy, body)| projectile_origin(&game.client, *enemy, *body).map(|origin| (enemy.uid, origin)));
        let cover_origin = recent_shooter.or(crossbow).or_else(|| {
            (cultist_withdrawal || preserve_elevation).then_some(())?;
            let (enemy, body) = enemies.iter().find(|(enemy, _)| enemy.uid == attacker.uid)?;
            Some((enemy.uid, enemy.pos + Vec3::unit_z() * (body.height() * 0.8).clamp(0.6, 5.0)))
        });
        let cover_from = cover_origin.zip(BodyClearance::own(&game.client).map(|body| body.height));
        let mut group_rejections = 0;
        let mut selected = None;
        'headings: for n in 0..headings.len() {
            let angle = headings[(self.lane + n) % headings.len()];
            let (sine, cosine) = angle.to_radians().sin_cos();
            let direction = away * cosine + Vec2::new(-away.y, away.x) * sine;
            for distance in distances {
                let near = player.pos.xy() + direction * distance;
                let target = foothold(&game.client, player.pos.z, near);
                if let Some(target) = target
                    && target.xy().distance(attacker.pos.xy()) >= separation + 4.0
                    && supported(target)
                {
                    if !lane_clears_other_enemies(player.pos, target, attacker.uid, &enemies) {
                        group_rejections += 1;
                        continue;
                    }
                    let covered = cover_from.is_some_and(|((_, muzzle), height)| {
                        terrain_covers_actor(&terrain, muzzle, target, height)
                    });
                    let upper_ground = preserve_elevation && target.z + 5.0 >= player.pos.z;
                    let rank = (covered, upper_ground);
                    if selected.is_none_or(|(_, selected_rank)| rank > selected_rank) {
                        selected = Some((target, rank));
                    }
                    if (covered || cover_from.is_none()) && (!preserve_elevation || upper_ground) {
                        break 'headings;
                    }
                }
            }
        }
        let Some((target, (covered, upper_ground))) = selected else {
            return Ok(None);
        };
        self.target = Some((attacker.uid, target));
        trace.add(json!({"type":"native_escape_waypoint","server_tick":sample.tick,
            "attacker_uid":attacker.uid,"own_damage_tick":threat.map(|threat|threat.tick),
            "own_damage_attacker_uid":threat.map(|threat|threat.attacker),
            "own_damage":threat.map(|threat|threat.amount),"visible_separation":separation,
            "precontact_visibility_range":precontact_range,
            "cultist_withdrawal":cultist_withdrawal,
            "approaching_cultist":approaching_cultist,
            "own_damage_cause":threat.and_then(|threat|threat.cause).map(|cause|format!("{cause:?}")),
            "overlapping_positions":overlap,
            "crossbow_uid":crossbow.map(|(uid, _)| uid),"crossbow_cover":covered && cover_origin == crossbow,
            "recent_shooter_uid":recent_shooter.map(|(uid, _)| uid),
            "cover_enemy_uid":cover_from.map(|((uid, _), _)| uid),"enemy_line_blocked":covered,
            "upper_ground_target":upper_ground,
            "attacker_position":xyz(attacker.pos),"position":xyz(target),
            "group_lane_rejections":group_rejections}))?;
        Ok(Some(target))
    }

    fn reject(&mut self) {
        self.target = None;
        self.lane = (self.lane + 1) % 7;
    }
}

fn respawn(
    game: &mut NativeGame,
    player: Actor,
    ticks: u64,
    trace: &mut Trace,
) -> Result<(u64, bool)> {
    let before = game.authority()?;
    if !game.client.respawn() {
        return Ok((0, false));
    }
    trace.add(
        json!({"type":"native_respawn_requested","server_tick":before.tick,"uid":player.uid,
        "death_position":xyz(player.pos)}),
    )?;
    for used in 1..=ticks {
        game.tick(comp::ControllerInputs::default())?;
        let sample = game.authority()?;
        if let Some(actual) = sample
            .player
            .filter(|actual| actual.uid == player.uid && actual.alive)
            && sample.tick > before.tick
            && game
                .player()
                .is_some_and(|actor| actor.uid == actual.uid && actor.alive)
        {
            trace.add(
                json!({"type":"native_respawn_confirmed","server_tick":sample.tick,"uid":actual.uid,
                "position":xyz(actual.pos),"health":actual.health,"alive":actual.alive}),
            )?;
            return Ok((used, true));
        }
    }
    Ok((ticks, false))
}

#[derive(Clone, Copy)]
struct CheckpointProgress {
    waypoint: Option<Vec3<f32>>,
    goal: Vec2<f32>,
}

impl CheckpointProgress {
    fn allows(self, candidate: Vec3<f32>, margin: f32) -> bool {
        self.waypoint.is_none_or(|previous| {
            candidate.xy().distance(self.goal) <= previous.xy().distance(self.goal) + margin
        })
    }
}

fn visible_campfire(
    client: &Client,
    player: Actor,
    checked: &std::collections::HashSet<u64>,
    range: f32,
    eligible: impl Fn(Vec3<f32>) -> bool,
) -> Option<(u64, Vec3<f32>)> {
    let ecs = client.state().ecs();
    let bodies = ecs.read_storage::<comp::Body>();
    let positions = ecs.read_storage::<comp::Pos>();
    let ids = ecs.read_storage::<Uid>();
    (&bodies, &positions, &ids)
        .join()
        .filter_map(|(body, pos, uid)| {
            let distance = pos.0.distance_squared(player.pos);
            (body.is_campfire()
                && distance <= range.powi(2)
                && !checked.contains(&uid.0.get())
                && eligible(pos.0)
                && visible(
                    client,
                    player.pos,
                    pos.0 + Vec3::unit_z() * 0.7,
                    range,
                ))
            .then_some((distance, uid.0.get(), pos.0))
        })
        .min_by(|a, b| a.0.total_cmp(&b.0))
        .map(|(_, uid, pos)| (uid, pos))
}

fn campfire_foothold(
    client: &Client,
    player: Actor,
    campfire: Vec3<f32>,
    progress: CheckpointProgress,
) -> Option<Vec3<f32>> {
    let near_side = (player.pos.xy() - campfire.xy())
        .try_normalized()
        .unwrap_or(Vec2::unit_x());
    let lateral = Vec2::new(-near_side.y, near_side.x);
    [near_side, lateral, -lateral, -near_side]
        .into_iter()
        .filter_map(|side| foothold(client, campfire.z, campfire.xy() + side * 2.0))
        .filter(|pos| {
            pos.distance_squared(campfire) <= 3.0_f32.powi(2) && progress.allows(*pos, 0.0)
        })
        .min_by(|a, b| {
            a.distance_squared(player.pos)
                .total_cmp(&b.distance_squared(player.pos))
        })
}

fn set_checkpoint(
    game: &mut NativeGame,
    player: Actor,
    fire: u64,
    campfire: Vec3<f32>,
    progress: CheckpointProgress,
    ticks: u64,
    trace: &mut Trace,
) -> Result<(u64, Option<Vec3<f32>>)> {
    use veloren_client::{Event, UserNotification};
    let area_squared = common::consts::MAX_WAYPOINT_RANGE.powi(2);
    let mut used = 0;
    let mut requested = None;
    let mut confirmed = None;
    let mut notified = false;
    let mut previous_health = None;
    for index in 0..ticks {
        if index == 4 {
            let before = game.authority()?;
            let Some(actual) = before.player.filter(|actual| {
                actual.uid == player.uid
                    && actual.alive
                    && actual.grounded
                    && actual.pos.distance_squared(campfire) <= area_squared
            }) else {
                break;
            };
            let current_progress = CheckpointProgress {
                waypoint: before.waypoint.or(progress.waypoint),
                ..progress
            };
            if !current_progress.allows(actual.pos, 0.0) {
                trace.add(json!({"type":"native_waypoint_regression_prevented","server_tick":before.tick,
                    "uid":actual.uid,"campfire_uid":fire,"candidate_position":xyz(actual.pos),
                    "existing_waypoint":current_progress.waypoint.map(xyz),"goal":[progress.goal.x,progress.goal.y]}))?;
                break;
            }
            requested = Some(before);
            game.client.toggle_sit();
            trace.add(
                json!({"type":"native_waypoint_requested","server_tick":before.tick,
                "uid":player.uid,"campfire_uid":fire,"campfire_position":xyz(campfire),
                "previous_waypoint":before.waypoint.map(xyz),"progress_baseline":current_progress.waypoint.map(xyz)}),
            )?;
        }
        let events = game.tick(comp::ControllerInputs::default())?;
        used += 1;
        let Some(before) = requested else {
            continue;
        };
        notified |= events.iter().any(|event| {
            matches!(
                event,
                Event::Notification(UserNotification::WaypointUpdated)
            )
        });
        let sample = game.authority()?;
        let Some(actual) = sample
            .player
            .filter(|actual| actual.alive && actual.uid == player.uid)
        else {
            break;
        };
        let hp_dropped = previous_health.is_some_and(|health| actual.health + 0.01 < health);
        previous_health = Some(actual.health);
        if confirmed.is_none()
            && sample.tick > before.tick
            && actual.grounded
            && let Some(position) = sample.waypoint.filter(|position| {
                Some(*position) != before.waypoint
                    && position.distance_squared(campfire) <= area_squared
                    && position.distance_squared(actual.pos) <= 1.0
            })
        {
            confirmed = Some((position, sample.tick, actual.health));
        }
        if hp_dropped
            || game
                .recent_threat
                .as_ref()
                .is_some_and(|threat| threat.tick > before.tick)
            || healing_threat(&game.client, player).is_some()
        {
            break;
        }
        if let Some((_, tick, _)) = confirmed {
            if sample.tick >= tick + 2 {
                let can_rest = ticks > 35 && actual.grounded && actual.pos.distance_squared(campfire) <= area_squared
                    && game.client.current::<comp::CharacterState>().is_some_and(|state| state.is_sitting());
                // The native waypoint has already confirmed this seated rest.
                if RecoveryMode::choose(can_rest, actual.health >= 92.0, false, true) == RecoveryMode::Resume {
                    break;
                }
            }
        } else if used >= 35 {
            // A long rest is permitted only after a real native checkpoint.
            break;
        }
    }
    if let Some((position, tick, health)) = confirmed {
        trace.add(
            json!({"type":"native_waypoint_updated","server_tick":tick,"uid":player.uid,
            "position":xyz(position),"campfire_uid":fire,"stock_notification_observed":notified}),
        )?;
        let sample = game.authority()?;
        if let Some(actual) = sample.player.filter(|actual| {
            actual.uid == player.uid
                && actual.alive
                && actual.pos.distance_squared(campfire) <= area_squared
                && actual.health > health
        }) {
            trace.add(json!({"type":"native_campfire_health_gain","server_tick":sample.tick,
                    "uid":player.uid,"campfire_uid":fire,"health_before":health,"health_after":actual.health}))?;
        }
    }
    if game
        .client
        .current::<comp::CharacterState>()
        .is_some_and(|state| state.is_sitting())
    {
        game.client.toggle_sit();
    }
    Ok((used, confirmed.map(|(position, _, _)| position)))
}

#[derive(Clone, Copy, Default)]
pub(super) struct PortalAuthority {
    nearby_uid: Option<u64>,
    charging_uid: Option<u64>,
    aggro: bool,
}

pub(super) fn observe_native_portal(ecs: &specs::World, player: specs::Entity) -> PortalAuthority {
    let positions = ecs.read_storage::<comp::Pos>();
    let ids = ecs.read_storage::<Uid>();
    let objects = ecs.read_storage::<Object>();
    let charging_uid = ecs.read_storage::<comp::Teleporting>().get(player)
        .and_then(|charging| ids.get(charging.portal)).map(|uid| uid.0.get());
    let Some(position) = positions.get(player).map(|position| position.0) else {
        return PortalAuthority { charging_uid, ..Default::default() };
    };
    let spatial = ecs.read_resource::<common::CachedSpatialGrid>();
    let nearby = spatial.0.in_circle_aabr(position.xy(), common::consts::TELEPORTER_RADIUS)
        .filter_map(|entity| {
            let Object::Portal { requires_no_aggro, .. } = objects.get(entity)? else { return None; };
            let distance = positions.get(entity)?.0.distance_squared(position);
            (distance <= common::consts::TELEPORTER_RADIUS.powi(2))
                .then_some((ids.get(entity)?.0.get(), *requires_no_aggro, distance))
        }).min_by(|left, right| left.2.total_cmp(&right.2));
    let aggro = nearby.is_some_and(|(_, requires_no_aggro, _)| requires_no_aggro) && {
        // This is the same read-only target predicate and search radius used by the stock portal system.
        let agents = ecs.read_storage::<comp::Agent>();
        spatial.0.in_circle_aabr(position.xy(), 200.0).any(|entity| {
            agents.get(entity).is_some_and(|agent| {
                agent.target.is_some_and(|target| target.target == player && target.aggro_on)
            })
        })
    };
    PortalAuthority { nearby_uid: nearby.map(|(uid, _, _)| uid), charging_uid, aggro }
}

struct PortalArrival {
    position: Vec3<f32>,
    outcome: Vec3<f32>,
}

struct SurfaceExit {
    from: Vec3<f32>,
    to: Vec3<f32>,
    sampled_ground_tick: Option<u64>,
    grounded_samples: u8,
}

impl SurfaceExit {
    fn grounded_inside(&mut self, tick: u64, player: Actor, radius: f32) -> bool {
        if !player.alive
            || !player.grounded
            || player.pos.z < self.from.z + 80.0
            || player.pos.xy().distance_squared(self.to.xy()) > radius.powi(2)
        {
            self.sampled_ground_tick = None;
            self.grounded_samples = 0;
            return false;
        }
        self.grounded_samples = if self.sampled_ground_tick == Some(tick.saturating_sub(1)) {
            self.grounded_samples + 1
        } else {
            1
        };
        self.sampled_ground_tick = Some(tick);
        self.grounded_samples >= 3
    }
}

fn take_portal(
    game: &mut NativeGame,
    player: Actor,
    portal: Portal,
    ticks: u64,
    trace: &mut Trace,
) -> Result<(u64, Option<PortalArrival>, Option<&'static str>)> {
    let begin = game.authority()?;
    if portal.requires_no_aggro && begin.portal.nearby_uid == Some(portal.uid) && begin.portal.aggro {
        trace.add(json!({"type":"native_portal_denied","server_tick":begin.tick,"portal_uid":portal.uid,
            "uid":player.uid,"reason":"native_aggro","elapsed_client_ticks":0,"charging_observed":false}))?;
        return Ok((0, None, Some("native_aggro")));
    }
    game.client.activate_portal(portal.entity);
    trace.add(
        json!({"type":"native_portal_requested","server_tick":begin.tick,"uid":player.uid,
        "portal_uid":portal.uid,"position":xyz(portal.position)}),
    )?;
    let mut observed_destination = None;
    let mut last_charging_tick = None;
    for used in 1..=ticks {
        let events = game.tick(comp::ControllerInputs::default())?;
        for event in events {
            if let veloren_client::Event::Outcome(Outcome::TeleportedByPortal { pos }) = event
                && pos.distance_squared(portal.destination) <= 16.0
            {
                observed_destination = Some(pos);
            }
        }
        let sample = game.authority()?;
        if let Some(destination) = observed_destination {
            if let Some(actual) = sample.player.filter(|actual| {
                actual.uid == player.uid
                    && actual.alive
                    && sample.tick > begin.tick
                    && actual.pos.distance_squared(player.pos) > 100.0
                    && actual.pos.distance_squared(destination) <= 16.0
            }) {
                trace.add(json!({"type":"native_portal_transition","server_tick":sample.tick,"uid":player.uid,
                    "portal_uid":portal.uid,"from":xyz(player.pos),"to":xyz(actual.pos),"outcome":xyz(destination)}))?;
                return Ok((
                    used,
                    Some(PortalArrival {
                        position: actual.pos,
                        outcome: destination,
                    }),
                    None,
                ));
            }
        }
        let reached_destination = sample.player.is_some_and(|actual| actual.uid == player.uid && actual.alive
            && actual.pos.distance_squared(player.pos) > 100.0
            && actual.pos.distance_squared(portal.destination) <= 16.0);
        if reached_destination {
            // The server can apply the teleport before the client's native Outcome arrives.
            continue;
        }
        if !sample.player.is_some_and(|actual| {
            actual.uid == player.uid && actual.alive
                && actual.health >= player.health.min(begin.player.map_or(player.health, |own| own.health))
                && actual.pos.distance_squared(portal.position) <= common::consts::TELEPORTER_RADIUS.powi(2)
        }) {
            trace.add(json!({"type":"native_portal_interrupted","server_tick":sample.tick,
                "portal_uid":portal.uid,"elapsed_client_ticks":used}))?;
            return Ok((used, None, Some("native_interrupted")));
        }
        if sample.portal.charging_uid == Some(portal.uid) {
            if last_charging_tick.is_none() {
                trace.add(json!({"type":"native_portal_charge_observed","server_tick":sample.tick,
                    "portal_uid":portal.uid,"uid":player.uid,"elapsed_client_ticks":used}))?;
            }
            last_charging_tick = Some(sample.tick);
        }
        let matching_portal = sample.portal.nearby_uid == Some(portal.uid);
        let denied = if matching_portal && portal.requires_no_aggro && sample.portal.aggro {
            Some("native_aggro")
        } else if matching_portal && last_charging_tick.is_some_and(|tick| sample.tick >= tick + 4) {
            Some("native_charge_cancelled")
        } else if matching_portal && last_charging_tick.is_none() && sample.tick.saturating_sub(begin.tick) >= 9 {
            Some("native_charge_not_started")
        } else {
            None
        };
        if let Some(reason) = denied {
            trace.add(json!({"type":"native_portal_denied","server_tick":sample.tick,"portal_uid":portal.uid,
                "uid":player.uid,"reason":reason,"elapsed_client_ticks":used,
                "charging_observed":last_charging_tick.is_some()}))?;
            return Ok((used, None, Some(reason)));
        }
    }
    Ok((ticks, None, None))
}

struct Exploration {
    visited: std::collections::HashSet<(i32, i32, i32)>,
    target: Option<Vec3<f32>>,
    floor_steps: std::collections::VecDeque<Vec3<f32>>,
    floor_recovery: Option<DungeonFloorRecovery>,
    attempted_floor_recovery: std::collections::HashSet<Vec3<i32>>,
    last_floor_refresh: Option<(u64, Vec3<f32>)>,
}

fn advance_connected_steps(steps: &mut std::collections::VecDeque<Vec3<f32>>, player: Actor) -> usize {
    let reached = steps.iter().take(7).enumerate().filter(|(_, step)| {
        player.grounded && player.pos.distance_squared(**step) <= 0.9_f32.powi(2)
            && (player.pos.z - step.z).abs() <= 0.55
    }).map(|(index, _)| index + 1).last().unwrap_or(0);
    steps.drain(..reached);
    reached
}

#[derive(Clone, Copy)]
struct DungeonFloorRecovery {
    point: Vec3<f32>,
    started_at: u64,
    jump: bool,
}

fn cultist_passage_focus(position: Vec2<f32>, center: Vec2<f32>, room: Vec2<f32>) -> Vec2<f32> {
    let passage = (room - center).normalized();
    let offset = position - center;
    let radius = offset.magnitude();
    let Some(radial) = offset.try_normalized() else {
        return center + passage * 19.0;
    };
    if radius < 16.0 {
        return center + radial * 19.0;
    }
    if radial.dot(passage) >= 0.94 {
        return room;
    }
    // Stay on the first-tier ring while turning toward the diagonal passage.
    let tangent = Vec2::new(-radial.y, radial.x);
    center + (radial * 0.866_025_4 + tangent * (0.5 * tangent.dot(passage).signum())) * 19.0
}

#[derive(Clone, Copy)]
struct CultistDrop {
    lip: Vec3<f32>,
    landing: Vec3<f32>,
    requires_glider: bool,
    alternate_rim: bool,
}

#[derive(Default)]
struct CultistDescent {
    lowest: Option<(f32, u64)>,
    next_survey: u64,
    last_survey_tick: Option<u64>,
    closest_survey_band: Option<u8>,
    survey_candidate: Option<(CultistDrop, u64)>,
    approach: Option<(CultistDrop, u64)>,
    attempted: bool,
    launched: bool,
}

#[derive(Default)]
struct CultistDropSurvey {
    candidate: Option<CultistDrop>,
    visible_openings: usize,
    open_drops: usize,
    supported_drops: usize,
    open_at_depth_limit: usize,
    deep_opening: Option<Vec3<f32>>,
    unsupported_landing: usize,
    blocked_shaft: usize,
    blocked_rim: usize,
    alternate_rim_routes: usize,
    unreachable_lip: usize,
    glider_unavailable: usize,
    first_rejected_landing: Option<Vec3<f32>>,
    wider_visible_openings: usize,
    wider_open_drops: usize,
    wider_opening: Option<Vec3<f32>>,
}

#[derive(Clone, Copy)]
pub(super) struct BodyClearance {
    radius: f32,
    height: f32,
}

impl BodyClearance {
    pub(super) fn own(client: &Client) -> Option<Self> {
        let body = client.current::<comp::Body>()?;
        let scale = client.current::<comp::Scale>().map_or(1.0, |scale| scale.0);
        let radius = body.max_radius() * scale;
        let height = body.height() * scale;
        (radius.is_finite() && height.is_finite()
            && radius > 0.0 && radius <= 4.0 && height > 0.0 && height <= 4.0)
            .then_some(Self { radius, height })
    }

    fn columns(self, center: Vec2<f32>) -> impl Iterator<Item = Vec2<i32>> {
        let radius = Vec2::broadcast(self.radius);
        let minimum = (center - radius).map(|value| value.floor() as i32);
        let maximum = (center + radius).map(|value| value.floor() as i32);
        (minimum.x..=maximum.x).flat_map(move |x| {
            (minimum.y..=maximum.y).filter_map(move |y| {
                let cell = Vec2::new(x, y);
                let nearest = center.map2(cell.as_::<f32>(), |center, lower| {
                    center.clamp(lower, lower + 1.0)
                });
                (nearest.distance_squared(center) <= self.radius.powi(2)).then_some(cell)
            })
        })
    }

    pub(super) fn clear(self, terrain: &TerrainGrid, center: Vec2<f32>, low: i32, top: i32) -> bool {
        let high = top + self.height.ceil() as i32 - 1;
        self.columns(center).all(|cell| (low..=high).all(|height| dry_air(terrain, cell.with_z(height))))
    }

    fn supported_walk(self, terrain: &TerrainGrid, from: Vec3<f32>, to: Vec3<f32>) -> bool {
        if (from.z - to.z).abs() > 0.65 {
            return false;
        }
        let foot = to.z as i32;
        let steps = (from.xy().distance(to.xy()) * 2.0).ceil().max(12.0).min(64.0) as u32;
        (0..=steps).all(|step| {
            let xy = from.xy() + (to.xy() - from.xy()) * (step as f32 / steps as f32);
            self.clear(terrain, xy, foot, foot)
                && self.columns(xy).any(|column| dry_floor(terrain, column.with_z(foot)))
        })
    }
}

fn dry_air(terrain: &TerrainGrid, point: Vec3<i32>) -> bool {
    terrain
        .get(point)
        .is_ok_and(|block| !block.is_solid() && !block.is_liquid())
}

pub(super) fn dry_floor(terrain: &TerrainGrid, foot: Vec3<i32>) -> bool {
    terrain.get(foot - Vec3::unit_z()).is_ok_and(|block| {
        block.is_solid() && block.is_filled() && !block.is_liquid()
    })
}

fn cultist_drop_approach(
    terrain: &TerrainGrid,
    from: Vec3<f32>,
    lip: Vec3<f32>,
    body: BodyClearance,
) -> bool {
    if from.distance_squared(lip) > 14.0_f32.powi(2) || (from.z - lip.z).abs() > 0.65 {
        return false;
    }
    (0..=24).all(|step| {
        let center = from.xy() + (lip.xy() - from.xy()) * (step as f32 / 24.0);
        let height = lip.z as i32;
        let point = center.map(|value| value.floor() as i32).with_z(height);
        dry_floor(terrain, point) && body.clear(terrain, center, height, height)
    })
}

fn supported_cultist_withdrawal(client: &Client, from: Vec3<f32>, target: Vec3<f32>) -> bool {
    let Some(body) = BodyClearance::own(client) else {
        return false;
    };
    let terrain = client.state().terrain();
    let base = from.z.floor() as i32;
    let mut height = base;
    from.distance_squared(target) <= 10.0_f32.powi(2) && (target.z - from.z).abs() <= 3.0
        && (0..=24).all(|step| {
            let point = from.xy() + (target.xy() - from.xy()) * (step as f32 / 24.0);
            if !terrain.get_key_real(overland::chunk(point)).is_some_and(|chunk| {
                chunk.meta().site() == Some(SiteKindMeta::Dungeon(DungeonKindMeta::Cultist))
            }) {
                return false;
            }
            let Some(ground) = [height, height + 1, height - 1].into_iter().find(|floor| {
                (*floor - base).abs() <= 3 && body.clear(&terrain, point, *floor, *floor)
                    && body.columns(point).any(|column| dry_floor(&terrain, column.with_z(*floor)))
            }) else {
                return false;
            };
            height = ground;
            true
        }) && height == target.z as i32
}

fn supported_flat_withdrawal(client: &Client, from: Vec3<f32>, target: Vec3<f32>) -> bool {
    supported_cultist_withdrawal(client, from, target)
        && BodyClearance::own(client).is_some_and(|body| body.supported_walk(&client.state().terrain(), from, target))
}

fn straight_entrance_steps(
    steps: &std::collections::VecDeque<Vec3<f32>>, from: Vec3<f32>, heading: Vec2<f32>, length: f32,
) -> bool {
    let mut last = 0.0_f32;
    for point in steps.iter().take(8) {
        let offset = point.xy() - from.xy();
        let ahead = offset.dot(heading);
        if ahead <= 0.15 { continue; }
        if ahead < last || (point.z - from.z).abs() > 0.3
            || (offset - heading * ahead).magnitude_squared() > 0.7_f32.powi(2)
        {
            return false;
        }
        if ahead >= length { return true; }
        last = ahead;
    }
    false
}

fn entrance_sprint_runway(
    client: &Client,
    player: Actor,
    actual: Actor,
    heading: Vec2<f32>,
    steps: &std::collections::VecDeque<Vec3<f32>>,
    portal: Vec3<f32>,
) -> Option<Vec3<f32>> {
    let heading = heading.try_normalized()?;
    if !player.grounded || !actual.grounded || !actual.alive || player.uid != actual.uid
        || player.pos.distance_squared(actual.pos) > 0.65_f32.powi(2)
        || (player.pos.z - actual.pos.z).abs() > 0.22
        || actual.pos.xy().distance_squared(portal.xy()) <= 8.0_f32.powi(2)
    {
        return None;
    }
    let speed = actual.vel.xy().magnitude().max(player.vel.xy().magnitude());
    let following = |actor: Actor| {
        let velocity = actor.vel.xy();
        let forward = velocity.dot(heading);
        forward >= -0.6 && (velocity - heading * forward).magnitude_squared() <= 1.35_f32.powi(2)
    };
    let length = 3.7 + speed * 0.14;
    if speed > 10.5 || !following(actual) || !following(player)
        || !straight_entrance_steps(steps, player.pos, heading, length)
    {
        return None;
    }
    let terrain = client.state().terrain();
    let body = BodyClearance::own(client)?;
    let floor = actual.pos.z.floor() as i32;
    let runway = actual.pos + heading.with_z(0.0) * length;
    let flat = |from: Vec3<f32>, to: Vec3<f32>| {
        let count = (from.xy().distance(to.xy()) * 5.0).ceil().max(4.0) as u32;
        (0..=count).all(|step| {
            let point = from.xy() + (to.xy() - from.xy()) * (step as f32 / count as f32);
            terrain.get_key_real(overland::chunk(point)).is_some_and(|chunk| {
                chunk.meta().site() == Some(SiteKindMeta::Dungeon(DungeonKindMeta::Cultist))
            }) && body.clear(&terrain, point, floor, floor)
                && body.columns(point).all(|column| dry_floor(&terrain, column.with_z(floor)))
        })
    };
    [actual, player].into_iter().all(|actor| {
        let momentum = actor.pos + actor.vel.xy().with_z(0.0) * 0.14;
        flat(actor.pos, momentum) && flat(momentum, runway)
    }).then_some(runway)
}

#[test]
fn entrance_sprint_requires_a_straight_level_route_through_the_runway() {
    let from = Vec3::new(0.0, 0.0, 1989.0);
    let route = |points: &[(f32, f32, f32)]| points.iter().map(|&(x, y, z)| Vec3::new(x, y, z))
        .collect::<std::collections::VecDeque<_>>();
    assert!(straight_entrance_steps(&route(&[(1., 0., 1989.), (3., 0., 1989.), (5., 0., 1989.)]),
        from, Vec2::unit_x(), 4.0));
    assert!(!straight_entrance_steps(&route(&[(1., 0., 1989.), (3., 1., 1989.), (5., 1., 1989.)]),
        from, Vec2::unit_x(), 4.0));
    assert!(!straight_entrance_steps(&route(&[(1., 0., 1989.), (3., 0., 1988.), (5., 0., 1988.)]),
        from, Vec2::unit_x(), 4.0));
}

fn covered_crossbow_withdrawal(
    game: &NativeGame,
    player: Actor,
    sample: Authority,
    enemy: u64,
    heading: Vec2<f32>,
) -> Option<Vec3<f32>> {
    let hit = game.recent_projectile_hit.filter(|hit| {
        hit.attacker == enemy && hit.amount <= -15.0 && sample.tick.saturating_sub(hit.tick) <= 120
    })?;
    if player.vel.xy().magnitude_squared() > 16.0 {
        return None;
    }
    let client = &game.client;
    let enemies = visible_navigation_enemies(client, player, Some(40.0));
    let (shooter, shooter_body) = enemies.iter().find(|(actor, body)| {
        actor.uid == hit.attacker && stock_crossbow(*body)
    })?;
    let muzzle = crossbow_muzzle(client, *shooter, *shooter_body)?;
    let body = BodyClearance::own(client)?;
    let terrain = client.state().terrain();
    if terrain_covers_actor(&terrain, muzzle, player.pos, body.height) {
        return None;
    }
    let lateral = Vec2::new(-heading.y, heading.x);
    let floor = player.pos.z.floor();
    [lateral, -lateral, heading + lateral, heading - lateral,
        heading, -heading + lateral, -heading - lateral, -heading]
        .into_iter()
        .filter_map(|direction| direction.try_normalized())
        .flat_map(|direction| [1.2, 2.1].into_iter().flat_map(move |distance| {
            let point = player.pos.xy() + direction * distance;
            [point.with_z(floor), point.with_z(floor - 1.0)]
        }))
        .filter(|point| {
            point.distance_squared(shooter.pos) >= 8.0_f32.powi(2)
                && terrain_covers_actor(&terrain, muzzle, *point, body.height)
                && lane_clears_other_enemies(player.pos, *point, shooter.uid, &enemies)
                && supported_cultist_withdrawal(client, player.pos, *point)
                && verified_ascent_neighbor(client, player, *point).is_some_and(|(_, jump)| !jump)
        })
        .min_by(|left, right| {
            left.distance_squared(player.pos).total_cmp(&right.distance_squared(player.pos))
        })
}

struct RangedCoverCue {
    shooter: u64,
    muzzle: Vec3<f32>,
    state: &'static str,
    buildup_remaining: Option<f32>,
}

fn observed_ranged_cover(
    client: &Client,
    player: Actor,
    actual: Actor,
) -> Option<(RangedCoverCue, Option<Vec3<f32>>)> {
    use common::{comp::body::object::Body, states::utils::StageSection};

    let ecs = client.state().ecs();
    let ids = ecs.read_resource::<common::uid::IdMaps>();
    let states = ecs.read_storage::<comp::CharacterState>();
    let activity = ecs.read_storage::<comp::CharacterActivity>();
    let orientations = ecs.read_storage::<comp::Ori>();
    let enemies = visible_navigation_enemies(client, player, Some(36.0));
    let body = BodyClearance::own(client)?;
    let terrain = client.state().terrain();
    let cue = enemies.iter().filter_map(|(enemy, enemy_body)| {
        let uid = Uid(std::num::NonZeroU64::new(enemy.uid)?);
        let entity = ids.uid_entity(uid)?;
        let (projectile, state, buildup_remaining) = match states.get(entity)? {
            comp::CharacterState::BasicRanged(attack)
                if attack.stage_section == StageSection::Buildup && !attack.exhausted =>
            {
                let remaining = attack.static_data.buildup_duration.saturating_sub(attack.timer).as_secs_f32();
                if remaining > 0.55 { return None; }
                (attack.static_data.projectile_body, "basic_ranged_buildup", Some(remaining))
            }
            comp::CharacterState::ChargedRanged(attack)
                if attack.stage_section == StageSection::Charge && !attack.exhausted
                    && attack.charge_frac() >= 0.45 =>
            {
                (attack.static_data.projectile_body, "charged_ranged_charge", None)
            }
            _ => return None,
        };
        if !matches!(projectile, comp::Body::Object(
            Body::Arrow | Body::ArrowHeavy | Body::MultiArrow | Body::ArrowTurret
                | Body::ArrowSnake | Body::ArrowClay))
        {
            return None;
        }
        let muzzle = projectile_origin(client, *enemy, *enemy_body)?;
        let aim = activity.get(entity).and_then(|activity| activity.look_dir)
            .or_else(|| orientations.get(entity).map(comp::Ori::look_dir))?;
        let toward_player = (actual.pos + Vec3::unit_z() * (body.height * 0.55) - muzzle).try_normalized()?;
        (aim.dot(toward_player) >= 0.966
            && !terrain_covers_actor(&terrain, muzzle, actual.pos, body.height))
            .then_some(RangedCoverCue { shooter: enemy.uid, muzzle, state, buildup_remaining })
    }).min_by(|left, right| {
        left.muzzle.distance_squared(actual.pos).total_cmp(&right.muzzle.distance_squared(actual.pos))
    })?;

    let away = (actual.pos.xy() - cue.muzzle.xy()).try_normalized()?;
    let lateral = Vec2::new(-away.y, away.x);
    let point = [lateral, -lateral, (away + lateral).normalized(), (away - lateral).normalized(), away]
        .into_iter()
        .flat_map(|direction| [0.8, 1.2, 1.8, 2.1].into_iter().map(move |distance| {
            (player.pos.xy() + direction * distance).with_z(player.pos.z.floor())
        }))
        .filter(|point| {
            point.distance_squared(cue.muzzle) >= 8.0_f32.powi(2)
                && terrain_covers_actor(&terrain, cue.muzzle, *point, body.height)
                && lane_clears_other_enemies(actual.pos, *point, cue.shooter, &enemies)
                && supported_flat_withdrawal(client, player.pos, *point)
                && body.supported_walk(&terrain, actual.pos, *point)
                && verified_ascent_neighbor(client, player, *point).is_some_and(|(_, jump)| !jump)
        })
        .min_by(|left, right| {
            left.distance_squared(actual.pos).total_cmp(&right.distance_squared(actual.pos))
        });
    Some((cue, point))
}

enum CultistDropRejection {
    Landing,
    Shaft,
    Rim,
}

fn cultist_drop_rejection(
    terrain: &TerrainGrid,
    candidate: CultistDrop,
    body: BodyClearance,
) -> Option<CultistDropRejection> {
    let opening = candidate.landing.map(|value| value.floor() as i32);
    let top = candidate.lip.z as i32;
    if !dry_floor(terrain, opening) {
        return Some(CultistDropRejection::Landing);
    }
    if !body.clear(terrain, candidate.landing.xy(), opening.z, top) {
        return Some(CultistDropRejection::Shaft);
    }
    let across_lip = candidate.landing.xy() - candidate.lip.xy();
    let rim_clear = across_lip.magnitude_squared() <= 3.5_f32.powi(2)
        && (0..=12).all(|step| {
            let center = candidate.lip.xy() + across_lip * (step as f32 / 12.0);
            let point = center.map(|value| value.floor() as i32);
            let foot = point.with_z(top);
            body.clear(terrain, center, top, top)
                && (dry_floor(terrain, foot)
                    || (dry_floor(terrain, point.with_z(opening.z))
                        && (opening.z..top).all(|z| dry_air(terrain, point.with_z(z)))))
        });
    (!rim_clear).then_some(CultistDropRejection::Rim)
}

fn alternate_cultist_lip(
    terrain: &TerrainGrid,
    from: Vec3<f32>,
    drop: CultistDrop,
    body: BodyClearance,
) -> Option<CultistDrop> {
    [(2, 0), (2, 2), (0, 2), (-2, 2), (-2, 0), (-2, -2), (0, -2), (2, -2)]
        .into_iter()
        .filter_map(|(x, y)| {
            let lip = (drop.landing.xy() + Vec2::new(x, y).as_::<f32>()).with_z(drop.lip.z);
            let candidate = CultistDrop { lip, alternate_rim: true, ..drop };
            (lip != drop.lip
                && supported_cultist_lip(terrain, from, lip, body)
                && cultist_drop_rejection(terrain, candidate, body).is_none())
                .then_some(candidate)
        })
        .min_by(|left, right| {
            from.distance_squared(left.lip).total_cmp(&from.distance_squared(right.lip))
        })
}

fn supported_cultist_lip(terrain: &TerrainGrid, from: Vec3<f32>, lip: Vec3<f32>, body: BodyClearance) -> bool {
    from.distance_squared(lip) <= 14.0_f32.powi(2) && body.supported_walk(terrain, from, lip)
}

fn cultist_opening_visible(terrain: &TerrainGrid, from: Vec3<f32>, opening: Vec3<f32>) -> bool {
    let eyes = from + Vec3::unit_z() * 1.5;
    let (distance, hit) = terrain
        .ray(eyes, opening)
        .until(|block| block.is_solid() || block.is_liquid())
        .max_iter(128)
        .cast();
    matches!(hit, Ok(None)) && distance >= eyes.distance(opening)
}

fn cultist_drop_survey(
    client: &Client,
    from: Vec3<f32>,
    goal: Vec2<f32>,
    body: BodyClearance,
    landing_height: std::ops::RangeInclusive<f32>,
) -> CultistDropSurvey {
    let terrain = client.state().terrain();
    let height = from.z.floor() as i32;
    let mut survey = CultistDropSurvey::default();
    let mut best_score = f32::INFINITY;
    let toward_center = (goal - from.xy()).try_normalized();
    let local = [(1, 0), (1, 1), (0, 1), (-1, 1), (-1, 0), (-1, -1), (0, -1), (1, -1)]
        .into_iter()
        .map(|(x, y)| (Vec2::new(x as f32, y as f32).normalized(), false));
    let direct = toward_center.into_iter().flat_map(|direction| [(direction, false), (direction, true)]);
    for (direction, read_only) in local.chain(direct) {
        let ranges: &[f32] = if read_only { &[18.0, 24.0] } else { &[4.0, 7.0, 10.0, 13.0] };
        for &range in ranges {
            let column = (from.xy() + direction * range).map(|value| value.floor() as i32);
            if !terrain.get_key_real(column.wpos_to_cpos()).is_some_and(|chunk| {
                chunk.meta().site() == Some(SiteKindMeta::Dungeon(DungeonKindMeta::Cultist))
            }) || !dry_air(&terrain, column.with_z(height - 1)) {
                continue;
            }
            let opening = (column.as_::<f32>() + Vec2::broadcast(0.5)).with_z(height as f32 + 0.7);
            if !cultist_opening_visible(&terrain, from, opening) {
                continue;
            }
            if read_only {
                survey.wider_visible_openings += 1;
                survey.wider_opening.get_or_insert(opening);
            } else {
                survey.visible_openings += 1;
            }
            let mut floor = None;
            let center_distance = opening.xy().distance(goal);
            let depth_limit = height - if center_distance <= 20.0 { 240 } else { 96 };
            for z in (depth_limit..height).rev() {
                if !dry_air(&terrain, column.with_z(z)) {
                    if dry_floor(&terrain, column.with_z(z + 1)) {
                        floor = Some(z + 1);
                    }
                    break;
                }
                if z == depth_limit {
                    survey.open_at_depth_limit += 1;
                    survey.deep_opening.get_or_insert(opening);
                }
            }
            let Some(floor) = floor.filter(|floor| height - *floor >= 4
                && landing_height.contains(&(*floor as f32))) else {
                continue;
            };
            if read_only {
                survey.wider_open_drops += 1;
                continue;
            }
            survey.open_drops += 1;
            let lip_column = (opening.xy() - direction * 2.25).map(|value| value.floor() as i32);
            let lip = (lip_column.as_::<f32>() + Vec2::broadcast(0.5)).with_z(height as f32);
            let requires_glider = height - floor > 8;
            let mut candidate = CultistDrop {
                lip,
                landing: opening.with_z(floor as f32),
                requires_glider,
                alternate_rim: false,
            };
            if let Some(rejection) = cultist_drop_rejection(&terrain, candidate, body) {
                survey.first_rejected_landing.get_or_insert(candidate.landing);
                match rejection {
                    CultistDropRejection::Landing => {
                        survey.unsupported_landing += 1;
                        continue;
                    }
                    CultistDropRejection::Shaft => {
                        survey.blocked_shaft += 1;
                        continue;
                    }
                    CultistDropRejection::Rim => {
                        survey.blocked_rim += 1;
                        let Some(alternate) = alternate_cultist_lip(&terrain, from, candidate, body) else {
                            continue;
                        };
                        candidate = alternate;
                        survey.alternate_rim_routes += 1;
                    }
                }
            }
            survey.supported_drops += 1;
            if !supported_cultist_lip(&terrain, from, candidate.lip, body) {
                survey.unreachable_lip += 1;
                survey.first_rejected_landing.get_or_insert(candidate.landing);
                continue;
            }
            if requires_glider && !stock_glider_equipped(client) {
                survey.glider_unavailable += 1;
                continue;
            }
            let score = from.distance(candidate.lip) + (height - floor) as f32 * 0.08
                + center_distance * 0.35;
            if score < best_score {
                best_score = score;
                survey.candidate = Some(candidate);
            }
        }
    }
    survey
}

impl CultistDescent {
    fn survey(
        &mut self,
        client: &Client,
        player: Actor,
        goal: Vec2<f32>,
        tick: u64,
        landing_height: std::ops::RangeInclusive<f32>,
        trace: &mut Trace,
    ) -> Result<()> {
        let shaft_distance = player.pos.xy().distance_squared(goal);
        if !player.grounded || shaft_distance > 64.0_f32.powi(2) {
            return Ok(());
        }
        let band = [24.0_f32, 36.0, 48.0].iter()
            .position(|radius| shaft_distance <= radius.powi(2))
            .unwrap_or(3) as u8;
        let closer = self.closest_survey_band.is_none_or(|previous| band < previous);
        if tick < self.next_survey && !closer {
            return Ok(());
        }
        if closer {
            self.closest_survey_band = Some(band);
        }
        self.last_survey_tick = Some(tick);
        self.next_survey = tick + if shaft_distance <= 36.0_f32.powi(2) { 120 } else { 600 };
        let Some(body) = BodyClearance::own(client) else {
            self.survey_candidate = None;
            return Ok(());
        };
        let survey = cultist_drop_survey(client, player.pos, goal, body, landing_height);
        let candidate = survey.candidate;
        self.survey_candidate = candidate.map(|drop| (drop, tick));
        trace.add(json!({"type":"native_cultist_descent_survey","server_tick":tick,
            "position":xyz(player.pos),"shaft_center":[goal.x,goal.y],"shaft_distance":shaft_distance.sqrt(),
            "visible_openings":survey.visible_openings,
            "open_drops":survey.open_drops,"supported_drops":survey.supported_drops,
            "body_radius":body.radius,"body_height":body.height,
            "unsupported_landing":survey.unsupported_landing,"blocked_shaft":survey.blocked_shaft,
            "blocked_rim":survey.blocked_rim,"alternate_rim_routes":survey.alternate_rim_routes,
            "unreachable_lip":survey.unreachable_lip,
            "glider_unavailable":survey.glider_unavailable,
            "first_rejected_landing":survey.first_rejected_landing.map(xyz),
            "wider_visible_openings":survey.wider_visible_openings,"wider_open_drops":survey.wider_open_drops,
            "wider_opening":survey.wider_opening.map(xyz),
            "open_at_depth_limit":survey.open_at_depth_limit,"deep_opening":survey.deep_opening.map(xyz),
            "lip":candidate.map(|drop|xyz(drop.lip)),"landing_target":candidate.map(|drop|xyz(drop.landing)),
            "alternate_rim":candidate.is_some_and(|drop|drop.alternate_rim)}))?;
        Ok(())
    }

    fn aim(
        &mut self,
        game: &mut NativeGame,
        sample: Authority,
        player: Actor,
        goal: Vec2<f32>,
        glide: &mut GlideDescent,
        trace: &mut Trace,
    ) -> Result<Option<Vec3<f32>>> {
        if self.launched {
            return Ok(glide.directed_landing);
        }
        if player.pos.xy().distance_squared(goal) > 48.0_f32.powi(2) {
            self.lowest = None;
            self.approach = None;
            return Ok(None);
        }
        if self.lowest.is_none_or(|(height, _)| height - player.pos.z >= 4.0) {
            self.lowest = Some((player.pos.z, sample.tick));
        }
        let candidate = self.survey_candidate
            .filter(|(_, tick)| sample.tick.saturating_sub(*tick) <= 600)
            .map(|(drop, _)| drop)
            .filter(|drop| !self.attempted && player.grounded && glide.pending.is_none()
                && (drop.landing.xy().distance_squared(goal) <= 20.0_f32.powi(2)
                    || self.lowest.is_some_and(|(_, tick)| sample.tick.saturating_sub(tick) >= 900)));
        if self.approach.is_none() && candidate.is_none() {
            return Ok(None);
        }
        let Some(body) = BodyClearance::own(&game.client) else {
            self.approach = None;
            return Ok(None);
        };
        if game.recent_threat.as_ref().is_some_and(|threat| sample.tick.saturating_sub(threat.tick) <= 120)
            || !visible_navigation_enemies(&game.client, player, Some(24.0)).is_empty()
        {
            self.approach = None;
            return Ok(None);
        }
        if let Some((drop, until)) = self.approach {
            if sample.tick >= until
                || !supported_cultist_lip(&game.client.state().terrain(), player.pos, drop.lip, body)
            {
                self.approach = None;
            } else if player.grounded && player.pos.distance_squared(drop.lip) <= 0.64 {
                self.approach = None;
                if glide.pending.is_none()
                    && cultist_opening_visible(&game.client.state().terrain(), player.pos,
                        drop.landing.with_z(drop.lip.z + 0.7))
                    && cultist_drop_rejection(&game.client.state().terrain(), CultistDrop {
                        lip: player.pos.with_z(drop.lip.z),
                        ..drop
                    }, body).is_none()
                    && (!drop.requires_glider || stock_glider_equipped(&game.client))
                {
                    if drop.requires_glider
                        && !game.client.current::<comp::CharacterState>().is_some_and(|state| state.is_glide_wielded())
                    {
                        game.client.toggle_glide();
                    }
                    glide.directed_landing = Some(drop.landing);
                    glide.pending = Some(DescentAttempt {
                        begun: sample,
                        glide_seen: false,
                        requires_glide: drop.requires_glider,
                    });
                    self.launched = true;
                    trace.add(json!({"type":"native_cultist_descent_started","server_tick":sample.tick,
                        "position":xyz(player.pos),"lip":xyz(drop.lip),"landing_target":xyz(drop.landing),
                        "requires_stock_glider":drop.requires_glider}))?;
                    return Ok(Some(drop.landing));
                }
            } else {
                return Ok(Some(drop.lip));
            }
        }
        if let Some(drop) = candidate
            && supported_cultist_lip(&game.client.state().terrain(), player.pos, drop.lip, body)
            && cultist_opening_visible(&game.client.state().terrain(), player.pos,
                drop.landing.with_z(drop.lip.z + 0.7))
            && cultist_drop_rejection(&game.client.state().terrain(), drop, body).is_none()
            && (!drop.requires_glider || stock_glider_equipped(&game.client))
        {
            self.attempted = true;
            self.approach = Some((drop, sample.tick + 600));
            trace.add(json!({"type":"native_cultist_descent_approach","server_tick":sample.tick,
                "position":xyz(player.pos),"lip":xyz(drop.lip),"landing_target":xyz(drop.landing),
                "alternate_rim":drop.alternate_rim}))?;
            return Ok(Some(drop.lip));
        }
        Ok(None)
    }
}

#[derive(Default)]
struct ObservedCultistCenter {
    attempted: bool,
    target: Option<ObservedCenterApproach>,
    chaser: Chaser,
    next_deferred_report: u64,
    next_footing_probe: u64,
    waiting_since: Option<u64>,
    viewpoints: Option<CultistViewpoints>,
}

struct ObservedCenterApproach {
    point: Vec3<f32>,
    started_at: u64,
    improved_at: u64,
    best_distance: f32,
    viewpoint: bool,
}

struct CultistViewpoints {
    center: Vec3<f32>,
    baseline_z: f32,
    started_at: u64,
    attempted: Vec<Vec3<f32>>,
}

fn loaded_observed_center(
    terrain: &TerrainGrid,
    point: Vec3<f32>,
    body: BodyClearance,
) -> bool {
    let foot = point.map(|value| value.floor() as i32);
    (point.z - foot.z as f32).abs() <= 0.15
        && terrain.get_key_real(overland::chunk(point.xy())).is_some_and(|chunk| {
            chunk.meta().site() == Some(SiteKindMeta::Dungeon(DungeonKindMeta::Cultist))
        })
        && dry_floor(terrain, foot)
        && body.clear(terrain, point.xy(), foot.z, foot.z)
}

fn resolve_observed_center(
    terrain: &TerrainGrid,
    recorded: Vec3<f32>,
    body: BodyClearance,
) -> Option<Vec3<f32>> {
    if loaded_observed_center(terrain, recorded, body) {
        return Some(recorded);
    }
    let foot = recorded.map(|value| value.floor() as i32);
    (-4..=4)
        .flat_map(|x| (-4..=4).flat_map(move |y| (-3..=3).map(move |z| foot + Vec3::new(x, y, z))))
        .map(|point| point.as_::<f32>() + Vec3::new(0.5, 0.5, 0.0))
        .filter(|point| {
            point.xy().distance_squared(recorded.xy()) <= 16.0
                && loaded_observed_center(terrain, *point, body)
        })
        .min_by(|left, right| {
            left.distance_squared(recorded).total_cmp(&right.distance_squared(recorded))
        })
}

fn observed_center_threatened(game: &NativeGame, player: Actor, tick: u64) -> bool {
    game.recent_threat.as_ref().is_some_and(|threat| tick.saturating_sub(threat.tick) <= 120)
        || !visible_navigation_enemies(&game.client, player, Some(24.0)).is_empty()
}

fn cultist_side_viewpoint(
    client: &Client,
    player: Actor,
    viewpoints: &CultistViewpoints,
    body: BodyClearance,
) -> Option<Vec3<f32>> {
    let forward = (viewpoints.center.xy() - player.pos.xy()).try_normalized()?;
    let terrain = client.state().terrain();
    let side = Vec2::new(-forward.y, forward.x);
    [side, -side]
        .into_iter()
        .filter_map(|lane| {
            connected_overland_foothold(
                client,
                player,
                lane,
                10.0,
                FootholdSearch::CultistViewpoint(viewpoints.center, &viewpoints.attempted),
            )
            .target
        })
        .filter(|point| {
            point.z >= viewpoints.baseline_z - 2.0
                && point.distance_squared(viewpoints.center) <= 36.0_f32.powi(2)
                && loaded_observed_center(&terrain, *point, body)
        })
        .min_by(|left, right| {
            left.distance_squared(viewpoints.center).total_cmp(&right.distance_squared(viewpoints.center))
        })
}

impl ObservedCultistCenter {
    fn wait_for_match(
        &mut self,
        game: &NativeGame,
        player: Actor,
        actual: Actor,
        tick: u64,
        reason: &str,
        trace: &mut Trace,
    ) -> Result<bool> {
        let Some(target) = &self.target else {
            return Ok(false);
        };
        if observed_center_threatened(game, actual, tick) {
            self.stop(actual, tick, "native_threat", trace)?;
            return Ok(false);
        }
        if self.viewpoints.as_ref().is_some_and(|viewpoints| actual.pos.z < viewpoints.baseline_z - 2.0) {
            self.stop(actual, tick, "viewpoint_elevation_lost", trace)?;
            return Ok(false);
        }
        if !BodyClearance::own(&game.client).is_some_and(|body| {
            loaded_observed_center(&game.client.state().terrain(), target.point, body)
        }) {
            self.stop(actual, tick, "loaded_footing_unavailable", trace)?;
            return Ok(false);
        }
        let now_waiting = self.waiting_since.is_none();
        let since = *self.waiting_since.get_or_insert(tick);
        if now_waiting {
            trace.add(json!({"type":"native_observed_cultist_center_waiting","server_tick":tick,
                "reason":reason,"client_position":xyz(player.pos),"authoritative_position":xyz(actual.pos),
                "client_grounded":player.grounded,"authoritative_grounded":actual.grounded,
                "point":xyz(target.point)}))?;
        }
        if tick.saturating_sub(since) >= 60
            || tick.saturating_sub(target.started_at) >= 1_200
            || tick.saturating_sub(target.improved_at) >= 600
        {
            self.stop(actual, tick, "native_pose_disagreement_timeout", trace)?;
            return Ok(false);
        }
        Ok(true)
    }

    fn defer(
        &mut self,
        player: Actor,
        point: Vec3<f32>,
        tick: u64,
        reason: &str,
        trace: &mut Trace,
    ) -> Result<()> {
        if !self.attempted && tick >= self.next_deferred_report {
            trace.add(json!({"type":"native_observed_cultist_center_deferred","server_tick":tick,
                "reason":reason,"position":xyz(player.pos),"point":xyz(point)}))?;
            self.next_deferred_report = tick + 600;
        }
        self.stop(player, tick, reason, trace)
    }

    fn stop(&mut self, player: Actor, tick: u64, reason: &str, trace: &mut Trace) -> Result<()> {
        self.waiting_since = None;
        self.viewpoints = None;
        if let Some(target) = self.target.take() {
            trace.add(json!({"type":"native_observed_cultist_center_ended","server_tick":tick,
                "reason":reason,"position":xyz(player.pos),"point":xyz(target.point),
                "authoritative_grounded":player.grounded,"viewpoint":target.viewpoint,
                "elapsed_server_ticks":tick.saturating_sub(target.started_at)}))?;
            self.chaser = Chaser::default();
        }
        Ok(())
    }

    fn aim(
        &mut self,
        game: &NativeGame,
        player: Actor,
        tick: u64,
        observed: Option<Vec3<f32>>,
        trace: &mut Trace,
    ) -> Result<(Option<Vec3<f32>>, bool)> {
        if self.attempted && self.target.is_none() && self.viewpoints.is_none() {
            return Ok((None, false));
        }
        let Some(recorded) = observed else {
            return Ok((None, false));
        };
        let range = if self.target.is_some() { 42.0_f32 } else { 36.0 };
        if player.pos.distance_squared(recorded) > range.powi(2) {
            self.stop(player, tick, "left_local_center_range", trace)?;
            return Ok((None, false));
        }
        if observed_center_threatened(game, player, tick) {
            self.defer(player, recorded, tick, "native_threat", trace)?;
            return Ok((None, false));
        }
        let Some(body) = BodyClearance::own(&game.client) else {
            self.defer(player, recorded, tick, "native_body_unavailable", trace)?;
            return Ok((None, false));
        };
        if let Some(viewpoints) = &self.viewpoints
            && (player.pos.z < viewpoints.baseline_z - 2.0
                || tick.saturating_sub(viewpoints.started_at) >= 2_400)
        {
            self.stop(player, tick, "viewpoint_environment_changed", trace)?;
            return Ok((None, false));
        }
        let terrain = game.client.state().terrain();
        let point = if let Some(target) = &self.target {
            loaded_observed_center(&terrain, target.point, body).then_some(target.point)
        } else {
            if !player.grounded || tick < self.next_footing_probe {
                return Ok((None, false));
            }
            self.next_footing_probe = tick + 90;
            if let Some(viewpoints) = &self.viewpoints {
                cultist_side_viewpoint(&game.client, player, viewpoints, body)
            } else {
                resolve_observed_center(&terrain, recorded, body)
            }
        };
        let Some(point) = point else {
            if self.target.is_none() && self.viewpoints.is_some() {
                trace.add(json!({"type":"native_cultist_viewpoint_unavailable","server_tick":tick,
                    "position":xyz(player.pos),"reason":"no_connected_loaded_foothold"}))?;
            }
            self.defer(player, recorded, tick, "loaded_footing_unavailable", trace)?;
            return Ok((None, false));
        };
        let distance = player.pos.distance(point);
        if distance > range {
            self.stop(player, tick, "left_local_center_range", trace)?;
            return Ok((None, false));
        }
        if let Some(target) = &mut self.target {
            if target.best_distance - distance >= 1.0 {
                target.best_distance = distance;
                target.improved_at = tick;
            }
            let reason = if player.grounded && distance <= 1.25 {
                Some("arrived")
            } else if tick.saturating_sub(target.started_at) >= 1_200 {
                Some("bounded_time")
            } else if tick.saturating_sub(target.improved_at) >= 600 {
                Some("no_authoritative_progress")
            } else {
                None
            };
            if let Some(reason) = reason {
                let viewpoints = if !target.viewpoint && reason == "no_authoritative_progress" {
                    Some(CultistViewpoints {
                        center: target.point,
                        baseline_z: player.pos.z,
                        started_at: tick,
                        attempted: Vec::new(),
                    })
                } else if target.viewpoint && reason == "arrived" {
                    self.viewpoints.take().filter(|viewpoints| viewpoints.attempted.len() < 2)
                } else {
                    None
                };
                self.stop(player, tick, reason, trace)?;
                self.viewpoints = viewpoints;
                return Ok((None, reason == "arrived"));
            }
            return Ok((Some(point), false));
        }
        self.attempted = true;
        let viewpoint = if let Some(viewpoints) = &mut self.viewpoints {
            viewpoints.attempted.push(point);
            true
        } else {
            false
        };
        self.target = Some(ObservedCenterApproach {
            point,
            started_at: tick,
            improved_at: tick,
            best_distance: distance,
            viewpoint,
        });
        trace.add(json!({"type":"native_observed_cultist_center_selected","server_tick":tick,
            "position":xyz(player.pos),"recorded_point":xyz(recorded),"point":xyz(point),
            "authoritative_distance":distance,"viewpoint":viewpoint}))?;
        if distance <= 1.25 {
            self.stop(player, tick, "arrived", trace)?;
            return Ok((None, true));
        }
        Ok((Some(point), false))
    }
}

impl Exploration {
    fn new() -> Self {
        Self {
            visited: Default::default(),
            target: None,
            floor_steps: Default::default(),
            floor_recovery: None,
            attempted_floor_recovery: Default::default(),
            last_floor_refresh: None,
        }
    }

    fn cell(point: Vec3<f32>) -> (i32, i32, i32) {
        let cell = (point / 4.0).map(|value| value.floor() as i32);
        (cell.x, cell.y, cell.z)
    }

    fn connected_floor_search(
        client: &Client,
        player: Actor,
        destination: Vec2<f32>,
        shaft_limit: (Vec2<f32>, f32),
        explored: &std::collections::HashSet<(i32, i32, i32)>,
        verify_start: bool,
    ) -> ConnectedSearch {
        let mut empty = ConnectedSearch::default();
        let Some(heading) = (destination - player.pos.xy()).try_normalized() else {
            return empty;
        };
        let lateral = Vec2::new(-heading.y, heading.x);
        let search = FootholdSearch::DungeonFloor { explored, shaft_limit: Some(shaft_limit) };
        for lane in [heading, (heading + lateral).normalized(), (heading - lateral).normalized(), lateral, -lateral] {
            let mut route = connected_overland_foothold(client, player, lane, 12.0, search);
            empty.seeds = empty.seeds.max(route.seeds);
            empty.visited = empty.visited.max(route.visited);
            if verify_start {
                advance_connected_steps(&mut route.path, player);
                if !route.path.front().is_some_and(|point| verified_ascent_neighbor(client, player, *point).is_some()) {
                    continue;
                }
            }
            if !route.path.is_empty() {
                return route;
            }
        }
        empty
    }

    fn refresh_connected_floor(
        &mut self,
        client: &Client,
        player: Actor,
        destination: Vec2<f32>,
        shaft_limit: (Vec2<f32>, f32),
        tick: u64,
        trace: &mut Trace,
    ) -> Result<Option<Vec3<f32>>> {
        if self.last_floor_refresh.is_some_and(|(last, position)| {
            tick.saturating_sub(last) < 120 || player.pos.distance_squared(position) < 2.5_f32.powi(2)
        }) {
            return Ok(None);
        }
        self.last_floor_refresh = Some((tick, player.pos));
        let route = Self::connected_floor_search(client, player, destination, shaft_limit,
            &std::collections::HashSet::new(), true);
        trace.add(json!({"type":"native_cultist_floor_refresh","server_tick":tick,
            "position":xyz(player.pos),"destination":[destination.x,destination.y],
            "ground_seed_count":route.seeds,"visited_cell_count":route.visited,
            "excluded_cell_count":self.visited.len(),"certified_steps":route.path.len()}))?;
        self.target = route.target;
        self.floor_steps = route.path;
        Ok(self.floor_steps.front().copied())
    }

    fn begin_floor_recovery(&mut self, client: &Client, player: Actor, center: Vec2<f32>, tick: u64)
        -> Option<DungeonFloorRecovery>
    {
        if !player.grounded || player.attacking || player.vel.xy().magnitude_squared() > 2.25
            || healing_threat(client, player).is_some()
        {
            return None;
        }
        let body = BodyClearance::own(client)?;
        let terrain = client.state().terrain();
        let origin = player.pos.map(|value| value.floor() as i32);
        let (point, jump) = (-3..=3).flat_map(|x| (-3..=3).flat_map(move |y| {
            (-1..=1).map(move |z| origin + Vec3::new(x, y, z))
        })).map(|foot| foot.as_::<f32>() + Vec3::new(0.5, 0.5, 0.0))
            .filter_map(|point| {
                let delta = point.xy() - player.pos.xy();
                let foot = point.z as i32;
                if !(1.25_f32.powi(2)..=3.5_f32.powi(2)).contains(&delta.magnitude_squared())
                    || point.xy().distance(center) < player.pos.xy().distance(center) + 0.5
                    || self.attempted_floor_recovery.contains(&point.map(|value| value.floor() as i32))
                    || !loaded_observed_center(&terrain, point, body)
                {
                    return None;
                }
                let jump = !body.supported_walk(&terrain, player.pos, point);
                (!jump || (0..=12).all(|step| {
                        let xy = player.pos.xy() + delta * (step as f32 / 12.0);
                        body.clear(&terrain, xy, foot.max(origin.z) + 1, foot.max(origin.z) + 3)
                })).then_some((point, jump))
            })
            .min_by(|(left, left_jump), (right, right_jump)| {
                left_jump.cmp(right_jump).then_with(|| {
                    left.distance_squared(player.pos).total_cmp(&right.distance_squared(player.pos))
                })
            })?;
        let recovery = DungeonFloorRecovery { point, started_at: tick, jump };
        self.floor_recovery = Some(recovery);
        Some(recovery)
    }

    fn seek(
        &mut self, client: &Client, player: Actor, center: Vec2<f32>, same_floor: bool,
        descent_approach: Option<Vec3<f32>>,
        shaft_limit: Option<(Vec2<f32>, f32)>,
    ) -> Option<Vec3<f32>> {
        let terrain = client.state().terrain();
        let descent_approach = descent_approach.filter(|point| {
            player.pos.distance_squared(*point) <= 56.0_f32.powi(2)
                && (player.pos.z - point.z).abs() <= 8.0
        }).and_then(|point| resolve_observed_center(&terrain, point, BodyClearance::own(client)?));
        let in_cultist_terrain = |position: Vec3<f32>| {
            shaft_limit.is_none_or(|(center, radius)| position.xy().distance_squared(center) >= radius.powi(2))
                && terrain.get_key_real(overland::chunk(position.xy())).is_some_and(|chunk| {
                    chunk.meta().site() == Some(SiteKindMeta::Dungeon(DungeonKindMeta::Cultist))
                })
        };
        if let Some(shaft_limit) = shaft_limit {
            advance_connected_steps(&mut self.floor_steps, player);
            if let Some(point) = self.floor_steps.front().copied()
                && player.pos.distance_squared(point) <= 3.0_f32.powi(2)
                && in_cultist_terrain(point)
                && BodyClearance::own(client).is_some_and(|body| loaded_observed_center(&terrain, point, body))
            {
                return Some(point);
            }
            self.floor_steps.clear();
            if let Some(target) = self.target.take() {
                self.visited.insert(Self::cell(target));
            }
            self.visited.insert(Self::cell(player.pos));
            let route = Self::connected_floor_search(client, player, center, shaft_limit, &self.visited, false);
            self.target = route.target;
            self.floor_steps = route.path;
            return self.floor_steps.front().copied();
        }
        if let Some(target) = self.target.take()
            && in_cultist_terrain(target)
            && (target.z - player.pos.z).abs() <= if same_floor { 2.0 } else { 8.0 }
        {
            if target.distance_squared(player.pos) > 2.0 {
                self.target = Some(target);
                return self.target;
            }
            self.visited.insert(Self::cell(target));
        }
        self.visited.insert(Self::cell(player.pos));
        let origin = player.pos.map(|value| value.floor() as i32);
        let base = origin.with_z(origin.z - 2);
        let mut best_score = f32::NEG_INFINITY;
        for distance in [4, 7, 10] {
            for (x, y) in [
                (1, 0),
                (1, 1),
                (0, 1),
                (-1, 1),
                (-1, 0),
                (-1, -1),
                (0, -1),
                (1, -1),
            ] {
                for level in 0..=7 {
                    let point = base + Vec3::new(x * distance, y * distance, level);
                    let target = point.as_::<f32>() + Vec3::new(0.5, 0.5, 0.0);
                    if self.visited.contains(&Self::cell(target))
                        || !in_cultist_terrain(target)
                        || (same_floor && (target.z - player.pos.z).abs() > 2.0)
                        || !terrain
                            .get(point - Vec3::unit_z())
                            .is_ok_and(|b| b.is_solid())
                        || !(0..2).all(|z| {
                            terrain
                                .get(point + Vec3::unit_z() * z)
                                .is_ok_and(|b| !b.is_solid() && !b.is_liquid())
                        })
                        || !visible(client, player.pos, target + Vec3::unit_z() * 0.6, 17.0)
                    {
                        continue;
                    }
                    let vertical = target.z - player.pos.z;
                    let approach_gain = descent_approach.map_or(0.0, |point| {
                        player.pos.distance(point) - target.distance(point)
                    });
                    let score = if same_floor { -vertical.abs() * 3.0 } else { -vertical * 2.0 }
                        + target.xy().distance(player.pos.xy())
                        - target.xy().distance(center)
                        + approach_gain * 1.6;
                    if score > best_score {
                        self.target = Some(target);
                        best_score = score;
                    }
                }
            }
        }
        if self.target.is_none() && same_floor
            && let Some(body) = BodyClearance::own(client)
        {
            self.target = [Vec2::unit_x(), Vec2::unit_y(), -Vec2::unit_x(), -Vec2::unit_y()]
                .into_iter().filter_map(|direction| {
                    connected_overland_foothold(
                        client, player, direction, 13.0, FootholdSearch::DungeonFloor {
                            explored: &self.visited, shaft_limit: None,
                        },
                    ).target
                })
                .filter(|point| in_cultist_terrain(*point) && loaded_observed_center(&terrain, *point, body))
                .min_by(|left, right| {
                    left.xy().distance_squared(center).total_cmp(&right.xy().distance_squared(center))
                });
        }
        self.target
    }

    fn reject(&mut self) {
        self.floor_steps.clear();
        if let Some(target) = self.target.take() {
            self.visited.insert(Self::cell(target));
        }
    }
}

pub(super) struct RouteOptions {
    pub java: PathBuf,
    pub classes: PathBuf,
    pub taskpack: PathBuf,
}

pub(super) fn saved_home(value: &Value) -> Result<Vec3<f32>> {
    let components = value
        .as_array()
        .filter(|values| values.len() == 3)
        .ok_or("missing saved home")?;
    let coordinate = |index: usize| {
        components[index]
            .as_f64()
            .map(|v| v as f32)
            .filter(|v| v.is_finite())
            .ok_or("invalid saved home")
    };
    Ok(Vec3::new(coordinate(0)?, coordinate(1)?, coordinate(2)?))
}

fn recovery(opts: &RouteOptions, trace: &mut Trace) -> Result<(RouteRecovery, f32)> {
    let taskpack: Value = serde_json::from_reader(File::open(&opts.taskpack)?)?;
    let tags = taskpack["strategy_tags"]
        .as_array()
        .ok_or("taskpack has no strategy_tags")?;
    if tags.as_slice() != [json!(TAG)] {
        return Err("the playthrough requires the route-recovery strategy tag".into());
    }
    let values = &taskpack["route_recovery"];
    let integer = |name: &str| -> Result<u32> {
        Ok(values[name]
            .as_u64()
            .ok_or_else(|| format!("invalid {name}"))?
            .try_into()?)
    };
    let config = RouteConfig {
        stall_ticks: integer("stall_ticks")?,
        retry_ticks: integer("retry_ticks")?,
        max_sample_gap: integer("max_sample_gap")?,
        minimum_progress: values["minimum_progress"]
            .as_f64()
            .ok_or("invalid minimum_progress")?,
    };
    let return_radius = taskpack["return_radius"]
        .as_f64()
        .filter(|radius| *radius > 0.0 && *radius <= 128.0)
        .ok_or("invalid return_radius")? as f32;
    let run_id = env::var("VELOREN_PLAYTHROUGH_RUN_ID")
        .unwrap_or_else(|_| format!("local-{}", std::process::id()));
    let module = RouteRecovery::open(&opts.java, &opts.classes, &run_id, config)?;
    trace.add(
        json!({"type":"strategy_module_opened","tag":TAG,"run_id":run_id,"route_recovery":values}),
    )?;
    Ok((module, return_radius))
}

// Search the direct lane first, then progressively wider left/right lanes.
// Each heading uses a loaded terrain foothold rather than a server path oracle.
const OVERLAND_LANES: [(f32, f32); 8] = [
    (0.0, 28.0),
    (32.0, 26.0),
    (-32.0, 26.0),
    (60.0, 23.0),
    (-60.0, 23.0),
    (92.0, 19.0),
    (-92.0, 19.0),
    (180.0, 16.0),
];

#[derive(Clone, Copy)]
struct Waypoint {
    destination: Vec2<f32>,
    position: Vec3<f32>,
    loaded_connected: bool,
    uphill: bool,
    first_step: Option<Vec3<f32>>,
}

struct UphillProgress {
    position: Vec3<f32>,
    since: u64,
    last_retry: u64,
}

struct UphillDetour {
    point: Vec3<f32>,
    first_step: Option<Vec3<f32>>,
    expires: u64,
}

fn verified_uphill_step(client: &Client, player: Actor, point: Vec3<f32>) -> Option<(Vec2<f32>, bool)> {
    let delta = point.xy() - player.pos.xy();
    let distance = delta.magnitude();
    let direction = delta.try_normalized()?;
    if !(0.15..=2.25).contains(&distance) {
        return None;
    }
    let terrain = client.state().terrain();
    let body = BodyClearance::own(client)?;
    let old_floor = player.pos.z.floor() as i32;
    let new_floor = point.z as i32;
    if new_floor == old_floor {
        let end = (player.pos.xy() + direction * distance.max(1.2)).with_z(old_floor as f32);
        return body.supported_walk(&terrain, player.pos, end).then_some((direction, false));
    }
    if !(1..=2).contains(&(new_floor - old_floor))
        || !dry_floor(&terrain, player.pos.map(|value| value.floor() as i32))
        || !dry_floor(&terrain, point.map(|value| value.floor() as i32))
    {
        return None;
    }
    (0..=12).all(|step| {
        let center = player.pos.xy() + delta * (step as f32 / 12.0);
        body.clear(&terrain, center, new_floor, new_floor)
    }).then_some((direction, true))
}

fn verified_ascent_neighbor(client: &Client, player: Actor, point: Vec3<f32>) -> Option<(Vec2<f32>, bool)> {
    if let Some(step) = verified_uphill_step(client, player, point) {
        return Some(step);
    }
    let delta = point.xy() - player.pos.xy();
    let direction = delta.try_normalized()?;
    let upper = player.pos.z.floor() as i32;
    let lower = point.z as i32;
    if !(0.15..=2.25).contains(&delta.magnitude()) || upper - lower != 1 {
        return None;
    }
    let body = BodyClearance::own(client)?;
    let terrain = client.state().terrain();
    (0..=12).all(|step| {
        let xy = player.pos.xy() + delta * (step as f32 / 12.0);
        [upper, lower].into_iter().any(|foot| {
            body.clear(&terrain, xy, foot, upper)
                && body.columns(xy).any(|column| dry_floor(&terrain, column.with_z(foot)))
        })
    }).then_some((direction, false))
}

fn recorded_footing_step(client: &Client, player: Actor, point: Vec3<f32>) -> Option<(Vec2<f32>, bool)> {
    let delta = point.xy() - player.pos.xy();
    let heading = delta.try_normalized()?;
    if let Some(step) = verified_ascent_neighbor(client, player, point) {
        return Some(step);
    }
    let first = connected_overland_foothold(
        client, player, heading, delta.magnitude().clamp(3.5, 10.0),
        FootholdSearch::Lane { uphill: true },
    ).first_step?;
    verified_ascent_neighbor(client, player, first).filter(|(direction, _)| direction.dot(heading) >= 0.25)
}

fn current_terrain_matches_input(client: &Client, player: Actor, input: ObservedAscentInput) -> bool {
    if !input.jump {
        let Some(body) = BodyClearance::own(client) else { return false; };
        let terrain = client.state().terrain();
        let floor = player.pos.z.floor() as i32;
        let mut previous = floor;
        return player.pos.xy().distance_squared(input.from.xy()) <= 1.8_f32.powi(2)
            && (player.pos.z - input.from.z).abs() <= 1.1
            && (input.to.z - player.pos.z).abs() <= 2.0
            && (0..=10).all(|step| {
                let center = player.pos.xy() + input.direction * (step as f32 / 5.0);
                let column = center.map(|value| value.floor() as i32);
                let foot = [previous, previous + 1, previous - 1].into_iter()
                    .find(|height| {
                        (height - floor).abs() <= 1 && dry_floor(&terrain, column.with_z(*height))
                            && body.clear(&terrain, center, *height, *height)
                    });
                if let Some(height) = foot {
                    previous = height;
                    true
                } else {
                    false
                }
            });
    }
    let from = player.pos.map(|value| value.floor() as i32);
    let landing = input.to.with_z(input.to.z.round());
    let foot = landing.map(|value| value.floor() as i32);
    if !(0.5..=3.75).contains(&(landing.z - player.pos.z))
        || player.pos.xy().distance_squared(input.from.xy()) > 2.25_f32.powi(2)
        || (player.pos.z - input.from.z).abs() > 1.0
        || (landing.xy() - player.pos.xy()).dot(input.direction) < 0.5
    {
        return false;
    }
    let Some(body) = BodyClearance::own(client) else { return false; };
    let terrain = client.state().terrain();
    dry_floor(&terrain, from) && dry_floor(&terrain, foot)
        && body.clear(&terrain, player.pos.xy(), from.z, foot.z)
        && (0..=12).all(|step| {
            let center = player.pos.xy() + (landing.xy() - player.pos.xy()) * (step as f32 / 12.0);
            body.clear(&terrain, center, foot.z, foot.z)
        })
}

fn nearby_ground_recovery(client: &Client, player: Actor, destination: Vec2<f32>) -> Option<Vec3<f32>> {
    let terrain = client.state().terrain();
    let body = BodyClearance::own(client)?;
    let cell = player.pos.map(|value| value.floor() as i32);
    (-5..=5).flat_map(|x| (-5..=5).flat_map(move |y| {
        (-4..=0).map(move |z| cell + Vec3::new(x, y, z))
    })).filter_map(|foot| {
        let point = foot.as_::<f32>() + Vec3::new(0.5, 0.5, 0.0);
        let horizontal = point.xy().distance_squared(player.pos.xy());
        if !(1.0..=6.0_f32.powi(2)).contains(&horizontal)
            || !terrain.contains_key_real(foot.xy().wpos_to_cpos())
            || !dry_floor(&terrain, foot)
            || !body.clear(&terrain, point.xy(), foot.z, foot.z)
        {
            return None;
        }
        let span = (1.6 / horizontal.sqrt()).min(1.0);
        (1..=8).all(|step| {
            let position = player.pos + (point - player.pos) * (span * step as f32 / 8.0);
            let height = position.z.floor() as i32;
            body.clear(&terrain, position.xy(), height, height)
        }).then_some(point)
    }).min_by(|left, right| {
        let score = |point: Vec3<f32>| {
            point.distance(player.pos) + 2.0 * (player.pos.z - point.z)
                + 0.35 * (point.xy().distance(destination) - player.pos.xy().distance(destination))
        };
        score(*left).total_cmp(&score(*right))
    })
}

struct ObservedRejoin {
    point: Vec2<f32>,
    route_index: usize,
    leg: usize,
    started_tick: u64,
    best_distance: f32,
    last_improvement_tick: u64,
}

impl ObservedRejoin {
    const MAX_LEGS: usize = 4;
    const MAX_AGE: u64 = 14_400;
    const MAX_QUIET: u64 = 3_600;
}

#[derive(Clone, Copy)]
struct GoalFlank {
    point: Vec2<f32>,
    started_tick: u64,
    best_goal_distance: f32,
}

struct ObservedCampApproach {
    point: Vec3<f32>,
    best_distance: f32,
    started_at: u64,
    improved_at: u64,
    join: Option<ObservedRejoin>,
    near_since: Option<u64>,
}

impl ObservedCampApproach {
    const DIRECT_DUNGEON_RANGE: f32 = 650.0;

    fn select(
        options: &Options, client: &Client, start: Vec3<f32>, goal: Vec2<f32>, tick: u64, trace: &mut Trace,
    ) -> Result<Option<Self>> {
        let remaining = start.xy().distance(goal);
        let selected = options.observed_waypoints(&goal).iter().copied()
            .filter(|point| {
                point.z - start.z >= 60.0 && point.xy().distance(goal) <= remaining - 80.0
                    && start.distance_squared(*point) <= 1_600.0_f32.powi(2)
            })
            .min_by(|left, right| {
                (left.z - start.z > 180.0).cmp(&(right.z - start.z > 180.0))
                    .then_with(|| left.xy().distance_squared(goal).total_cmp(&right.xy().distance_squared(goal)))
            });
        if let Some(point) = selected {
            Self::approach_at(options, client, start, point, tick, trace).map(Some)
        } else {
            // Earlier native camps can bridge the gap to the highland waypoints.
            Self::toward_destination(options, client, start, goal, tick, trace)
        }
    }

    fn toward_destination(
        options: &Options, client: &Client, start: Vec3<f32>, destination: Vec2<f32>, tick: u64, trace: &mut Trace,
    ) -> Result<Option<Self>> {
        let remaining = start.xy().distance(destination);
        let maximum_detour = (remaining * 0.5).min(1_800.0);
        let point = options.preparation_camps.iter().copied().filter(|point| {
            let travel = start.xy().distance(point.xy());
            let after = point.xy().distance(destination);
            (300.0..=2_600.0).contains(&travel) && after <= remaining - 240.0
                && travel + after <= remaining + maximum_detour
        }).min_by(|left, right| start.distance_squared(*left).total_cmp(&start.distance_squared(*right)));
        point.map(|point| Self::approach_at(options, client, start, point, tick, trace)).transpose()
    }

    fn approach_at(
        options: &Options, client: &Client, start: Vec3<f32>, point: Vec3<f32>, tick: u64, trace: &mut Trace,
    ) -> Result<Self> {
        let distance = start.distance(point);
        let route = options.observed_chunks(&point.xy());
        let already_near_route = route.iter().any(|cell| {
            let center = cell.cpos_to_wpos_center().as_::<f32>();
            center.distance_squared(start.xy()) <= 80.0_f32.powi(2)
        });
        let local_replay = options.replay_observed_path
            && options.recorded_path(point.xy()).iter().any(|anchor| {
                anchor.distance_squared(start.xy()) <= 36.0_f32.powi(2)
            });
        let join = if local_replay || (already_near_route && point.z - start.z < 120.0) {
            None
        } else {
            let level_candidates: Vec<_> = route.iter().copied().filter(|cell| {
                let join = cell.cpos_to_wpos_center().as_::<f32>();
                join.distance_squared(point.xy()) >= 64.0_f32.powi(2)
                    && client.world_data().alt_at(*cell).is_some_and(|height| {
                            (start.z - 80.0..=start.z + 120.0).contains(&height)
                })
            }).collect();
            overland::observed_rejoin(start.xy(), point.xy(), &level_candidates, &options.hazards)
                .and_then(|(_, point)| {
                    let route_index = route.iter().position(|cell| *cell == overland::chunk(point))?;
                    Some(ObservedRejoin {
                        point, route_index, leg: 1, started_tick: tick,
                        best_distance: start.xy().distance(point), last_improvement_tick: tick,
                    })
                })
        };
        trace.add(json!({"type":"native_observed_camp_approach_selected","server_tick":tick,
            "point":xyz(point),"position":xyz(start),"distance":distance,
            "observed_route_chunks":route.len(),"route_join":join.as_ref().map(|join|[join.point.x,join.point.y])}))?;
        Ok(Self {
            point, best_distance: distance, started_at: tick, improved_at: tick, join,
            near_since: None,
        })
    }
}

#[derive(Default)]
struct CultistSurfaceApproach {
    expanded_at: Option<u64>,
    finished: bool,
    next_probe: u64,
    target: Option<SurfaceFoothold>,
    verified_surface_altitude: Option<f32>,
    retired_surface: Option<(Vec3<f32>, Vec3<f32>)>,
    rearmed: bool,
    chaser: Chaser,
    wall_climb: Option<CultistWallClimb>,
    wall_climb_tried: bool,
    observed_leg: Option<ObservedSurfaceLeg>,
    completed_observed_routes: std::collections::HashSet<usize>,
    retry_observed_routes: std::collections::HashMap<usize, (u64, Option<Vec3<f32>>)>,
    observed_rejoins: u8,
    observed_route_index: usize,
    local_surface_progress: Option<(f32, f32, u64)>,
    historical_vantage: Option<Vec3<f32>>,
    tried_historical_vantage: bool,
    next_vantage_probe: u64,
    rejected_footholds: Vec<Vec3<f32>>,
}

struct ObservedSurfaceLeg {
    index: usize,
    point: Vec3<f32>,
    initial_distance: f32,
    best_distance: f32,
    improved_at: u64,
    intermediate_hops: u8,
}

struct SurfaceFoothold {
    point: Vec3<f32>,
    selected_at: u64,
    best_distance: f32,
    improved_at: u64,
    ascent: Option<AscentFoothold>,
    attempted_ascent: Vec<Vec3<f32>>,
}

struct AscentFoothold {
    point: Vec3<f32>,
    path: std::collections::VecDeque<Vec3<f32>>,
    started_at: u64,
    starting_altitude: f32,
}

struct CultistWallClimb {
    landing: Vec3<f32>,
    wall: Vec2<f32>,
    started_at: u64,
    starting_altitude: f32,
    jumped: bool,
    climbed: bool,
}

fn observed_wall_contact(client: &Client) -> Option<Vec2<f32>> {
    let physics = client.current::<comp::PhysicsState>()?;
    if physics.in_liquid().is_some() {
        return None;
    }
    physics.on_wall?.xy().try_normalized()
}

fn stock_energy(client: &Client) -> Option<f32> {
    client.current::<comp::Energy>().map(|energy| energy.current())
}

fn loaded_wall_ledge(client: &Client, from: Vec3<f32>, wall: Vec2<f32>) -> Option<Vec3<f32>> {
    let axis = if wall.x.abs() >= wall.y.abs() {
        Vec2::new(wall.x.signum(), 0.0)
    } else {
        Vec2::new(0.0, wall.y.signum())
    };
    if wall.dot(axis) < 0.9 {
        return None;
    }
    let terrain = client.state().terrain();
    let column = from.xy().map(|value| value.floor() as i32);
    let face = (from.xy() + axis * 0.8).map(|value| value.floor() as i32);
    if face != column + axis.as_::<i32>() {
        return None;
    }
    let base = from.z.floor() as i32;
    let filled = |column: Vec2<i32>, height| {
        terrain.get(column.with_z(height)).is_ok_and(|block| {
            block.is_solid() && block.is_filled() && !block.is_liquid()
        })
    };
    let dry_air = |column: Vec2<i32>, height| {
        terrain
            .get(column.with_z(height))
            .is_ok_and(|block| !block.is_solid() && !block.is_liquid())
    };
    let inner = face + axis.as_::<i32>();
    for height in (base + 4)..=(base + 8) {
        if height as f32 - from.z >= 4.0
            && (base..height).all(|z| filled(face, z))
            && filled(inner, height - 1)
            && (base..=height + 2).all(|z| dry_air(column, z))
            && (height..=height + 2).all(|z| dry_air(face, z) && dry_air(inner, z))
        {
            return Some(inner.as_::<f32>().with_z(height as f32) + Vec3::new(0.5, 0.5, 0.0));
        }
    }
    None
}

impl CultistWallClimb {
    fn from_contact(client: &Client, player: Actor, destination: Vec2<f32>, tick: u64) -> Option<Self> {
        if player.attacking || stock_energy(client)? < 75.0 {
            return None;
        }
        let wall = observed_wall_contact(client)?;
        let heading = (destination - player.pos.xy()).try_normalized()?;
        if wall.dot(heading) < 0.2 {
            return None;
        }
        let landing = loaded_wall_ledge(client, player.pos, wall)?;
        let terrain = client.state().terrain();
        let body = BodyClearance::own(client)?;
        body.clear(&terrain, landing.xy(), landing.z as i32, landing.z as i32).then_some(Self {
            landing, wall, started_at: tick, starting_altitude: player.pos.z,
            climbed: false, jumped: false,
        })
    }

    fn still_active(
        &mut self, client: &Client, player: Actor, tick: u64, source: &str, trace: &mut Trace,
    ) -> Result<bool> {
        let energy = stock_energy(client).unwrap_or(0.0);
        let altitude_gain = player.pos.z - self.starting_altitude;
        if !self.climbed
            && matches!(client.current::<comp::CharacterState>(), Some(comp::CharacterState::Climb(_)))
        {
            self.climbed = true;
            trace.add(json!({"type":"native_cultist_wall_climb_observed","server_tick":tick,
                "source":source,"position":xyz(player.pos),"point":xyz(self.landing),"energy":energy}))?;
        }
        let arrived = self.climbed && player.grounded && altitude_gain >= 3.5
            && player.pos.distance_squared(self.landing) <= 9.0;
        let reason = if arrived {
            Some("grounded_on_ledge")
        } else if energy < 22.0 {
            Some("energy")
        } else if tick.saturating_sub(self.started_at) >= 96 {
            Some("bounded_time")
        } else if self.jumped && player.pos.z < self.landing.z - 0.45
            && observed_wall_contact(client).is_none_or(|wall| wall.dot(self.wall) < 0.75)
        {
            Some("lost_wall_contact")
        } else {
            None
        };
        if let Some(reason) = reason {
            trace.add(json!({"type":"native_cultist_wall_climb_ended","server_tick":tick,
                "source":source,"reason":reason,"position":xyz(player.pos),"point":xyz(self.landing),
                "climb_observed":self.climbed,"authoritative_grounded":player.grounded,
                "authoritative_altitude_gain":altitude_gain,"energy":energy}))?;
            return Ok(false);
        }
        Ok(true)
    }

    fn command(&self, client: &Client, player: Actor) -> Option<gamer::Command> {
        if stock_energy(client)? < 22.0 {
            return None;
        }
        let direction = if self.jumped && player.pos.z >= self.landing.z - 0.45 {
            let approach = self.landing.xy() - player.pos.xy();
            if approach.magnitude_squared() > 16.0 {
                return None;
            }
            approach.try_normalized()?
        } else {
            observed_wall_contact(client).filter(|wall| wall.dot(self.wall) >= 0.75)?
        };
        Some(gamer::Command {
            size: size_of::<gamer::Command>() as u32,
            kind: 1,
            direction: [direction.x.into(), direction.y.into(), 0.0],
            argument: u64::from(!self.jumped),
            ..Default::default()
        })
    }
}

struct CultistSurfaceCandidates {
    point: Vec3<f32>,
    count: usize,
    altitude_range: [f32; 2],
}

fn cultist_approach_risk(point: Vec2<f32>, hazards: &[Vec2<f32>]) -> f32 {
    hazards.iter().map(|hazard| (48.0 - point.distance(*hazard)).max(0.0))
        .fold(0.0, f32::max)
}

fn loaded_cultist_surface(
    client: &Client,
    from: Vec3<f32>,
    goal: Vec2<f32>,
    hazards: &[Vec2<f32>],
    rejected: &[Vec3<f32>],
) -> Option<CultistSurfaceCandidates> {
    let terrain = client.state().terrain();
    let center = overland::chunk(goal);
    if !(-1..=1).all(|x| {
        (-1..=1).all(|y| terrain.contains_key_real(center + Vec2::new(x, y)))
    }) {
        return None;
    }
    let center = goal.map(|value| value.floor() as i32);
    let offsets = [-112, -80, -48, -24, -8, 0, 8, 24, 48, 80, 112];
    let mut count = 0;
    let mut minimum_altitude = f32::INFINITY;
    let mut maximum_altitude = f32::NEG_INFINITY;
    let (point, _) = offsets
        .into_iter()
        .flat_map(|x| offsets.into_iter().map(move |y| center + Vec2::new(x, y)))
        .filter_map(|column| {
            let loaded = terrain.get_key_real(column.wpos_to_cpos())?;
            if loaded.meta().site()
                != Some(SiteKindMeta::Dungeon(DungeonKindMeta::Cultist))
            {
                return None;
            }
            let highest = loaded.get_max_z();
            let lowest = loaded.get_min_z().max(highest - 128);
            for height in (lowest..=highest).rev() {
                let block = terrain.get(column.with_z(height)).ok()?;
                if block.is_liquid() {
                    return None;
                }
                if !block.is_solid() {
                    continue;
                }
                let foot = column.with_z(height + 1);
                let dry_support = block.is_filled()
                    && (-1..=1).all(|x| {
                        (-1..=1).all(|y| {
                            let pad = foot + Vec3::new(x, y, 0);
                            terrain.get(pad - Vec3::unit_z()).is_ok_and(|support| {
                                support.is_solid() && support.is_filled() && !support.is_liquid()
                            }) && (0..2).all(|z| {
                                terrain.get(pad + Vec3::unit_z() * z)
                                    .is_ok_and(|air| !air.is_solid() && !air.is_liquid())
                            })
                        })
                    });
                return dry_support.then(|| foot.as_::<f32>() + Vec3::new(0.5, 0.5, 0.0));
            }
            None
        })
        .filter(|point| rejected.iter().all(|old| old.distance_squared(*point) >= 8.0_f32.powi(2)))
        .map(|point| {
            count += 1;
            minimum_altitude = minimum_altitude.min(point.z);
            maximum_altitude = maximum_altitude.max(point.z);
            let score = from.xy().distance(point.xy())
                + 2.4 * (point.z - from.z).max(0.0)
                + 0.16 * point.xy().distance(goal)
                + 2.0 * cultist_approach_risk(point.xy(), hazards);
            (point, score)
        })
        .min_by(|(_, left), (_, right)| left.total_cmp(right))?;
    Some(CultistSurfaceCandidates {
        point,
        count,
        altitude_range: [minimum_altitude, maximum_altitude],
    })
}

impl CultistSurfaceApproach {
    const NORMAL_VIEW: u32 = 6;
    const APPROACH_VIEW: u32 = 18;
    const APPROACH_RANGE: f32 = 512.0;

    fn observed_route_ranges(index: usize, points: usize) -> (f32, f32) {
        match (index, points) {
            (0, _) => (18.0, 24.0),
            (_, 40..) => (56.0, 60.0),
            _ => (28.0, 32.0),
        }
    }

    fn observed_route_ready(&self, index: usize, player: Actor, tick: u64) -> bool {
        !self.completed_observed_routes.contains(&index)
            && self.retry_observed_routes.get(&index).is_none_or(|(resume, stopped_at)| {
                tick >= *resume && stopped_at.is_none_or(|point| player.pos.distance_squared(point) >= 8.0_f32.powi(2))
            })
    }

    fn rearm_gain(&self, goal_distance: f32, position: Vec3<f32>) -> Option<(f32, f32)> {
        if !self.finished
            || self.rearmed
            || goal_distance > Self::APPROACH_RANGE
            || self.verified_surface_altitude.is_none()
        {
            return None;
        }
        let (retired_at, pad) = self.retired_surface?;
        let altitude_gain = position.z - retired_at.z;
        let approach_gain = retired_at.distance(pad) - position.distance(pad);
        (altitude_gain >= 80.0 && approach_gain >= 24.0).then_some((altitude_gain, approach_gain))
    }

    fn precedes_flank(&self, goal_distance: f32, position: Vec3<f32>) -> bool {
        let near_goal = goal_distance <= Self::APPROACH_RANGE;
        (!self.finished && (self.expanded_at.is_some() || near_goal))
            || (near_goal && self.verified_surface_altitude.is_some_and(|pad| position.z < pad))
            || self.rearm_gain(goal_distance, position).is_some()
    }

    fn finish(&mut self, client: &mut Client, tick: u64, reason: &str, trace: &mut Trace) -> Result<()> {
        let Some(requested_at) = self.expanded_at.take() else {
            return Ok(());
        };
        client.set_view_distances(common::ViewDistances {
            terrain: Self::NORMAL_VIEW,
            entity: Self::NORMAL_VIEW,
        });
        trace.add(json!({"type":"native_cultist_surface_approach_ended","server_tick":tick,
            "reason":reason,"elapsed_server_ticks":tick.saturating_sub(requested_at),
            "point":self.target.take().map(|target|xyz(target.point)),
            "restored_terrain_chunks":Self::NORMAL_VIEW}))?;
        self.finished = true;
        self.chaser = Chaser::default();
        self.wall_climb = None;
        self.observed_leg = None;
        self.historical_vantage = None;
        Ok(())
    }

    fn observed_route(
        &mut self,
        client: &Client,
        player: Actor,
        tick: u64,
        path: &[Vec3<f32>],
        trace: &mut Trace,
    ) -> Result<Option<Vec3<f32>>> {
        if !self.observed_route_ready(self.observed_route_index, player, tick) || path.len() < 2
        {
            return Ok(None);
        }
        let (join_range, leg_range) = Self::observed_route_ranges(self.observed_route_index, path.len());
        let foothold_radius = if self.observed_route_index == 0 { 1 } else { 2 };
        let vertical_range = if self.observed_route_index == 0 { 2 } else { 3 };
        let (start, range, intermediate_hops) = if let Some(leg) = &mut self.observed_leg {
            let remaining = player.pos.distance(leg.point);
            if leg.best_distance - remaining >= 1.0 {
                leg.best_distance = remaining;
                leg.improved_at = tick;
            }
            if player.grounded && remaining <= 2.4 {
                if leg.intermediate_hops == 0 {
                    (leg.index + 1, leg_range, 0)
                } else {
                    (leg.index, leg_range, leg.intermediate_hops)
                }
            } else {
                if tick.saturating_sub(leg.improved_at) < 450
                    && remaining <= (leg.initial_distance + 4.0).max(26.0)
                {
                    return Ok(Some(leg.point));
                }
                let rejoin = if player.grounded && self.observed_rejoins < 4 {
                    let displaced = remaining - leg.best_distance >= 8.0;
                    let first = if displaced { leg.index.saturating_sub(2) } else { leg.index + 1 };
                    let (count, range) = if displaced { (10, 32.0_f32) } else { (3, 24.0_f32) };
                    path.iter().enumerate().skip(first).take(count)
                        .map(|(index, point)| (index, player.pos.distance(*point)))
                        .filter(|(_, distance)| *distance <= range)
                        .min_by(|(_, left), (_, right)| left.total_cmp(right))
                        .map(|(index, _)| (index, range))
                } else {
                    None
                };
                if let Some((index, range)) = rejoin {
                    self.observed_rejoins += 1;
                    trace.add(json!({"type":"native_observed_surface_route_rejoin","server_tick":tick,
                        "previous_index":leg.index,"index":index,"position":xyz(player.pos)}))?;
                    (index, range, 0)
                } else {
                    trace.add(json!({"type":"native_observed_surface_route_ended","server_tick":tick,
                        "reason":"no_native_progress","index":leg.index,"point":xyz(leg.point),
                        "position":xyz(player.pos)}))?;
                    self.retry_observed_routes.insert(self.observed_route_index, (tick + 600, Some(player.pos)));
                    self.observed_leg = None;
                    self.chaser = Chaser::default();
                    return Ok(None);
                }
            }
        } else {
            let Some((index, _)) = path.iter().enumerate()
                .filter(|(_, point)| {
                    player.pos.distance_squared(**point) <= join_range.powi(2)
                        && (player.pos.z - point.z).abs() <= 24.0
                })
                .min_by(|(_, left), (_, right)| {
                    player.pos.distance_squared(**left).total_cmp(&player.pos.distance_squared(**right))
                })
            else {
                return Ok(None);
            };
            (index, leg_range, 0)
        };
        let Some(body) = BodyClearance::own(client) else {
            return Ok(None);
        };
        let terrain = client.state().terrain();
        let mut unresolved = None;
        for (index, recorded) in path.iter().enumerate().skip(start).take(4) {
            if player.pos.distance_squared(*recorded) > range.powi(2) {
                continue;
            }
            let cell = recorded.map(|value| value.floor() as i32);
            let recorded_offset = recorded.xy() - cell.xy().as_::<f32>();
            let foot_score = |point: Vec3<f32>| {
                point.xy().distance_squared(recorded.xy()) + 4.0 * (point.z - recorded.z).powi(2)
            };
            let point = (-foothold_radius..=foothold_radius)
                .flat_map(|x| (-foothold_radius..=foothold_radius).flat_map(move |y| {
                    (-vertical_range..=vertical_range).map(move |z| cell + Vec3::new(x, y, z))
                }))
                .filter(|foot| terrain.contains_key_real(foot.xy().wpos_to_cpos()) && dry_floor(&terrain, *foot))
                .flat_map(|foot| {
                    [recorded_offset, Vec2::broadcast(0.5)].into_iter()
                        .map(move |offset| (foot.xy().as_::<f32>() + offset).with_z(foot.z as f32))
                })
                .filter(|point| body.clear(&terrain, point.xy(), point.z as i32, point.z as i32))
                .min_by(|left, right| foot_score(*left).total_cmp(&foot_score(*right)));
            if let Some(point) = point.filter(|point| player.pos.distance_squared(*point) > 2.4_f32.powi(2)) {
                let distance = player.pos.distance(point);
                self.observed_leg = Some(ObservedSurfaceLeg {
                    index,
                    point,
                    initial_distance: distance,
                    best_distance: distance,
                    improved_at: tick,
                    intermediate_hops: 0,
                });
                if self.retry_observed_routes.remove(&self.observed_route_index).is_some() {
                    self.observed_rejoins = 0;
                }
                self.chaser = Chaser::default();
                trace.add(json!({"type":"native_observed_surface_route_leg","server_tick":tick,
                    "index":index,"recorded_point":xyz(*recorded),"verified_foothold":xyz(point),
                    "alternative_history":self.observed_route_index != 0,"history_index":self.observed_route_index,
                    "position":xyz(player.pos)}))?;
                return Ok(Some(point));
            }
            unresolved.get_or_insert((index, *recorded));
        }
        if self.observed_route_index != 0 && player.grounded && intermediate_hops < 3
            && let Some((index, recorded)) = unresolved
            && let Some(point) = {
                let delta = recorded.xy() - player.pos.xy();
                let heading = delta.try_normalized().unwrap_or_else(Vec2::unit_x);
                let horizon = delta.magnitude().clamp(3.5, 12.0);
                let search = FootholdSearch::Lane { uphill: recorded.z > player.pos.z + 3.0 };
                [(0.0_f32, 1.0_f32), (40.0, 1.0), (-40.0, 1.0), (0.0, 0.65)]
                    .into_iter().filter_map(|(angle, scale)| {
                        let (sine, cosine) = angle.to_radians().sin_cos();
                        let lane = heading * cosine + Vec2::new(-heading.y, heading.x) * sine;
                        connected_overland_foothold(client, player, lane, horizon * scale, search).target
                    })
                    .filter(|point| {
                        let foot = point.map(|value| value.floor() as i32);
                        player.pos.distance_squared(*point) > 4.0
                            && point.distance(recorded) + 1.5 < player.pos.distance(recorded)
                            && dry_floor(&terrain, foot)
                            && body.clear(&terrain, point.xy(), foot.z, foot.z)
                    })
                    .min_by(|left, right| left.distance_squared(recorded).total_cmp(&right.distance_squared(recorded)))
            }
        {
            let distance = player.pos.distance(point);
            self.observed_leg = Some(ObservedSurfaceLeg {
                index, point, initial_distance: distance, best_distance: distance,
                improved_at: tick, intermediate_hops: intermediate_hops + 1,
            });
            if self.retry_observed_routes.remove(&self.observed_route_index).is_some() {
                self.observed_rejoins = 0;
            }
            self.chaser = Chaser::default();
            trace.add(json!({"type":"native_observed_surface_intermediate","server_tick":tick,
                "history_index":self.observed_route_index,"index":index,"recorded_point":xyz(recorded),
                "verified_foothold":xyz(point),"position":xyz(player.pos)}))?;
            return Ok(Some(point));
        }
        if self.observed_leg.take().is_some() {
            if start == path.len() {
                self.completed_observed_routes.insert(self.observed_route_index);
            } else {
                self.retry_observed_routes.insert(self.observed_route_index, (tick + 600, None));
            }
            self.chaser = Chaser::default();
            trace.add(json!({"type":"native_observed_surface_route_ended","server_tick":tick,
                "reason":if start == path.len() { "arrived" } else { "loaded_foothold_unavailable" },
                "index":start,"position":xyz(player.pos),
                "first_unresolved":unresolved.map(|(_, point)|xyz(point))}))?;
        }
        Ok(None)
    }

    fn aim(
        &mut self,
        client: &mut Client,
        player: Actor,
        goal: Vec2<f32>,
        observed_paths: &[&[Vec3<f32>]],
        observed_rim: Option<Vec3<f32>>,
        hazards: &[Vec2<f32>],
        tick: u64,
        available: bool,
        trace: &mut Trace,
    ) -> Result<Option<Vec3<f32>>> {
        let distance = player.pos.xy().distance(goal);
        let near_history = distance <= 900.0 && observed_paths.iter().any(|path| {
            path.iter().any(|point| player.pos.distance_squared(*point) <= 56.0_f32.powi(2))
        });
        if available && player.grounded && distance <= 200.0 && !self.tried_historical_vantage {
            let progress = self.local_surface_progress.get_or_insert((distance, player.pos.z, tick));
            if progress.0 - distance >= 6.0 || player.pos.z - progress.1 >= 4.0 {
                *progress = (progress.0.min(distance), progress.1.max(player.pos.z), tick);
            }
            if tick >= self.next_vantage_probe && tick.saturating_sub(progress.2) >= 1_800
                && let Some(body) = BodyClearance::own(client)
            {
                self.next_vantage_probe = tick + 180;
                let terrain = client.state().terrain();
                let point = observed_paths.iter().flat_map(|path| path.iter().copied())
                    .filter(|point| {
                        (12.0..=64.0).contains(&(point.z - player.pos.z))
                            && player.pos.xy().distance_squared(point.xy()) <= 96.0_f32.powi(2)
                            && point.xy().distance(goal) <= distance + 24.0
                    })
                    .filter_map(|point| resolve_observed_center(&terrain, point, body))
                    .min_by(|left, right| left.distance_squared(player.pos).total_cmp(&right.distance_squared(player.pos)));
                if let Some(point) = point {
                    self.tried_historical_vantage = true;
                    self.historical_vantage = Some(point);
                    self.observed_leg = None;
                    self.finished = false;
                    self.verified_surface_altitude = Some(point.z);
                    self.chaser = Chaser::default();
                    self.target = Some(SurfaceFoothold {
                        point, selected_at: tick, best_distance: point.distance(player.pos),
                        improved_at: tick, ascent: None, attempted_ascent: Vec::new(),
                    });
                    trace.add(json!({"type":"native_historical_surface_vantage_selected","server_tick":tick,
                        "position":xyz(player.pos),"verified_foothold":xyz(point)}))?;
                }
            }
        }
        if self.finished {
            if !available || !player.grounded {
                return Ok(None);
            }
            let Some((altitude_gain, approach_gain)) = self.rearm_gain(distance, player.pos) else {
                return Ok(None);
            };
            trace.add(json!({"type":"native_cultist_surface_rearmed","server_tick":tick,
                "position":xyz(player.pos),"previous_retirement":self.retired_surface.map(|(position,_)|xyz(position)),
                "previous_verified_foothold":self.retired_surface.map(|(_,point)|xyz(point)),
                "authoritative_altitude_gain":altitude_gain,"authoritative_approach_gain":approach_gain}))?;
            self.finished = false;
            self.rearmed = true;
            self.retired_surface = None;
            self.next_probe = tick;
        }
        if self.expanded_at.is_none() && available && (distance <= Self::APPROACH_RANGE || near_history) {
            client.set_view_distances(common::ViewDistances {
                terrain: Self::APPROACH_VIEW,
                entity: Self::NORMAL_VIEW,
            });
            self.expanded_at = Some(tick);
            trace.add(json!({"type":"native_cultist_view_requested","server_tick":tick,
                "position":xyz(player.pos),"goal":[goal.x,goal.y],"terrain_chunks":Self::APPROACH_VIEW,
                "entity_chunks":Self::NORMAL_VIEW}))?;
        }
        let Some(requested_at) = self.expanded_at else {
            return Ok(None);
        };
        if distance > 576.0 && !(distance <= 900.0 && (near_history || self.observed_leg.is_some())) {
            self.retired_surface = self.target.as_ref().map(|target| (player.pos, target.point));
            self.finish(client, tick, "left_approach_range", trace)?;
            return Ok(None);
        }
        if let Some(target) = &mut self.target {
            let remaining = player.pos.distance(target.point);
            if target.best_distance - remaining >= 4.0 {
                target.best_distance = remaining;
                target.improved_at = tick;
            }
        }
        if available && self.wall_climb.is_none() && self.historical_vantage.is_none()
            && self.target.as_ref().is_none_or(|target| target.ascent.is_none())
        {
            if self.observed_leg.is_none() {
                let route_score = |index, path: &[Vec3<f32>]| {
                    let (join_range, _) = Self::observed_route_ranges(index, path.len());
                    let join_distance = path.iter()
                        .filter(|point| (player.pos.z - point.z).abs() <= 24.0)
                        .map(|point| player.pos.distance(*point))
                        .filter(|distance| *distance <= join_range)
                        .min_by(f32::total_cmp)?;
                    let rim_cost = observed_rim.filter(|_| distance <= 300.0)
                        .zip(path.last()).map_or(0.0, |(rim, endpoint)| endpoint.distance(rim).min(100.0) * 0.35);
                    let risk = path.last().map_or(0.0, |endpoint| cultist_approach_risk(endpoint.xy(), hazards));
                    Some(join_distance + rim_cost + 2.0 * risk)
                };
                let index = observed_paths.iter().enumerate()
                    .filter(|(index, path)| path.len() >= 2 && self.observed_route_ready(*index, player, tick))
                    .filter_map(|(index, path)| route_score(index, path).map(|score| (index, score)))
                    .min_by(|(_, left), (_, right)| left.total_cmp(right))
                    .map_or(0, |(index, _)| index);
                if index != self.observed_route_index {
                    self.observed_route_index = index;
                    self.observed_rejoins = 0;
                }
            }
            let path = observed_paths.get(self.observed_route_index).copied().unwrap_or_default();
            if let Some(point) = self.observed_route(client, player, tick, path, trace)? {
                return Ok(Some(point));
            }
        }
        if let Some(target) = &mut self.target {
            let remaining = player.pos.distance(target.point);
            let quiet = tick.saturating_sub(target.improved_at);
            let reason = if player.grounded && remaining <= 3.0 {
                Some("arrived")
            } else if tick.saturating_sub(target.selected_at) >= 21_600 {
                Some("bounded_time")
            } else if quiet >= 1_800 {
                Some("no_authoritative_progress")
            } else if !client.state().terrain().contains_key_real(overland::chunk(target.point.xy())) {
                Some("target_terrain_unloaded")
            } else {
                None
            };
            if let Some(reason) = reason {
                if self.historical_vantage == Some(target.point) {
                    trace.add(json!({"type":"native_historical_surface_vantage_ended","server_tick":tick,
                        "reason":reason,"position":xyz(player.pos),"point":xyz(target.point)}))?;
                    self.historical_vantage = None;
                    self.target = None;
                    self.chaser = Chaser::default();
                    self.wall_climb = None;
                    self.next_probe = tick;
                    return Ok(None);
                }
                if matches!(reason, "no_authoritative_progress" | "bounded_time")
                    && distance <= Self::APPROACH_RANGE && self.rejected_footholds.len() < 4
                {
                    self.rejected_footholds.push(target.point);
                    trace.add(json!({"type":"native_cultist_surface_foothold_rejected","server_tick":tick,
                        "reason":reason,"position":xyz(player.pos),"point":xyz(target.point)}))?;
                    self.expanded_at = Some(tick);
                    self.target = None;
                    self.verified_surface_altitude = None;
                    self.observed_leg = None;
                    self.chaser = Chaser::default();
                    self.wall_climb = None;
                    self.wall_climb_tried = false;
                    self.next_probe = tick;
                    return Ok(None);
                }
                self.retired_surface = Some((player.pos, target.point));
                self.finish(client, tick, reason, trace)?;
                return Ok(None);
            }
            if let Some(climb) = &mut self.wall_climb {
                if climb.still_active(client, player, tick, "cultist_surface", trace)? {
                    return Ok(available.then_some(climb.landing));
                }
                self.wall_climb = None;
                self.chaser = Chaser::default();
            }
            if let Some(ascent) = &mut target.ascent {
                let altitude_gain = player.pos.z - ascent.starting_altitude;
                let reached = advance_connected_steps(&mut ascent.path, player);
                if reached > 0 {
                    self.chaser = Chaser::default();
                    if reached > 1 {
                        trace.add(json!({"type":"native_cultist_ascent_rejoined","server_tick":tick,
                            "position":xyz(player.pos),"matched_step_count":reached,
                            "next_point":ascent.path.front().copied().map(xyz)}))?;
                    }
                }
                let arrived = player.grounded
                    && player.pos.distance_squared(ascent.point) <= 9.0
                    && altitude_gain >= 3.0 && ascent.path.is_empty();
                if arrived || tick.saturating_sub(ascent.started_at) >= 600 {
                    trace.add(json!({"type":"native_cultist_ascent_ended","server_tick":tick,
                        "reason":if arrived { "arrived" } else { "bounded_time" },
                        "position":xyz(player.pos),"point":xyz(ascent.point),
                        "authoritative_altitude_gain":altitude_gain}))?;
                    target.ascent = None;
                    self.chaser = Chaser::default();
                }
            }
            if available
                && player.grounded
                && target.ascent.is_none()
                && quiet >= 600
                && target.point.z - player.pos.z >= 16.0
                && tick >= self.next_probe
                && let Some(heading) = (target.point.xy() - player.pos.xy()).try_normalized()
            {
                self.next_probe = tick + 120;
                if !self.wall_climb_tried
                    && !player.attacking
                    && quiet + 96 < 1_800
                    && tick.saturating_sub(target.selected_at) + 96 < 7_200
                    && let Some(energy) = stock_energy(client).filter(|energy| *energy >= 75.0)
                    && let Some(wall) = observed_wall_contact(client).filter(|wall| wall.dot(heading) >= 0.2)
                    && let Some(landing) = loaded_wall_ledge(client, player.pos, wall)
                {
                    self.wall_climb_tried = true;
                    self.wall_climb = Some(CultistWallClimb {
                        landing,
                        wall,
                        started_at: tick,
                        starting_altitude: player.pos.z,
                        jumped: false,
                        climbed: false,
                    });
                    trace.add(json!({"type":"native_cultist_wall_climb_selected","server_tick":tick,
                        "position":xyz(player.pos),"point":xyz(landing),"wall":[wall.x,wall.y],"energy":energy}))?;
                    return Ok(Some(landing));
                }
                if target.attempted_ascent.len() < 6 {
                    let foothold = connected_overland_foothold(
                    client,
                    player,
                    heading,
                    15.0,
                    FootholdSearch::Ascent(target.point, &target.attempted_ascent),
                    );
                    if let Some(point) = foothold.target {
                        target.attempted_ascent.push(point);
                        let step_count = foothold.path.len();
                        target.ascent = Some(AscentFoothold {
                            point,
                            path: foothold.path,
                            started_at: tick,
                            starting_altitude: player.pos.z,
                        });
                        self.chaser = Chaser::default();
                        trace.add(json!({"type":"native_cultist_ascent_selected","server_tick":tick,
                            "position":xyz(player.pos),"point":xyz(point),"surface_goal":xyz(target.point),
                            "estimated_altitude_gain":point.z-player.pos.z,"ground_seed_count":foothold.seeds,
                            "visited_cell_count":foothold.visited,"connected_steps":step_count,
                            "first_connected_step":target.ascent.as_ref().and_then(|ascent| ascent.path.front()).copied().map(xyz)}))?;
                    }
                }
            }
            return Ok(available.then(|| {
                target.ascent.as_ref().map_or(target.point, |ascent| ascent.path.front().copied().unwrap_or(ascent.point))
            }));
        }
        if tick.saturating_sub(requested_at) >= 3_600 {
            self.finish(client, tick, "no_loaded_surface_foothold", trace)?;
            return Ok(None);
        }
        if available && player.grounded && tick >= self.next_probe {
            self.next_probe = tick + 120;
            if let Some(candidates) = loaded_cultist_surface(client, player.pos, goal, hazards, &self.rejected_footholds) {
                let point = candidates.point;
                self.verified_surface_altitude = Some(point.z);
                self.target = Some(SurfaceFoothold {
                    point,
                    selected_at: tick,
                    best_distance: player.pos.distance(point),
                    improved_at: tick,
                    ascent: None,
                    attempted_ascent: Vec::new(),
                });
                trace.add(json!({"type":"native_cultist_surface_foothold","server_tick":tick,
                    "position":xyz(player.pos),"point":xyz(point),"goal":[goal.x,goal.y],
                    "candidate_count":candidates.count,"candidate_altitude_range":candidates.altitude_range,
                    "client_terrain_chunks":client.view_distance(),"loaded_distance":client.loaded_distance()}))?;
                return Ok(Some(point));
            }
        }
        Ok(None)
    }
}

#[derive(Clone, Copy, PartialEq)]
enum LocalGoalSource {
    Escape,
    Precontact,
    DungeonPortal,
    DungeonExploration,
    DungeonDescent,
    ObservedCultistCenter,
    Campfire(u64),
    Cauldron(Vec3<i32>),
    RepairBench(Vec3<i32>),
    Chest(Vec3<i32>),
    Hunter(u64),
    TownScout,
    Supply(Vec3<i32>),
    SupplyScout(Vec3<f32>),
    CultistSurface(Vec3<f32>),
    UphillClimb,
    UphillBacktrack,
    UphillDetour,
}

impl LocalGoalSource {
    fn name(self) -> &'static str {
        match self {
            Self::Escape => "escape",
            Self::Precontact => "precontact",
            Self::DungeonPortal => "dungeon_portal",
            Self::DungeonExploration => "dungeon_exploration",
            Self::DungeonDescent => "dungeon_descent",
            Self::ObservedCultistCenter => "observed_cultist_center",
            Self::Campfire(_) => "campfire",
            Self::Cauldron(_) => "cauldron",
            Self::RepairBench(_) => "repair_bench",
            Self::Chest(_) => "chest",
            Self::Hunter(_) => "hunter",
            Self::TownScout => "town_scout",
            Self::Supply(_) => "supply",
            Self::SupplyScout(_) => "supply_scout",
            Self::CultistSurface(_) => "cultist_surface",
            Self::UphillClimb => "uphill_climb",
            Self::UphillBacktrack => "uphill_backtrack",
            Self::UphillDetour => "uphill_detour",
        }
    }

    fn optional_anchor(self, campfire: Option<(u64, Vec3<f32>)>) -> Option<Vec3<f32>> {
        match self {
            Self::Campfire(_) => campfire.map(|(_, position)| position),
            Self::Cauldron(block) | Self::Supply(block) => {
                Some(block.as_::<f32>() + Vec3::broadcast(0.5))
            }
            Self::SupplyScout(point) => Some(point),
            _ => None,
        }
    }
}

struct Gamer {
    chaser: Chaser,
    waypoint: Option<Waypoint>,
    ground_probe: (usize, usize),
    candidate_id: u64,
    next_action: u64,
}

impl Gamer {
    fn new() -> Self {
        Self {
            chaser: Chaser::default(),
            waypoint: None,
            ground_probe: (0, 0),
            candidate_id: 1,
            next_action: 1,
        }
    }

    fn reroute(&mut self) {
        self.candidate_id = self.candidate_id % OVERLAND_LANES.len() as u64 + 1;
        self.chaser = Chaser::default();
        self.waypoint = None;
    }

    fn overland_waypoint(
        &mut self,
        client: &Client,
        player: Actor,
        destination: Vec2<f32>,
        uphill: bool,
    ) -> Option<(Vec3<f32>, bool, bool)> {
        if let Some(waypoint) = self.waypoint {
            let reached = player.pos.xy().distance_squared(waypoint.position.xy()) <= 4.0
                && (player.pos.z - waypoint.position.z).abs() <= 3.0;
            if waypoint.destination == destination && waypoint.uphill == uphill && !reached {
                return Some((waypoint.position, false, waypoint.loaded_connected));
            }
            self.waypoint = None;
            self.chaser = Chaser::default();
            if reached {
                self.candidate_id = 1;
            }
        }
        self.ground_probe = (0, 0);
        let difference = destination - player.pos.xy();
        let heading = difference.try_normalized()?;
        let (angle, horizon) = OVERLAND_LANES[self.candidate_id as usize - 1];
        let (sine, cosine) = angle.to_radians().sin_cos();
        let lane = heading * cosine + Vec2::new(-heading.y, heading.x) * sine;
        let horizon = difference.magnitude().min(horizon);
        let search = connected_overland_foothold(
            client, player, lane, horizon, FootholdSearch::Lane { uphill },
        );
        self.ground_probe = (search.seeds, search.visited);
        let (position, loaded_connected) = if let Some(position) = search.target {
            (position, true)
        } else if search.seeds == 0 {
            // The stock Chaser has its own loaded start-Z correction. Give it
            // a real local target without asserting the target is connected.
            let position = [10.0_f32, 6.0, 14.0].into_iter().find_map(|distance| {
                let near = player.pos.xy() + lane * distance.min(horizon);
                foothold(client, player.pos.z, near).filter(|point| {
                    point.xy().distance(player.pos.xy()) > 1.8
                        && (point.z - player.pos.z).abs() <= 6.0
                        && (!uphill || point.z >= player.pos.z - 3.0)
                })
            })?;
            (position, false)
        } else {
            return None;
        };
        self.waypoint = Some(Waypoint {
            destination,
            position,
            loaded_connected,
            uphill,
            first_step: search.first_step,
        });
        Some((position, true, loaded_connected))
    }

    fn terrain_move(
        chaser: &mut Chaser,
        client: &Client,
        player: Actor,
        target: Vec3<f32>,
        require_native_route: bool,
        verified_ground_fallback: bool,
    ) -> Option<gamer::Command> {
        let terrain = client.state().terrain();
        let physics = client.current::<comp::PhysicsState>();
        let traversal = TraversalConfig {
            node_tolerance: 0.7,
            slow_factor: 0.5,
            on_ground: physics
                .as_ref()
                .is_some_and(|state| state.on_ground.is_some()),
            in_liquid: physics
                .as_ref()
                .is_some_and(|state| state.in_liquid().is_some()),
            min_tgt_dist: 0.7,
            moving_body: client.current::<comp::Body>(),
            vectored_propulsion: false,
            is_target_loaded: true,
        };
        let (bearing, _, _) = chaser.chase(
            &*terrain,
            player.pos,
            player.vel,
            target,
            traversal,
            &Time(client.state().get_time()),
        )?;
        let direction = bearing.xy().try_normalized()?;
        let missing_route = require_native_route && chaser.get_route().is_none();
        if missing_route {
            let end = (player.pos.xy() + direction * 5.0).with_z(player.pos.z.floor());
            if !verified_ground_fallback || !player.grounded || player.vel.xy().magnitude_squared() > 100.0
                || !BodyClearance::own(client).is_some_and(|body| {
                    cultist_drop_approach(&terrain, player.pos, end, body)
                })
            {
                return None;
            }
        }
        Some(gamer::Command {
            size: size_of::<gamer::Command>() as u32,
            kind: 1,
            direction: [direction.x.into(), direction.y.into(), 0.0],
            argument: u64::from(!missing_route && bearing.z > 0.35),
            ..Default::default()
        })
    }
}

fn observed(goal: Vec2<f32>, player: Actor) -> gamer::View {
    gamer::View {
        size: size_of::<gamer::View>() as u32,
        version: 1,
        family: 0,
        flags: u32::from(player.alive)
            | (u32::from(player.attacking) << 1)
            | (u32::from(player.wielding) << 2),
        sequence: 0,
        uid: player.uid,
        target_uid: 0,
        slot: -1,
        item_count: 0,
        reserved: 0,
        position: xyz(player.pos),
        home: xyz(player.pos),
        goal: xyz(goal.with_z(player.pos.z)),
        target: [0.0; 3],
        health: player.health.into(),
        target_health: 0.0,
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum ArenaRoll { Beam, Husk }

fn move_action(
    game: &mut NativeGame,
    core: &mut gamer::Host,
    command: gamer::Command,
    id: u64,
    observation_sequence: u64,
    begin: Authority,
    ticks: u64,
    native_move_strength: f32,
    arena_roll: Option<ArenaRoll>,
    glide: &mut GlideDescent,
    sneak_enemy: Option<u64>,
    escape_enemy: Option<u64>,
    escape_roll: &mut EscapeRoll,
    moving_potion: &mut MovingPotion,
    trace: &mut Trace,
) -> Result<u64> {
    let initial = begin
        .player
        .ok_or("missing authoritative movement baseline")?;
    let packet = core.start(id, command)?;
    if !core.deliver(&packet)? {
        return Err("the current movement dispatch was not admitted".into());
    }
    trace.add(json!({"type":"native_action_started","action_id":id,"action":"move","server_tick":begin.tick,
        "core_request_id":packet.packet.request_id,"core_observation_sequence":observation_sequence,
        "direction":command.direction,"jump":command.argument == 1,"client_tick_limit":ticks,
        "native_move_strength":native_move_strength,"native_beam_roll":arena_roll == Some(ArenaRoll::Beam),
        "native_husk_roll":arena_roll == Some(ArenaRoll::Husk),
        "authoritative_position":xyz(initial.pos)}))?;
    let drink_requested = escape_enemy.is_some() && moving_potion.begin(game, begin, id, trace)?;
    let [x, y, _] = command.direction;
    let mut inputs = comp::ControllerInputs {
        move_dir: Vec2::new(x as f32, y as f32) * native_move_strength,
        ..Default::default()
    };
    inputs.look_dir = common::util::Dir::from_unnormalized(Vec3::new(x as f32, y as f32, 0.0))
        .ok_or("invalid movement direction")?;
    if command.argument == 1 {
        game.client
            .handle_input(comp::InputKind::Jump, true, None, None);
    }
    let mut used = 0;
    let mut roll_observed = false;
    for _ in 0..ticks {
        if used > 0
            && let Some(enemy) = sneak_enemy
        {
            let sample = game.authority()?;
            if !game
                .player()
                .is_some_and(|player| safe_sneak_bypass(game, player, sample, enemy))
            {
                break;
            }
        }
        let arena_roll_pressed = arena_roll.is_some() && used == 0;
        if arena_roll_pressed {
            game.client.handle_input(comp::InputKind::Roll, true, None, None);
        }
        let pressed_roll = if arena_roll.is_none() && !(drink_requested && used == 0)
            && let Some(enemy) = escape_enemy
        {
            let sample = game.authority()?;
            escape_roll.begin(game, sample, enemy, id, inputs.move_dir)
        } else {
            false
        };
        let tick = glide
            .update(game, trace)
            .and_then(|()| game.tick(inputs.clone()));
        if pressed_roll || arena_roll_pressed {
            game.client
                .handle_input(comp::InputKind::Roll, false, None, None);
        }
        if let Err(error) = tick {
            core.unknown()?;
            return Err(error);
        }
        let observed = game.authority()?;
        if let Some(arena_roll) = arena_roll && !roll_observed
            && matches!(game.client.current::<comp::CharacterState>(), Some(comp::CharacterState::Roll(_)))
        {
            roll_observed = true;
            let event = match arena_roll {
                ArenaRoll::Beam => "native_mindflayer_beam_roll_observed",
                ArenaRoll::Husk => "native_mindflayer_husk_roll_observed",
            };
            trace.add(json!({"type":event,"server_tick":observed.tick,
                "action_id":id,"uid":initial.uid,"position":observed.player.map(|player|xyz(player.pos))}))?;
        }
        escape_roll.observe(game, observed.tick, escape_enemy, trace)?;
        moving_potion.observe(game, observed, trace)?;
        used += 1;
        if used == 4 && command.argument == 1 {
            game.client
                .handle_input(comp::InputKind::Jump, false, None, None);
        }
    }
    game.client
        .handle_input(comp::InputKind::Jump, false, None, None);
    let final_sample = match game.authority_after(begin.tick) {
        Ok(sample) => sample,
        Err(error) => {
            core.unknown()?;
            return Err(error);
        }
    };
    let Some(player) = final_sample
        .player
        .filter(|player| player.uid == initial.uid)
    else {
        core.unknown()?;
        return Err("the server no longer has the controlled player".into());
    };
    let delta = player.pos - initial.pos;
    let forward = f64::from(delta.x) * x + f64::from(delta.y) * y;
    let confirmed = forward >= 0.08;
    core.frame(final_sample.tick, final_sample.simulation_ns)?;
    core.complete(final_sample.tick, final_sample.simulation_ns, confirmed)?;
    trace.add(json!({"type":"native_action_receipt","action_id":id,"action":"move","server_tick":final_sample.tick,
        "core_request_id":packet.packet.request_id,
        "confirmed":confirmed,"forward_distance":forward,"authoritative_position":xyz(player.pos),
        "authoritative_grounded":player.grounded,"authoritative_velocity":xyz(player.vel),"alive":player.alive}))?;
    Ok(used)
}

#[derive(Clone, Copy)]
struct BowTarget {
    entity: specs::Entity,
    actor: Actor,
    center: Vec3<f32>,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum CombatReason {
    Mindflayer,
    MindflayerHusk,
    RecentAttacker,
    WithdrawingFromWolf,
    NearbyEnemy,
    PortalDefense,
    CrossbowClearance,
}

impl CombatReason {
    fn range(self) -> f32 {
        match self {
            Self::Mindflayer => 40.0,
            Self::MindflayerHusk => 35.0,
            Self::NearbyEnemy => 16.0,
            Self::RecentAttacker | Self::WithdrawingFromWolf | Self::PortalDefense
                | Self::CrossbowClearance => 24.0,
        }
    }

    fn label(self) -> &'static str {
        match self {
            Self::Mindflayer => "mindflayer",
            Self::MindflayerHusk => "native_mindflayer_husk",
            Self::RecentAttacker => "recent_native_attacker",
            Self::WithdrawingFromWolf => "stock_wolf_during_withdrawal",
            Self::NearbyEnemy => "nearby_dungeon_enemy",
            Self::PortalDefense => "dungeon_enemy_after_portal_timeout",
            Self::CrossbowClearance => "stock_cultist_crossbow_clearance",
        }
    }
}

fn visible_bow_target(
    client: &Client,
    player: Actor,
    entity: specs::Entity,
    range: f32,
) -> Option<BowTarget> {
    let ecs = client.state().ecs();
    let target = actor(ecs, entity)?;
    if !target.alive || target.health <= 0.0 || target.uid == player.uid {
        return None;
    }
    let bodies = ecs.read_storage::<comp::Body>();
    let scales = ecs.read_storage::<comp::Scale>();
    let height = bodies.get(entity)?.height() * scales.get(entity).map_or(1.0, |scale| scale.0);
    let center = target.pos + Vec3::unit_z() * (height * 0.45);
    visible(client, player.pos, center, range).then_some(BowTarget {
        entity,
        actor: target,
        center,
    })
}

fn bow_target_by_uid(client: &Client, player: Actor, uid: u64, range: f32) -> Option<BowTarget> {
    let uid = Uid(std::num::NonZeroU64::new(uid)?);
    let entity = client
        .state()
        .ecs()
        .read_resource::<common::uid::IdMaps>()
        .uid_entity(uid)?;
    visible_bow_target(client, player, entity, range)
}

fn recent_attacker(
    game: &NativeGame,
    player: Actor,
    sample: Authority,
    bursts: &std::collections::HashMap<u64, u8>,
    disengaging: Option<u64>,
    action: u64,
) -> Option<(BowTarget, CombatReason)> {
    let actual = sample
        .player
        .filter(|actual| actual.alive && actual.uid == player.uid)?;
    let threat = game.recent_threat.as_ref()?;
    let used = bursts.get(&threat.attacker).copied().unwrap_or(0);
    if player.health.min(actual.health) < 80.0
        || sample.tick.saturating_sub(threat.tick) > 90
        || threat.amount < -18.0
        || used >= 3
        || (used == 0 && bursts.len() >= 16)
    {
        return None;
    }
    let target = bow_target_by_uid(
        &game.client,
        player,
        threat.attacker,
        CombatReason::RecentAttacker.range(),
    )?;
    if let Some(enemy) = disengaging {
        let bodies = game.client.state().ecs().read_storage::<comp::Body>();
        let stock_wolf = matches!(bodies.get(target.entity), Some(comp::Body::QuadrupedMedium(body))
            if body.species == comp::body::quadruped_medium::Species::Wolf);
        let reason = CombatReason::WithdrawingFromWolf;
        let distance = player.pos.xy().distance_squared(target.actor.pos.xy());
        let supported = bow_movement(&game.client, player, target.actor, reason, action);
        (enemy == target.actor.uid
            && used == 0
            && stock_wolf
            && player.grounded
            && actual.grounded
            && target.actor.health <= 110.0
            && distance >= 8.0_f32.powi(2)
            && outward_bow_lane(player, target.actor, supported))
        .then_some((target, reason))
    } else {
        (target.actor.health <= 80.0 && target.actor.pos.distance_squared(player.pos) >= 36.0)
            .then_some((target, CombatReason::RecentAttacker))
    }
}

fn outward_bow_lane(player: Actor, target: Actor, direction: Vec2<f32>) -> bool {
    (player.pos.xy() - target.pos.xy())
        .try_normalized()
        .is_some_and(|outward| direction.dot(outward) >= 0.25)
}

fn crossbow_clearance_safe(
    game: &NativeGame,
    player: Actor,
    sample: Authority,
    target: BowTarget,
    movement: Vec2<f32>,
) -> bool {
    let ecs = game.client.state().ecs();
    let bodies = ecs.read_storage::<comp::Body>();
    let alignments = ecs.read_storage::<comp::Alignment>();
    if !matches!(bodies.get(target.entity), Some(comp::Body::Object(comp::body::object::Body::Crossbow)))
        || !matches!(alignments.get(target.entity), Some(comp::Alignment::Enemy))
    {
        return false;
    }
    if !player.grounded
        || player.health < 80.0
        || sample.bow.is_none()
        || !sample.player.is_some_and(|actual| {
            actual.uid == player.uid && actual.alive && actual.grounded && actual.health >= 80.0
        })
        || game.recent_threat.as_ref().is_some_and(|threat| sample.tick.saturating_sub(threat.tick) <= 120)
        || player.pos.xy().distance_squared(target.actor.pos.xy()) < 8.0_f32.powi(2)
        || !outward_bow_lane(player, target.actor, movement)
        || visible_navigation_enemies(&game.client, player, Some(16.0))
            .iter().any(|(enemy, _)| enemy.uid != target.actor.uid)
    {
        return false;
    }
    let Some(origin) = bow_origin(&game.client, player) else {
        return false;
    };
    let terrain = game.client.state().terrain();
    let (distance, hit) = terrain
        .ray(origin, target.center)
        .until(|block| block.is_solid())
        .max_iter(128)
        .cast();
    matches!(hit, Ok(None)) && distance >= origin.distance(target.center)
}

fn crossbow_clearance(
    game: &NativeGame,
    player: Actor,
    sample: Authority,
    uid: u64,
    bursts: &std::collections::HashMap<u64, u8>,
    action: u64,
) -> Option<(BowTarget, CombatReason)> {
    let used = bursts.get(&uid).copied().unwrap_or(0);
    if used >= 2 || (used == 0 && bursts.len() >= 16) {
        return None;
    }
    let reason = CombatReason::CrossbowClearance;
    let target = bow_target_by_uid(&game.client, player, uid, reason.range())?;
    let movement = bow_movement(&game.client, player, target.actor, reason, action);
    (crossbow_clearance_safe(game, player, sample, target, movement)
        && bow_aim(&game.client, player, target).is_some())
        .then_some((target, reason))
}

fn nearby_dungeon_enemy(client: &Client, player: Actor, reason: CombatReason) -> Option<BowTarget> {
    let ecs = client.state().ecs();
    let entities = ecs.entities();
    let alignments = ecs.read_storage::<comp::Alignment>();
    let bodies = ecs.read_storage::<comp::Body>();
    let positions = ecs.read_storage::<comp::Pos>();
    (&entities, &alignments, &bodies, &positions).join()
        .filter(|(_, alignment, body, position)| {
            **alignment == comp::Alignment::Enemy
                && !matches!(body, comp::Body::BipedLarge(body) if body.species == comp::body::biped_large::Species::Mindflayer)
                && position.0.distance_squared(player.pos) <= reason.range().powi(2)
        })
        .filter_map(|(entity, _, _, _)| visible_bow_target(client, player, entity, reason.range()))
        .filter(|target| reason == CombatReason::PortalDefense || target.actor.attacking
            || target.actor.pos.distance_squared(player.pos) <= 12.0_f32.powi(2))
        .min_by(|a, b| a.actor.pos.distance_squared(player.pos).total_cmp(&b.actor.pos.distance_squared(player.pos)))
}

fn owned_mindflayer_husk(alignment: &comp::Alignment, body: &comp::Body, owner: u64) -> bool {
    matches!(alignment, comp::Alignment::Owned(uid) if uid.0.get() == owner)
        && matches!(body, comp::Body::BipedSmall(body)
            if body.species == comp::body::biped_small::Species::Husk)
}

fn nearby_mindflayer_husk(
    client: &Client,
    player: Actor,
    owner: u64,
    focus: Option<(u64, u64)>,
) -> Option<BowTarget> {
    let ecs = client.state().ecs();
    let range = CombatReason::MindflayerHusk.range();
    let focused = |target: &BowTarget| focus == Some((owner, target.actor.uid));
    (&ecs.entities(), &ecs.read_storage::<comp::Alignment>(), &ecs.read_storage::<comp::Body>(),
        &ecs.read_storage::<comp::Pos>()).join()
        .filter(|(_, alignment, body, position)| {
            owned_mindflayer_husk(alignment, body, owner)
                && position.0.distance_squared(player.pos) <= range.powi(2)
        })
        .filter_map(|(entity, _, _, _)| visible_bow_target(client, player, entity, range))
        .filter(|target| bow_aim(client, player, *target).is_some())
        .min_by(|left, right| focused(right).cmp(&focused(left))
            .then_with(|| left.actor.health.total_cmp(&right.actor.health))
            .then_with(|| left.actor.pos.distance_squared(player.pos)
                .total_cmp(&right.actor.pos.distance_squared(player.pos))))
}

fn bow_origin(client: &Client, player: Actor) -> Option<Vec3<f32>> {
    let facing = client.current::<comp::Ori>()?.look_vec();
    let scale = client.current::<comp::Scale>().map_or(1.0, |scale| scale.0);
    Some(player.pos + client.current::<comp::Body>()?.projectile_offsets(facing, scale))
}

fn native_bow_speed(client: &Client) -> f32 {
    (match client.current::<comp::CharacterState>() {
        Some(comp::CharacterState::BasicRanged(attack)) => attack.static_data.projectile_speed,
        _ => 110.0,
    }) * client.current::<comp::Stats>().map_or(1.0, |stats| stats.projectile_speed_mult)
}

fn aim_bow_point(
    player: Actor, target: BowTarget, origin: Vec3<f32>, point: Vec3<f32>, speed: f32,
) -> Option<common::util::Dir> {
    let flight_time = (origin.distance(point) / speed.max(1.0)).min(0.45);
    // The native projectile inherits the shooter's velocity.
    let relative_velocity = target.actor.vel - player.vel;
    let lead = relative_velocity * (flight_time * 16.0 / relative_velocity.magnitude().max(16.0));
    common::comp::projectile::aim_projectile(speed, origin, point + lead, false)
}

fn bow_aim(client: &Client, player: Actor, target: BowTarget) -> Option<common::util::Dir> {
    aim_bow_point(player, target, bow_origin(client, player)?, target.center, native_bow_speed(client))
}

fn mindflayer_precision_aim(
    client: &Client, player: Actor, target: BowTarget, ally: Option<Actor>,
) -> Option<common::util::Dir> {
    if target.actor.pos.xy().distance_squared(player.pos.xy()) < 12.0_f32.powi(2)
        || target.actor.vel.z.abs() > 2.0
    {
        return None;
    }
    let ecs = client.state().ecs();
    let body = *ecs.read_storage::<comp::Body>().get(target.entity)?;
    let height = body.height();
    let scale = ecs.read_storage::<comp::Scale>().get(target.entity).map_or(1.0, |scale| scale.0);
    let head_base = height * (1.0 - body.top_ratio());
    let head_top = height.min(height * scale);
    let thickness = head_top - head_base;
    if thickness < 0.35 { return None; }
    let head = target.actor.pos + Vec3::unit_z() * (head_base + thickness * 0.53);
    let origin = bow_origin(client, player)?;
    let speed = native_bow_speed(client);
    let aim = aim_bow_point(player, target, origin, head, speed)?;
    let (impact, flight) = boss_teammate::teammate_projectile_path(client, player, ally, target, origin, aim, speed)?;
    let target_position = target.actor.pos + target.actor.vel * flight;
    let impact_height = impact.z - target_position.z;
    let vertical_margin = ((*aim).z * speed + player.vel.z - common::consts::GRAVITY * flight).abs()
        * DT.as_secs_f32() + 0.10;
    ((head_base + vertical_margin..=head_top - 0.10).contains(&impact_height)
        && impact.xy().distance_squared(target_position.xy()) <= (body.max_radius() * scale * 0.6).powi(2))
        .then_some(aim)
}

fn mindflayer_lanes(outward: Vec2<f32>, distance: f32, side: f32) -> [Vec2<f32>; 5] {
    let tangent = Vec2::new(-outward.y, outward.x) * side;
    // The stock vortex reaches 25 blocks and the beam 28. Leave room for movement
    // and interpolation while keeping the boss inside the 40-block bow range.
    let radial = ((33.0 - distance) / 6.0).clamp(-0.55, 2.0);
    [
        tangent + outward * radial,
        -tangent + outward * radial,
        if distance < 33.0 {
            outward
        } else {
            -outward
        },
        tangent,
        -tangent,
    ]
}

const MINDFLAYER_RUNWAY_RADIUS: f32 = 29.5;
const MINDFLAYER_ARC_RADIUS: f32 = 29.0;

fn vortex_body_clearance(boss_scale: f32, boss_radius: f32, player_radius: f32) -> f32 {
    // The stock melee system adds both scaled body radii to its 25m Vortex reach.
    (25.0 * boss_scale + boss_radius + player_radius + 0.25).max(28.0)
}

fn mindflayer_vortex_clearance(client: &Client, boss_uid: u64, player_uid: u64) -> f32 {
    let ecs = client.state().ecs();
    let ids = ecs.read_resource::<common::uid::IdMaps>();
    let bodies = ecs.read_storage::<comp::Body>();
    let scales = ecs.read_storage::<comp::Scale>();
    let native_body = |uid| {
        let entity = ids.uid_entity(Uid(std::num::NonZeroU64::new(uid)?))?;
        let scale = scales.get(entity).map_or(1.0, |scale| scale.0);
        Some((scale, bodies.get(entity)?.max_radius() * scale))
    };
    let (boss_scale, boss_radius) = native_body(boss_uid).unwrap_or((1.0, 2.2));
    let player_radius = native_body(player_uid).map_or(0.6, |(_, radius)| radius);
    vortex_body_clearance(boss_scale, boss_radius, player_radius)
}

fn mindflayer_arena_edge(position: Vec2<f32>, center: Vec2<f32>) -> f32 {
    position.distance(center)
}

fn mindflayer_far_arc_goal(
    boss: Vec2<f32>,
    center: Vec2<f32>,
    side: f32,
    bow_range: f32,
) -> Option<Vec2<f32>> {
    let offset = center - boss;
    let displacement = offset.magnitude();
    if displacement < 8.0 {
        return None;
    }
    let far = offset / displacement;
    let across = Vec2::new(-far.y, far.x) * side;
    let range = bow_range - 1.0;
    let cosine = ((range.powi(2) - MINDFLAYER_ARC_RADIUS.powi(2) - displacement.powi(2))
        / (2.0 * MINDFLAYER_ARC_RADIUS * displacement)).clamp(0.02, 0.62);
    Some(center + (far * cosine + across * (1.0 - cosine.powi(2)).sqrt()) * MINDFLAYER_ARC_RADIUS)
}

fn mindflayer_far_arc_stride(
    client: &Client,
    player: Actor,
    boss: Actor,
    center: Vec2<f32>,
    partner: Option<Actor>,
    side: f32,
    bow_range: f32,
) -> Option<Vec2<f32>> {
    let goal = mindflayer_far_arc_goal(boss.pos.xy(), center, side, bow_range)?;
    let body = BodyClearance::own(client).filter(|_| player.grounded)?;
    let terrain = client.state().terrain();
    let from = player.pos.xy();
    let edge = mindflayer_arena_edge(from, center);
    let boss_distance = from.distance(boss.pos.xy());
    let vortex = mindflayer_vortex_clearance(client, boss.uid, player.uid);
    let partner = partner.filter(|partner| partner.alive && (partner.pos.z - player.pos.z).abs() <= 4.0);
    if (28.0..=MINDFLAYER_RUNWAY_RADIUS).contains(&edge) && from.distance_squared(goal) <= 2.7_f32.powi(2)
        && ((vortex + 0.2)..=bow_range).contains(&boss_distance)
        && partner.is_none_or(|partner| from.distance_squared(partner.pos.xy()) >= 9.0_f32.powi(2))
    {
        return Some(Vec2::zero());
    }
    let to_goal = (goal - from).try_normalized()?;
    let radial = (from - center).try_normalized().unwrap_or(to_goal);
    let tangent = Vec2::new(-radial.y, radial.x);
    let tangent = if tangent.dot(to_goal) < 0.0 { -tangent } else { tangent };
    let away = (from - boss.pos.xy()).try_normalized().unwrap_or(to_goal);
    let motion = player.pos + player.vel.xy().with_z(0.0) * 0.14;
    let wall = observed_wall_contact(client);
    [tangent - radial * 0.15, tangent, tangent + radial * 0.4, to_goal, to_goal - radial * 0.4,
        to_goal + tangent, away, -radial]
        .into_iter().filter_map(|heading| heading.try_normalized())
        .filter_map(|heading| {
            let runway = player.pos + heading.with_z(0.0) * 3.5;
            let travel = runway.xy() - from;
            let edge_end = mindflayer_arena_edge(runway.xy(), center);
            let range_end = runway.xy().distance(boss.pos.xy());
            let progress = from.distance(goal) - runway.xy().distance(goal);
            let safe_from_boss = if boss_distance > vortex {
                outside_vortex_path(from, runway.xy(), boss.pos.xy(), vortex)
                    && outside_vortex_path(from, motion.xy(), boss.pos.xy(), vortex)
                    && outside_vortex_path(motion.xy(), runway.xy(), boss.pos.xy(), vortex)
            } else {
                range_end >= boss_distance + 0.5
            };
            let separated = partner.is_none_or(|partner| {
                let offset = from - partner.pos.xy();
                let nearest = (-offset.dot(travel) / travel.magnitude_squared()).clamp(0.0, 1.0);
                (offset + travel * nearest).magnitude() + 0.1 >= offset.magnitude().min(7.0)
            });
            let supported = body.supported_walk(&terrain, player.pos, motion)
                && body.supported_walk(&terrain, motion, runway);
            let score = progress - (edge_end - MINDFLAYER_ARC_RADIUS).abs() * 0.25;
            (progress >= 0.25 && edge_end <= edge.max(MINDFLAYER_RUNWAY_RADIUS)
                && range_end <= bow_range.max(boss_distance) && safe_from_boss && separated && supported
                && wall.is_none_or(|wall| heading.dot(wall) <= 0.1)).then_some((heading, score))
        })
        .max_by(|left, right| left.1.total_cmp(&right.1))
        .map(|(heading, _)| heading)
}

fn mindflayer_ground_orbit(
    client: &Client,
    player: Actor,
    boss: Actor,
    center: Vec2<f32>,
    partner: Option<Actor>,
    bow_range: f32,
    recovery_clearance: Option<f32>,
) -> Option<Vec2<f32>> {
    use common::states::utils::StageSection;

    let from = player.pos.xy();
    let around = from - center;
    let radius = around.magnitude();
    let boss_position = boss.pos.xy();
    let boss_distance = from.distance(boss_position);
    let vortex = recovery_clearance.unwrap_or_else(|| mindflayer_vortex_clearance(client, boss.uid, player.uid));
    if !player.grounded || !player.alive || !boss.alive || !(27.5..=30.0).contains(&radius)
        || !((vortex + 0.2)..=bow_range).contains(&boss_distance)
        || observed_purple_impact(client, player).is_some_and(|impact| impact.seconds <= 0.55)
        || matches!(client.current::<comp::CharacterState>(), Some(comp::CharacterState::Roll(_)))
    {
        return None;
    }
    let ecs = client.state().ecs();
    let ids = ecs.read_resource::<common::uid::IdMaps>();
    let states = ecs.read_storage::<comp::CharacterState>();
    let boss_entity = ids.uid_entity(Uid(std::num::NonZeroU64::new(boss.uid)?))?;
    match states.get(boss_entity)? {
        comp::CharacterState::Blink(blink) if blink.stage_section == StageSection::Buildup => return None,
        comp::CharacterState::BasicBeam(beam)
            if matches!(beam.stage_section, StageSection::Buildup | StageSection::Action)
                && boss_distance <= beam.static_data.range + 3.0 => return None,
        _ => (),
    }

    let offset = boss_position - center;
    let far_half = (recovery_clearance.is_none() && offset.magnitude_squared() >= 8.0_f32.powi(2))
        .then(|| offset.normalized());
    let far = |point: Vec2<f32>| far_half.is_none_or(|toward_boss| (point - center).dot(toward_boss) <= 1.0);
    if !far(from) {
        return None;
    }
    let radial = around / radius;
    let clockwise = Vec2::new(radial.y, -radial.x);
    let correction = ((MINDFLAYER_ARC_RADIUS - radius) / 3.2).clamp(-0.75, 0.38);
    let coast_seconds = 0.15;
    let momentum = player.pos + player.vel.xy().with_z(0.0) * coast_seconds;
    let boss_ahead = boss_position + boss.vel.xy() * 0.22;
    let body = BodyClearance::own(client)?;
    let terrain = client.state().terrain();
    if !far(momentum.xy()) || !body.supported_walk(&terrain, player.pos, momentum) {
        return None;
    }
    let wall = observed_wall_contact(client);
    let partner = partner.filter(|partner| partner.alive && (partner.pos.z - player.pos.z).abs() <= 4.0);
    [correction, correction - 0.18, correction + 0.13, -0.45, -0.65]
        .into_iter().filter_map(|pull| (clockwise + radial * pull).try_normalized())
        .find(|heading| {
            let runway = momentum + heading.with_z(0.0) * 3.1;
            let end = runway.xy();
            let separated = partner.is_none_or(|partner| {
                let start_relative = from - partner.pos.xy();
                let travel = end - from - partner.vel.xy() * 0.35;
                let closest = (-start_relative.dot(travel) / travel.magnitude_squared().max(f32::EPSILON)).clamp(0.0, 1.0);
                (start_relative + travel * closest).magnitude() + 0.1 >= start_relative.magnitude().min(8.0)
            });
            far(end) && end.distance(center) <= radius.max(MINDFLAYER_RUNWAY_RADIUS)
                && end.distance_squared(boss_position) <= bow_range.powi(2)
                && [boss_position, boss_ahead].into_iter().all(|point| {
                    outside_vortex_path(from, momentum.xy(), point, vortex)
                        && outside_vortex_path(momentum.xy(), end, point, vortex)
                })
                && separated && wall.is_none_or(|wall| heading.dot(wall) <= 0.1)
                && body.supported_walk(&terrain, momentum, runway)
        })
}

fn mindflayer_ranged_recovery_orbit(
    client: &Client,
    player: Actor,
    actual: Actor,
    boss: BowTarget,
    native_boss: Actor,
    arena_center: Vec2<f32>,
    partner: Option<Actor>,
    bow_range: f32,
) -> Option<Vec2<f32>> {
    use common::{comp::{inventory::item::Reagent, projectile::ProjectileConstructorKind}, states::utils::StageSection};

    const CLEARANCE: f32 = 22.0;
    let distance = actual.pos.xy().distance(native_boss.pos.xy());
    if !player.grounded || !actual.grounded || !actual.alive || !native_boss.alive
        || player.uid != actual.uid || player.pos.distance_squared(actual.pos) > 1.0
        || boss.actor.uid != native_boss.uid || boss.actor.pos.distance_squared(native_boss.pos) > 1.5_f32.powi(2)
        || native_boss.vel.xy().magnitude_squared().max(boss.actor.vel.xy().magnitude_squared()) > 1.15_f32.powi(2)
        || distance < CLEARANCE + 0.2 || distance >= mindflayer_vortex_clearance(client, native_boss.uid, actual.uid) + 0.55
        || observed_purple_impact(client, player).is_some()
    {
        return None;
    }
    let ecs = client.state().ecs();
    let states = ecs.read_storage::<comp::CharacterState>();
    let bodies = ecs.read_storage::<comp::Body>();
    let mut stationary_blast = None;
    let clear_cast = match states.get(boss.entity)? {
        comp::CharacterState::BasicRanged(attack) => {
            let stock = &attack.static_data;
            let recovery = attack.stage_section == StageSection::Recover && attack.exhausted
                && stock.recover_duration.saturating_sub(attack.timer).as_secs_f32() >= 0.14;
            let safe_stationary = if stock.projectile_speed == 0.0 && !attack.exhausted
                && matches!(attack.stage_section, StageSection::Buildup | StageSection::Recover)
                && stock.projectile_body == comp::Body::Object(comp::body::object::Body::FireworkPurple)
                && let ProjectileConstructorKind::Explosive { radius, reagent: Some(Reagent::Purple), .. } = &stock.projectile.kind
            {
                let facing = *ecs.read_storage::<comp::Ori>().get(boss.entity)?;
                let scale = ecs.read_storage::<comp::Scale>().get(boss.entity).map_or(1.0, |scale| scale.0);
                let source = native_boss.pos + bodies.get(boss.entity)?.projectile_offsets(facing.look_vec(), scale);
                let role = BodyClearance::own(client)?;
                let forecast = actual.pos + actual.vel * 0.35;
                let clearance = *radius + role.radius + 1.0;
                stationary_blast = Some((source.xy(), clearance));
                actual.pos.xy().distance(source.xy()).min(forecast.xy().distance(source.xy())) > clearance
            } else {
                false
            };
            recovery || safe_stationary
        }
        comp::CharacterState::BasicBeam(beam) => {
            beam.stage_section == StageSection::Recover
                && beam.static_data.recover_duration.saturating_sub(beam.timer).as_secs_f32() >= 0.14
                && ecs.read_storage::<comp::Beam>().get(boss.entity).is_none()
        }
        _ => false,
    };
    if !clear_cast || (&ecs.read_storage::<comp::Alignment>(), &bodies,
        &ecs.read_storage::<comp::Pos>(), &ecs.read_storage::<comp::Health>()).join()
        .any(|(alignment, body, position, health)| !health.is_dead
            && owned_mindflayer_husk(alignment, body, native_boss.uid)
            && position.0.distance_squared(actual.pos) <= 9.0_f32.powi(2))
    {
        return None;
    }
    let heading = mindflayer_ground_orbit(client, player, native_boss, arena_center, partner, bow_range, Some(CLEARANCE))?;
    let coast = actual.pos.xy() + actual.vel.xy() * 0.15;
    let end = coast + heading * 3.1;
    let anticipated = Actor { vel: heading.with_z(0.0) * 6.0, ..player };
    (stationary_blast.is_none_or(|(origin, clearance)| {
        outside_vortex_path(actual.pos.xy(), coast, origin, clearance) && outside_vortex_path(coast, end, origin, clearance)
    }) && observed_purple_impact(client, anticipated).is_none()).then_some(heading)
}

#[test]
fn cultist_far_arc_uses_radial_clearance_and_two_live_bow_lanes() {
    let center = Vec2::zero();
    let boss = Vec2::new(15.0, 0.0);
    let lead = mindflayer_far_arc_goal(boss, center, 1.0, 40.0).unwrap();
    let mate = mindflayer_far_arc_goal(boss, center, -1.0, 52.0).unwrap();
    assert!(mindflayer_arena_edge(Vec2::broadcast(24.0), center) > MINDFLAYER_RUNWAY_RADIUS);
    assert!((28.9..=29.1).contains(&mindflayer_arena_edge(lead, center)));
    assert!((28.0..40.0).contains(&lead.distance(boss)));
    assert!((28.0..52.0).contains(&mate.distance(boss)));
    assert!(lead.x < 0.0 && mate.x < 0.0 && lead.y * mate.y < 0.0);
    assert!(lead.distance(mate) > 30.0);
    assert!(mindflayer_far_arc_goal(Vec2::new(7.9, 0.0), center, 1.0, 40.0).is_none());
}

struct HuskPackEscape {
    point: Vec3<f32>,
    direction: Vec2<f32>,
    husks: Vec<u64>,
    nearest_before: f32,
    nearest_planned: f32,
    staff_retreat: bool,
}

fn mindflayer_husk_pack_escape(
    client: &Client,
    player: Actor,
    actual: Actor,
    boss: Actor,
    arena_center: Vec2<f32>,
    partner: Option<Actor>,
    staff_active: bool,
) -> Option<HuskPackEscape> {
    use common::states::utils::StageSection;

    if !player.grounded || !actual.grounded || !actual.alive || !boss.alive
        || player.uid != actual.uid || player.pos.distance_squared(actual.pos) > 1.0
        || matches!(client.current::<comp::CharacterState>(), Some(comp::CharacterState::Roll(_)))
    {
        return None;
    }
    let (nearest_limit, group_limit, observation_limit): (f32, f32, f32) = if staff_active {
        (11.0, 14.5, 18.0)
    } else {
        (8.0, 10.5, 15.0)
    };
    let ecs = client.state().ecs();
    let pack: Vec<_> = (&ecs.entities(), &ecs.read_storage::<comp::Alignment>(),
        &ecs.read_storage::<comp::Body>(), &ecs.read_storage::<comp::Pos>()).join()
        .filter(|(_, alignment, body, position)| owned_mindflayer_husk(alignment, body, boss.uid)
            && (position.0.z - actual.pos.z).abs() <= 3.0
            && position.0.xy().distance_squared(actual.pos.xy()) <= observation_limit.powi(2))
        .filter_map(|(entity, _, _, _)| actor(ecs, entity))
        .filter(|husk| husk.alive && husk.health > 0.0)
        .collect();
    let closest = pack.iter().min_by(|left, right| left.pos.xy().distance_squared(actual.pos.xy())
        .total_cmp(&right.pos.xy().distance_squared(actual.pos.xy())))?;
    let nearest_before = actual.pos.xy().distance(closest.pos.xy());
    if nearest_before > nearest_limit || pack.iter().filter(|husk| {
        let toward_player = actual.pos.xy() - husk.pos.xy();
        let squared = toward_player.magnitude_squared();
        let closing = if staff_active {
            toward_player.try_normalized().is_some_and(|direction| {
                husk.vel.xy().dot(direction) > 0.9 && (husk.vel - actual.vel).xy().dot(direction) > 0.45
            })
        } else { husk.vel.xy().dot(toward_player) > 0.1 };
        squared <= group_limit.powi(2) && (squared <= 5.5_f32.powi(2) || husk.attacking || closing)
    }).take(2).count() < 2 {
        return None;
    }

    let purple = observed_purple_impact(client, player);
    if purple.is_some_and(|impact| impact.seconds <= 0.30) {
        return None;
    }
    // The original beam and blink policies keep control during their dangerous phases.
    let states = ecs.read_storage::<comp::CharacterState>();
    let ids = ecs.read_resource::<common::uid::IdMaps>();
    let boss_state = std::num::NonZeroU64::new(boss.uid)
        .and_then(|uid| ids.uid_entity(Uid(uid))).and_then(|entity| states.get(entity));
    match boss_state {
        Some(comp::CharacterState::Blink(blink)) if blink.stage_section == StageSection::Buildup => return None,
        Some(comp::CharacterState::BasicBeam(beam))
            if matches!(beam.stage_section, StageSection::Buildup | StageSection::Action)
                && actual.pos.distance_squared(boss.pos) <= (beam.static_data.range + 5.0).powi(2) => return None,
        _ => (),
    }

    let terrain = client.state().terrain();
    let body = BodyClearance::own(client)?;
    let wall = observed_wall_contact(client);
    let edge = mindflayer_arena_edge(actual.pos.xy(), arena_center);
    let outward = (actual.pos.xy() - closest.pos.xy()).try_normalized()
        .or_else(|| (arena_center - actual.pos.xy()).try_normalized())
        .unwrap_or_else(Vec2::unit_x);
    let lateral = Vec2::new(-outward.y, outward.x);
    let lookahead = if staff_active { 0.32 } else { 0.18 };
    let predicted = |husk: &Actor| husk.pos.xy() + husk.vel.xy() * lookahead;
    let nearest_at = |point: Vec2<f32>| pack.iter()
        .map(|husk| point.distance(predicted(husk))).fold(f32::INFINITY, f32::min);
    let projected_before = nearest_at(actual.pos.xy());
    let vortex = mindflayer_vortex_clearance(client, boss.uid, actual.uid);
    let partner = partner.filter(|actor| actor.alive && (actor.pos.z - actual.pos.z).abs() <= 4.0);
    let clear_pack_segment = |from: Vec2<f32>, to: Vec2<f32>| {
        let travel = to - from;
        pack.iter().all(|husk| [husk.pos.xy(), predicted(husk)].into_iter().all(|center| {
            let offset = from - center;
            let along = (-offset.dot(travel) / travel.magnitude_squared().max(f32::EPSILON)).clamp(0.0, 1.0);
            (offset + travel * along).magnitude() + 0.10 >= offset.magnitude().min(1.8)
        }))
    };
    let (point, direction, nearest_planned, _) = [outward, outward + lateral * 0.45, outward - lateral * 0.45,
        outward + lateral, outward - lateral, lateral, -lateral, arena_center - actual.pos.xy()]
        .into_iter().filter_map(|heading| heading.try_normalized())
        .filter_map(|direction| {
            let point = actual.pos + direction.with_z(0.0) * 2.2;
            let runway = point + direction.with_z(0.0) * 2.0;
            let point_separation = nearest_at(point.xy());
            let runway_separation = nearest_at(runway.xy());
            let runway_edge = mindflayer_arena_edge(runway.xy(), arena_center);
            let supported = |actor: Actor| {
                let momentum = actor.pos + actor.vel.xy().with_z(0.0) * 0.14;
                let uninterrupted = body.supported_walk(&terrain, actor.pos, momentum)
                    && body.supported_walk(&terrain, momentum, runway)
                    && clear_pack_segment(actor.pos.xy(), momentum.xy())
                    && clear_pack_segment(momentum.xy(), runway.xy());
                uninterrupted || wall.is_some_and(|wall| {
                    actor.vel.xy().magnitude_squared() <= 4.0
                        && actor.vel.xy().dot(direction) >= -0.5
                        && mindflayer_contact_step(&terrain, body, actor.pos, point, wall)
                        && clear_pack_segment(actor.pos.xy(), runway.xy())
                        && body.supported_walk(&terrain, point, runway)
                })
            };
            let boss_clearance = actual.pos.xy().distance(boss.pos.xy());
            let boss_safe = if boss_clearance > vortex {
                outside_vortex_path(actual.pos.xy(), runway.xy(), boss.pos.xy(), vortex)
            } else {
                runway.xy().distance(boss.pos.xy()) + 0.5 >= boss_clearance
            };
            let separates_partner = partner.is_none_or(|actor| {
                let offset = actual.pos.xy() - actor.pos.xy();
                let closing = (actor.vel.xy() * 0.55 - (runway.xy() - actual.pos.xy())) / 0.55;
                closest_relative_separation(offset, closing, 0.55) + 0.1 >= offset.magnitude().min(7.0)
            });
            (point_separation >= projected_before + 0.45 && runway_separation >= point_separation + 0.25
                && runway_edge <= edge.max(MINDFLAYER_RUNWAY_RADIUS) && boss_safe && separates_partner
                && wall.is_none_or(|wall| direction.dot(wall) <= 0.1)
                && purple.is_none_or(|impact| point.distance_squared(impact.position)
                    >= actual.pos.distance_squared(impact.position))
                && supported(player) && supported(actual))
                .then_some((point, direction, point_separation, runway_separation - runway_edge * 0.30))
        })
        .max_by(|left, right| left.3.total_cmp(&right.3))?;
    Some(HuskPackEscape {
        point, direction, husks: pack.iter().map(|husk| husk.uid).collect(), nearest_before, nearest_planned,
        staff_retreat: staff_active && nearest_before > 5.5,
    })
}

fn certified_husk_pack_roll(
    client: &Client, player: Actor, actual: Actor, pack: &HuskPackEscape, arena: Vec2<f32>,
    partner: Option<Actor>,
) -> bool {
    use common::states::utils::StageSection;

    let heading = pack.direction;
    let Some((body, facing)) = BodyClearance::own(client).zip(
        client.current::<comp::Ori>().and_then(|ori| ori.look_vec().xy().try_normalized())
    ) else { return false };
    if heading.dot(facing) < 0.96 || !can_dodge_mindflayer(client, player, heading) {
        return false;
    }
    let ecs = client.state().ecs();
    let ids = ecs.read_resource::<common::uid::IdMaps>();
    let states = ecs.read_storage::<comp::CharacterState>();
    let attackers: Vec<_> = pack.husks.iter().filter_map(|uid| {
        let entity = ids.uid_entity(Uid(std::num::NonZeroU64::new(*uid)?))?;
        actor(ecs, entity).filter(|actor| actor.alive).map(|actor| (entity, actor))
    }).collect();
    let imminent = attackers.iter().any(|(entity, husk)| {
        let Some(comp::CharacterState::ComboMelee2(attack)) = states.get(*entity) else { return false };
        let Some(strike) = attack.static_data.strikes.get(attack.completed_strikes) else { return false };
        let swing = strike.swing_duration.mul_f32(strike.hit_timing);
        let wait = match attack.stage_section {
            StageSection::Buildup => strike.buildup_duration.saturating_sub(attack.timer) + swing,
            StageSection::Action if !attack.exhausted => swing.saturating_sub(attack.timer),
            _ => return false,
        }.as_secs_f32();
        let offset = (husk.pos - actual.pos).xy();
        let projected = offset + (husk.vel - actual.vel).xy() * wait;
        (0.08..=0.35).contains(&wait) && projected.magnitude_squared() <= 4.2_f32.powi(2)
            && heading.dot(offset) <= 0.0
    });
    if !imminent { return false; }
    let terrain = client.state().terrain();
    [player, actual].into_iter().all(|actor| [facing, heading].into_iter().all(|direction| {
        let start = actor.pos + actor.vel.xy().with_z(0.0) * 0.10;
        let end = start + direction.with_z(0.0) * 7.0;
        let edge = mindflayer_arena_edge(actor.pos.xy(), arena).max(MINDFLAYER_RUNWAY_RADIUS);
        let clearance = attackers.iter().all(|(_, husk)| {
            let offset = actor.pos.xy() - husk.pos.xy();
            let relative_velocity = husk.vel.xy() - (end - actor.pos).xy() / 0.45;
            closest_relative_separation(offset, relative_velocity, 0.45) + 0.1 >= offset.magnitude().min(1.9)
        });
        let avoids_partner = partner.filter(|partner| partner.alive && (partner.pos.z - actor.pos.z).abs() <= 4.0)
            .is_none_or(|partner| {
                let offset = actor.pos.xy() - partner.pos.xy();
                let relative_velocity = partner.vel.xy() - (end - actor.pos).xy() / 0.45;
                closest_relative_separation(offset, relative_velocity, 0.45) + 0.1 >= offset.magnitude().min(5.0)
            });
        clearance && avoids_partner && mindflayer_arena_edge(end.xy(), arena) <= edge
            && body.supported_walk(&terrain, actor.pos, start) && body.supported_walk(&terrain, start, end)
    }))
}

#[derive(Clone, Copy)]
struct MindflayerBlinkEscape {
    destination: Vec3<f32>,
    seconds: f32,
    point: Vec3<f32>,
    direction: Vec2<f32>,
}

fn mindflayer_blink_escape(
    client: &Client,
    player: Actor,
    actual: Actor,
    boss: BowTarget,
    arena_center: Vec2<f32>,
) -> Option<MindflayerBlinkEscape> {
    use common::states::{blink::FrontendSpecifier, utils::StageSection};

    if !player.grounded || !actual.grounded || !actual.alive || player.uid != actual.uid
        || player.pos.distance_squared(actual.pos) > 1.0
        || matches!(client.current::<comp::CharacterState>(), Some(comp::CharacterState::Roll(_)))
    {
        return None;
    }
    let ecs = client.state().ecs();
    let states = ecs.read_storage::<comp::CharacterState>();
    let comp::CharacterState::Blink(blink) = states.get(boss.entity)? else { return None; };
    if blink.stage_section != StageSection::Buildup
        || blink.static_data.frontend_specifier != Some(FrontendSpecifier::CultistFlame)
    {
        return None;
    }
    let destination = blink.static_data.ability_info.input_attr?.select_pos?;
    let seconds = blink.static_data.buildup_duration.saturating_sub(blink.timer).as_secs_f32();
    let offset = actual.pos.xy() - destination.xy();
    let distance = offset.magnitude();
    let vortex = mindflayer_vortex_clearance(client, boss.actor.uid, actual.uid);
    if !distance.is_finite() || !destination.z.is_finite()
        || (actual.pos.z - destination.z).abs() > 3.0 || distance >= vortex + 0.7
    {
        return None;
    }

    let purple = observed_purple_impact(client, player);
    if purple.is_some_and(|impact| impact.seconds <= 0.30) {
        return None;
    }
    let outward = offset.try_normalized()
        .or_else(|| (arena_center - actual.pos.xy()).try_normalized())
        .unwrap_or_else(Vec2::unit_x);
    let lateral = Vec2::new(-outward.y, outward.x);
    let edge = mindflayer_arena_edge(actual.pos.xy(), arena_center);
    let terrain = client.state().terrain();
    let body = BodyClearance::own(client)?;
    let wall = observed_wall_contact(client);
    [outward, outward + lateral * 0.45, outward - lateral * 0.45,
        outward + lateral, outward - lateral, outward * 0.35 + lateral,
        outward * 0.35 - lateral, arena_center - actual.pos.xy()]
        .into_iter()
        .filter_map(|heading| heading.try_normalized())
        .filter_map(|direction| {
            let step = direction.with_z(0.0);
            let point = actual.pos + step * 2.2;
            let runway = point + step * 1.6;
            let point_distance = point.xy().distance(destination.xy());
            let runway_edge = mindflayer_arena_edge(runway.xy(), arena_center);
            let supported = |actor: Actor| {
                let momentum = actor.pos + actor.vel.xy().with_z(0.0) * 0.14;
                let toward_runway = runway.xy() - momentum.xy();
                // A straight segment whose initial derivative is positive keeps moving away
                // from the chosen teleport destination for its whole length.
                (momentum.xy() - destination.xy()).dot(toward_runway) >= 0.0
                    && momentum.xy().distance(destination.xy()) + 0.5 >= distance
                    && body.supported_walk(&terrain, actor.pos, momentum)
                    && body.supported_walk(&terrain, momentum, runway)
            };
            (point_distance >= distance + 0.5 && runway_edge <= edge.max(MINDFLAYER_RUNWAY_RADIUS)
                && wall.is_none_or(|wall| direction.dot(wall) <= 0.1)
                && purple.is_none_or(|impact| {
                    point.distance_squared(impact.position) >= actual.pos.distance_squared(impact.position)
                })
                && supported(player) && supported(actual))
                .then_some((point, direction, point_distance - 0.45 * runway_edge))
        })
        .max_by(|left, right| left.2.total_cmp(&right.2))
        .map(|(point, direction, _)| MindflayerBlinkEscape { destination, seconds, point, direction })
}

fn outside_vortex_path(from: Vec2<f32>, to: Vec2<f32>, boss: Vec2<f32>, clearance: f32) -> bool {
    let from_boss = from - boss;
    let travel = to - from;
    let closest = (-from_boss.dot(travel) / travel.magnitude_squared().max(f32::EPSILON)).clamp(0.0, 1.0);
    (from_boss + travel * closest).magnitude_squared() > clearance.powi(2)
}

fn closest_relative_separation(offset: Vec2<f32>, closing: Vec2<f32>, seconds: f32) -> f32 {
    let time = (offset.dot(closing) / closing.magnitude_squared().max(f32::EPSILON)).clamp(0.0, seconds);
    (offset - closing * time).magnitude()
}

fn mindflayer_summon_distance(client: &Client, boss: Actor, player: Actor, spawn_radius: f32) -> f32 {
    (mindflayer_vortex_clearance(client, boss.uid, player.uid) + 0.55).max(spawn_radius + 18.0)
}

#[derive(Clone, Copy)]
struct MindflayerSummonEscape {
    point: Vec3<f32>,
    direction: Vec2<f32>,
    radius: f32,
    buildup_left: f32,
    original_spacing: f32,
    planned_spacing: f32,
}

fn mindflayer_summon_spacing(
    client: &Client,
    player: Actor,
    actual: Actor,
    boss: BowTarget,
    native_boss: Actor,
    arena_center: Vec2<f32>,
    partner: Option<Actor>,
) -> Option<MindflayerSummonEscape> {
    use common::states::utils::StageSection;

    if !player.grounded || !actual.grounded || !actual.alive || !native_boss.alive
        || player.uid != actual.uid || player.pos.distance_squared(actual.pos) > 1.0
        || boss.actor.uid != native_boss.uid || boss.actor.pos.distance_squared(native_boss.pos) > 2.0_f32.powi(2)
        || (actual.pos.z - native_boss.pos.z).abs() > 3.0
        || matches!(client.current::<comp::CharacterState>(), Some(comp::CharacterState::Roll(_)))
    {
        return None;
    }
    let (stage, radius, buildup_left) = boss_teammate::native_husk_summon(client, boss)?;
    if stage != StageSection::Buildup || buildup_left < 0.045 {
        return None;
    }
    let seconds = (buildup_left + DT.as_secs_f32()).min(0.60);
    let spawn_center = native_boss.pos.xy() + native_boss.vel.xy() * seconds;
    let from = actual.pos.xy();
    let start_distance = from.distance(spawn_center);
    let unassisted = (from + actual.vel.xy() * seconds).distance(spawn_center);
    if start_distance.min(unassisted) >= mindflayer_summon_distance(client, native_boss, actual, radius) {
        return None;
    }
    let purple = observed_purple_impact(client, player);
    if purple.is_some_and(|impact| impact.seconds <= 0.42) {
        return None;
    }
    let terrain = client.state().terrain();
    let body = BodyClearance::own(client)?;
    let vortex = mindflayer_vortex_clearance(client, native_boss.uid, actual.uid);
    let boss_position = native_boss.pos.xy();
    let wall = observed_wall_contact(client);
    let edge = mindflayer_arena_edge(from, arena_center).max(MINDFLAYER_RUNWAY_RADIUS);
    let away = (from - spawn_center).try_normalized()?;
    let tangent = Vec2::new(-away.y, away.x);
    let inward = (arena_center - from).try_normalized().unwrap_or(away);
    let coast_seconds = seconds.min(0.09);
    let partner = partner.filter(|actor| actor.alive && (actor.pos.z - actual.pos.z).abs() <= 4.0);
    [away, away + tangent * 0.5, away - tangent * 0.5, away + tangent, away - tangent,
        tangent + inward * 0.35, -tangent + inward * 0.35, inward]
        .into_iter().filter_map(|heading| heading.try_normalized())
        .filter_map(|direction| {
            let step = direction.with_z(0.0);
            let coast = |actor: Actor| actor.pos + actor.vel.xy().with_z(0.0) * coast_seconds;
            let runway = coast(actual) + step * 3.4;
            let planned = (coast(actual) + step * (6.2 * (seconds - coast_seconds))).xy().distance(spawn_center);
            let supported = |actor: Actor| {
                let momentum = coast(actor);
                body.supported_walk(&terrain, actor.pos, momentum)
                    && body.supported_walk(&terrain, momentum, runway)
            };
            let separates_partner = partner.is_none_or(|actor| {
                let offset = from - actor.pos.xy();
                let closing = (actor.vel.xy() * 0.55 - (runway.xy() - from)) / 0.55;
                closest_relative_separation(offset, closing, 0.55) + 0.1 >= offset.magnitude().min(7.0)
            });
            (planned >= unassisted + 0.20 && runway.xy().distance(spawn_center) >= start_distance + 0.8
                && mindflayer_arena_edge(runway.xy(), arena_center) <= edge && separates_partner
                && (from.distance_squared(boss_position) <= vortex.powi(2)
                    || outside_vortex_path(from, runway.xy(), boss_position, vortex))
                && wall.is_none_or(|wall| direction.dot(wall) <= 0.1)
                && purple.is_none_or(|impact| runway.distance_squared(impact.position) >= actual.pos.distance_squared(impact.position))
                && supported(player) && supported(actual)).then_some((runway, direction, planned))
        })
        .max_by(|left, right| left.2.total_cmp(&right.2))
        .map(|(point, direction, planned)| MindflayerSummonEscape {
            point, direction, radius, buildup_left,
            original_spacing: unassisted - radius, planned_spacing: planned - radius,
        })
}

#[derive(Clone, Copy)]
struct MindflayerChaseEscape {
    point: Vec3<f32>,
    direction: Vec2<f32>,
    native_clearance: f32,
    original_separation: f32,
    planned_separation: f32,
}

fn mindflayer_chase_escape(
    client: &Client,
    player: Actor,
    actual: Actor,
    boss: BowTarget,
    native_boss: Actor,
    arena_center: Vec2<f32>,
    partner: Option<Actor>,
) -> Option<MindflayerChaseEscape> {
    use common::states::utils::StageSection;

    const HORIZON: f32 = 0.85;
    const COAST: f32 = 0.12;
    if !player.grounded || !actual.grounded || !actual.alive || !native_boss.alive || player.uid != actual.uid
        || native_boss.uid != boss.actor.uid || player.pos.distance_squared(actual.pos) > 1.0
        || native_boss.pos.distance_squared(boss.actor.pos) > 2.0_f32.powi(2)
        || (actual.pos.z - native_boss.pos.z).abs() > 3.0
        || matches!(client.current::<comp::CharacterState>(), Some(comp::CharacterState::Roll(_)))
    {
        return None;
    }
    let from = actual.pos.xy();
    let boss_position = native_boss.pos.xy();
    let boss_velocity = native_boss.vel.xy();
    let relative = from - boss_position;
    let away = relative.try_normalized()?;
    if boss_velocity.dot(away) < 1.25 || boss.actor.vel.xy().dot(away) < 0.45 {
        return None;
    }
    let clearance = mindflayer_vortex_clearance(client, native_boss.uid, actual.uid);
    let separation = relative.magnitude();
    let closure = boss_velocity - actual.vel.xy();
    let original = closest_relative_separation(relative, closure, HORIZON);
    if !(clearance..=(clearance + 9.0)).contains(&separation) || original >= clearance + 0.05 {
        return None;
    }
    let purple = observed_purple_impact(client, player);
    if purple.is_some_and(|impact| impact.seconds <= 0.45) {
        return None;
    }
    let states = client.state().ecs().read_storage::<comp::CharacterState>();
    if matches!(states.get(boss.entity), Some(comp::CharacterState::Blink(blink))
        if blink.stage_section == StageSection::Buildup)
        || matches!(states.get(boss.entity), Some(comp::CharacterState::BasicBeam(beam))
            if matches!(beam.stage_section, StageSection::Buildup | StageSection::Action)
                && separation <= beam.static_data.range + 3.0)
    {
        return None;
    }
    let terrain = client.state().terrain();
    let body = BodyClearance::own(client)?;
    let wall = observed_wall_contact(client);
    let edge = mindflayer_arena_edge(from, arena_center);
    let inward = (arena_center - from).try_normalized().unwrap_or(away);
    let tangent = Vec2::new(-inward.y, inward.x);
    let lateral = Vec2::new(-away.y, away.x);
    let partner = partner.filter(|actor| actor.alive && (actor.pos.z - actual.pos.z).abs() <= 4.0);
    [away, away + lateral * 0.55, away - lateral * 0.55, away + lateral, away - lateral,
        tangent + inward * 0.35, -tangent + inward * 0.35, inward]
        .into_iter().filter_map(|heading| heading.try_normalized())
        .filter_map(|direction| {
            let step = direction.with_z(0.0);
            let forecast = |actor: Actor| actor.pos + actor.vel.xy().with_z(0.0) * COAST + step * (6.0 * (HORIZON - COAST));
            let runway = forecast(actual);
            let forecast_supported = |actor: Actor| {
                let coast = actor.pos + actor.vel.xy().with_z(0.0) * COAST;
                body.supported_walk(&terrain, actor.pos, coast)
                    && body.supported_walk(&terrain, coast, forecast(actor))
                    && mindflayer_arena_edge(coast.xy(), arena_center) <= edge.max(MINDFLAYER_RUNWAY_RADIUS)
                    && mindflayer_arena_edge(forecast(actor).xy(), arena_center) <= edge.max(MINDFLAYER_RUNWAY_RADIUS)
            };
            let coast_relative = relative - closure * COAST;
            let drive_closure = boss_velocity - direction * 6.0;
            let planned = closest_relative_separation(relative, closure, COAST).min(
                closest_relative_separation(coast_relative, drive_closure, HORIZON - COAST));
            let end_gain = (coast_relative - drive_closure * (HORIZON - COAST)).magnitude()
                - (relative - closure * HORIZON).magnitude();
            let clears_partner = partner.is_none_or(|actor| {
                let offset = from - actor.pos.xy();
                let approach = (actor.vel.xy() * HORIZON - (runway.xy() - from)) / HORIZON;
                closest_relative_separation(offset, approach, HORIZON) + 0.15 >= offset.magnitude().min(7.0)
            });
            (planned >= original + 0.45 && end_gain >= 1.0 && clears_partner
                && wall.is_none_or(|wall| direction.dot(wall) <= 0.1)
                && purple.is_none_or(|impact| runway.distance_squared(impact.position) >= actual.pos.distance_squared(impact.position))
                && forecast_supported(player) && forecast_supported(actual))
                .then_some((runway, direction, planned))
        })
        .max_by(|left, right| left.2.total_cmp(&right.2))
        .map(|(point, direction, planned_separation)| MindflayerChaseEscape {
            point, direction, native_clearance: clearance, original_separation: original, planned_separation,
        })
}

#[test]
fn vortex_clearance_checks_the_entire_escape_lane() {
    let clearance = vortex_body_clearance(1.0, 2.2, 0.55);
    assert_eq!(clearance, 28.0);
    assert!(!outside_vortex_path(Vec2::new(26.5, 1.0), Vec2::new(26.5, -1.0), Vec2::zero(), clearance));
    assert!(!outside_vortex_path(Vec2::new(27.7, 5.0), Vec2::new(27.7, -5.0), Vec2::zero(), clearance));
    assert!(outside_vortex_path(Vec2::new(28.4, 1.0), Vec2::new(28.4, -1.0), Vec2::zero(), clearance));
    let offset = Vec2::new(30.0, 0.0);
    assert!(closest_relative_separation(offset, Vec2::new(4.5, 0.0), 0.85) < clearance);
    assert_eq!(closest_relative_separation(offset, Vec2::zero(), 0.85), 30.0);
    assert_eq!(closest_relative_separation(offset, Vec2::new(-4.5, 0.0), 0.85), 30.0);
}

fn mindflayer_contact_step(
    terrain: &TerrainGrid,
    body: BodyClearance,
    from: Vec3<f32>,
    to: Vec3<f32>,
    wall: Vec2<f32>,
) -> bool {
    let offset = to.xy() - from.xy();
    let Some(direction) = offset.try_normalized() else { return false; };
    if direction.dot(wall) > -0.65 || (from.z - to.z).abs() > 0.65 {
        return false;
    }
    // The live hull may still overlap the contacted voxel by a fraction of a block.
    // Only excuse existing wall-side contact during the first small step away.
    let push_off = direction * offset.magnitude().min(0.45);
    let floor = to.z as i32;
    (0..=4).all(|step| {
        let center = from.xy() + push_off * (step as f32 / 4.0);
        body.columns(center).any(|column| dry_floor(terrain, column.with_z(floor)))
            && body.columns(center).all(|column| {
                let wall_side = (column.as_::<f32>() + Vec2::broadcast(0.5) - from.xy()).dot(wall) > 0.3;
                (0..body.height.ceil() as i32).all(|height| {
                    let cell = column.with_z(floor + height);
                    dry_air(terrain, cell) || (wall_side
                        && terrain.get(cell).is_ok_and(|block| block.is_solid() && !block.is_liquid()))
                })
            })
    }) && body.supported_walk(terrain, (from.xy() + push_off).with_z(to.z), to)
}

fn mindflayer_bow_stride(
    client: &Client,
    player: Actor,
    boss: Actor,
    arena_center: Vec2<f32>,
    action_id: u64,
    teammate: Option<Actor>,
) -> Vec2<f32> {
    let range = CombatReason::Mindflayer.range();
    if let Some(heading) = mindflayer_ground_orbit(client, player, boss, arena_center, teammate, range, None)
        .or_else(|| mindflayer_far_arc_stride(client, player, boss, arena_center, teammate, 1.0, range))
    {
        return heading;
    }
    let offset = player.pos.xy() - boss.pos.xy();
    let Some(away) = offset.try_normalized() else { return Vec2::zero(); };
    let Some(body) = BodyClearance::own(client) else { return Vec2::zero(); };
    let terrain = client.state().terrain();
    let side = if (action_id / 6) % 2 == 0 { 1.0 } else { -1.0 };
    let lanes = mindflayer_lanes(away, offset.magnitude(), side);
    let vortex = mindflayer_vortex_clearance(client, boss.uid, player.uid);
    let safe_heading = |heading: Vec2<f32>, end: Vec3<f32>| {
        if offset.magnitude_squared() > vortex.powi(2) {
            outside_vortex_path(player.pos.xy(), end.xy(), boss.pos.xy(), vortex)
        } else {
            heading.dot(away) >= 0.25
        }
    };
    if mindflayer_arena_edge(player.pos.xy(), arena_center) < 27.0 {
        return lanes.into_iter().filter_map(|direction| direction.try_normalized()).find(|direction| {
            let end = player.pos + direction.with_z(0.0) * 2.4;
            mindflayer_arena_edge(end.xy(), arena_center) <= MINDFLAYER_RUNWAY_RADIUS
                && safe_heading(*direction, end)
                && body.supported_walk(&terrain, player.pos, end)
        }).unwrap_or_else(Vec2::zero);
    }
    let inward = (arena_center - player.pos.xy()).normalized();
    let sideward = Vec2::new(-inward.y, inward.x);
    lanes.into_iter().chain([inward, inward + sideward, inward - sideward])
        .filter_map(|heading| heading.try_normalized())
        .filter_map(|heading| {
            let end = player.pos + heading.with_z(0.0) * 4.5;
            (safe_heading(heading, end)
                && mindflayer_arena_edge(end.xy(), arena_center) <= MINDFLAYER_RUNWAY_RADIUS
                && body.supported_walk(&terrain, player.pos, end))
                .then_some((heading, mindflayer_arena_edge(end.xy(), arena_center)))
        })
        .min_by(|left, right| left.1.total_cmp(&right.1))
        .map(|(heading, _)| heading)
        .unwrap_or_else(Vec2::zero)
}

#[cfg(test)]
#[test]
fn mindflayer_lanes_make_space_before_closing_to_bow_range() {
    let outward = Vec2::unit_x();
    for side in [-1.0, 1.0] {
        let close = mindflayer_lanes(outward, 27.0, side);
        assert!(close[..3].iter().all(|lane| lane.dot(outward) > 0.0));
        assert_eq!(close[0].y, side);
        assert!(close[3..].iter().all(|lane| lane.dot(outward) == 0.0));
        assert_eq!(mindflayer_lanes(outward, 33.0, side)[0].dot(outward), 0.0);
        assert!(mindflayer_lanes(outward, 39.0, side)[0].dot(outward) < 0.0);
    }
}

#[derive(Clone, Copy)]
struct PurpleImpact {
    position: Vec3<f32>,
    velocity: Vec3<f32>,
    seconds: f32,
    radius: f32,
    projectile_uid: u64,
}

#[derive(Clone, Copy)]
struct PurpleForecast {
    position: Vec3<f32>,
    velocity: Vec3<f32>,
    seconds: f32,
    radius: f32,
    projectile_uid: Option<u64>,
    windup: Option<(u64, f32)>,
}

impl From<PurpleImpact> for PurpleForecast {
    fn from(impact: PurpleImpact) -> Self {
        Self {
            position: impact.position, velocity: impact.velocity, seconds: impact.seconds, radius: impact.radius,
            projectile_uid: Some(impact.projectile_uid), windup: None,
        }
    }
}

fn purple_contact_fraction(start: Vec3<f32>, delta: Vec3<f32>, radius: f32, height: f32) -> Option<f32> {
    let center_offset = start - Vec3::unit_z() * (height * 0.5);
    let fraction = (-center_offset.dot(delta) / delta.magnitude_squared().max(f32::EPSILON)).clamp(0.0, 1.0);
    let at = start + delta * fraction;
    (at.xy().magnitude_squared() <= radius.powi(2) && (-0.2..=height + 0.2).contains(&at.z))
        .then_some(fraction)
}

#[test]
fn purple_contact_detects_crossing_the_body_but_not_a_parallel_pass() {
    assert!(purple_contact_fraction(Vec3::new(2.0, 0.0, 1.0), Vec3::new(-4.0, 0.0, 0.0), 0.7, 1.9).is_some());
    assert!(purple_contact_fraction(Vec3::new(2.0, 1.0, 1.0), Vec3::new(-4.0, 0.0, 0.0), 0.7, 1.9).is_none());
    assert!(purple_contact_fraction(Vec3::new(2.0, 0.0, 3.0), Vec3::new(-4.0, 0.0, 0.0), 0.7, 1.9).is_none());
}

fn purple_impact_point(
    terrain: &TerrainGrid,
    position: Vec3<f32>,
    velocity: Vec3<f32>,
    player: Actor,
    body: BodyClearance,
) -> Option<(Vec3<f32>, f32)> {
    const STEP: f32 = 0.65 / 4.0;
    let mut start = position;
    for segment in 1..=4 {
        let time = segment as f32 * STEP;
        let end = position + velocity * time - Vec3::unit_z() * (0.5 * common::consts::GRAVITY * time * time);
        let delta = end - start;
        if delta.magnitude_squared() <= f32::EPSILON {
            continue;
        }
        let (distance, hit) = terrain.ray(start, end).until(|block| block.is_solid()).max_iter(128).cast();
        let terrain_hit = hit.ok()?.is_some();
        let fraction = if terrain_hit { (distance / delta.magnitude()).clamp(0.0, 1.0) } else { 1.0 };
        let player_start = player.pos + player.vel * (time - STEP);
        if let Some(contact) = purple_contact_fraction(start - player_start,
            (delta - player.vel * STEP) * fraction, body.radius + 0.25, body.height)
        {
            return Some((start + delta * (fraction * contact), time - STEP + STEP * fraction * contact));
        }
        if terrain_hit {
            return Some((start + delta * fraction, time - STEP + STEP * fraction));
        }
        start = end;
    }
    None
}

fn observed_purple_impact(client: &Client, player: Actor) -> Option<PurpleImpact> {
    let ecs = client.state().ecs();
    let bodies = ecs.read_storage::<comp::Body>();
    let ids = ecs.read_storage::<Uid>();
    let positions = ecs.read_storage::<comp::Pos>();
    let velocities = ecs.read_storage::<comp::Vel>();
    let terrain = client.state().terrain();
    let body = BodyClearance::own(client)?;
    (&bodies, &ids, &positions, &velocities).join().filter_map(|(entity_body, uid, position, velocity)| {
        if !matches!(entity_body, comp::Body::Object(comp::body::object::Body::FireworkPurple))
            || !visible(client, player.pos, position.0, 58.0)
        {
            return None;
        }
        let (impact, seconds) = purple_impact_point(&terrain, position.0, velocity.0, player, body)?;
        // The stock stationary nova uses radius 20, while traveling purple bursts use 7 or 10.
        let radius: f32 = if velocity.0.xy().magnitude_squared() < 9.0 { 20.0 } else { 10.0 };
        let expected_player = player.pos + player.vel * seconds;
        (expected_player.distance_squared(impact) <= (radius + body.radius).powi(2))
            .then_some(PurpleImpact { position: impact, velocity: velocity.0, seconds, radius, projectile_uid: uid.0.get() })
    }).min_by(|left, right| left.seconds.total_cmp(&right.seconds))
}

fn observed_purple_windup(client: &Client, player: Actor, boss: BowTarget) -> Option<PurpleForecast> {
    use common::{comp::{inventory::item::Reagent, projectile::ProjectileConstructorKind},
        states::utils::{ProjectileSpread, StageSection}};

    let ecs = client.state().ecs();
    let states = ecs.read_storage::<comp::CharacterState>();
    let comp::CharacterState::BasicRanged(attack) = states.get(boss.entity)? else { return None; };
    let stock = &attack.static_data;
    let ProjectileConstructorKind::Explosive { radius, reagent: Some(Reagent::Purple), .. } = &stock.projectile.kind else {
        return None;
    };
    if attack.stage_section != StageSection::Buildup || attack.exhausted
        || stock.projectile_body != comp::Body::Object(comp::body::object::Body::FireworkPurple)
        || stock.auto_aim || stock.vertical_angle_offset != 0.0
        || !matches!(stock.projectile_spread, None | Some(ProjectileSpread::Increasing(_)))
        || !(4.0..=21.0).contains(radius)
    {
        return None;
    }
    let remaining = stock.buildup_duration.saturating_sub(attack.timer).as_secs_f32();
    if remaining > 0.64 {
        return None;
    }
    let origins = ecs.read_storage::<comp::Ori>();
    let activity = ecs.read_storage::<comp::CharacterActivity>();
    let body = ecs.read_storage::<comp::Body>();
    let scales = ecs.read_storage::<comp::Scale>();
    let stats = ecs.read_storage::<comp::Stats>();
    let facing = origins.get(boss.entity)?;
    let look = activity.get(boss.entity).and_then(|activity| activity.look_dir).unwrap_or_else(|| facing.look_dir());
    let aim = if stock.ori_modifier.buildup.is_some() { look.merge_z(facing.look_dir()) } else { look };
    // For stock Increasing spread, the first native firework follows the observed aim verbatim.
    let release = remaining + DT.as_secs_f32();
    let launch = boss.actor.pos + boss.actor.vel * release + body.get(boss.entity)?.projectile_offsets(
        facing.look_vec(), scales.get(boss.entity).map_or(1.0, |scale| scale.0));
    let speed = stock.projectile_speed * stats.get(boss.entity).map_or(1.0, |stats| stats.projectile_speed_mult);
    let travel = boss.actor.vel + *aim * speed;
    let delayed = Actor { pos: player.pos + player.vel * release, ..player };
    if !speed.is_finite() || speed < 0.0 || speed > 1.0 && (delayed.pos - launch).dot(*aim) <= 0.0 {
        return None;
    }
    let terrain = client.state().terrain();
    let our_body = BodyClearance::own(client)?;
    let (impact, flight) = purple_impact_point(&terrain, launch, travel, delayed, our_body)?;
    let seconds = release + flight;
    let body_center = delayed.pos + delayed.vel * flight + Vec3::unit_z() * (our_body.height * 0.5);
    if seconds > 0.8 || body_center.distance_squared(impact) > (*radius + our_body.radius).powi(2) {
        return None;
    }
    let (distance, hit) = terrain.ray(impact, body_center).until(|block| block.is_opaque()).max_iter(96).cast();
    (hit.is_ok() && distance + 0.1 >= impact.distance(body_center)).then_some(PurpleForecast {
        position: impact, velocity: travel, seconds, radius: *radius, projectile_uid: None,
        windup: Some((boss.actor.uid, remaining)),
    })
}

fn purple_escape_heading(client: &Client, player: Actor, impact: PurpleImpact, distance: f32) -> Option<Vec2<f32>> {
    let velocity = impact.velocity.xy();
    let away = (player.pos.xy() - impact.position.xy()).try_normalized()
        .or_else(|| Vec2::new(-velocity.y, velocity.x).try_normalized())?;
    let lateral = Vec2::new(-away.y, away.x);
    let terrain = client.state().terrain();
    let body = BodyClearance::own(client)?;
    [away, (away + lateral).normalized(), (away - lateral).normalized(), lateral, -lateral]
        .into_iter()
        .filter_map(|heading| {
            let end = player.pos + heading.with_z(0.0) * distance;
            body.supported_walk(&terrain, player.pos, end)
                .then_some((heading, end.distance_squared(impact.position)))
        })
        .max_by(|left, right| left.1.total_cmp(&right.1))
        .map(|(heading, _)| heading)
}

#[derive(Clone, Copy)]
struct PurpleGroundEscape {
    point: Vec3<f32>,
    direction: Vec2<f32>,
    impact: PurpleForecast,
    original_clearance: f32,
    expected_clearance: f32,
}

fn purple_ground_escape(
    client: &Client,
    player: Actor,
    actual: Actor,
    impact: PurpleForecast,
    arena_center: Vec2<f32>,
    partner: Option<Actor>,
) -> Option<PurpleGroundEscape> {
    let edge = mindflayer_arena_edge(actual.pos.xy(), arena_center);
    let near_edge = edge >= 27.8;
    if (!near_edge && impact.windup.is_none()) || !player.grounded || !actual.grounded || !actual.alive
        || player.uid != actual.uid || player.pos.distance_squared(actual.pos) > 1.0
        || matches!(client.current::<comp::CharacterState>(), Some(comp::CharacterState::Roll(_)))
    {
        return None;
    }
    let inward = (arena_center - actual.pos.xy()).try_normalized().unwrap_or_else(Vec2::unit_x);
    let tangent = Vec2::new(-inward.y, inward.x);
    let away = (actual.pos.xy() - impact.position.xy()).try_normalized().unwrap_or(inward);
    let projectile_direction = (impact.velocity.xy().magnitude_squared() > 2.5_f32.powi(2))
        .then(|| impact.velocity.xy().normalized());
    let flight = projectile_direction.unwrap_or(away);
    let lateral = Vec2::new(-flight.y, flight.x);
    let wall = observed_wall_contact(client);
    let body = BodyClearance::own(client)?;
    let terrain = client.state().terrain();
    let clearance = |position: Vec3<f32>| {
        (position + Vec3::unit_z() * (body.height * 0.5)).distance(impact.position) - impact.radius - body.radius
    };
    let original_clearance = [player, actual].into_iter()
        .map(|actor| clearance(actor.pos + actor.vel * impact.seconds)).fold(f32::INFINITY, f32::min);
    let coast = impact.seconds.min(0.12);
    let progress = ((impact.seconds - coast) * 6.5).min(3.5);
    let partner = partner.filter(|actor| actor.alive && (actor.pos.z - actual.pos.z).abs() <= 4.0);
    let headings = if near_edge {
        [away + inward * 0.5, away + inward, tangent + inward * 0.3, -tangent + inward * 0.3,
            tangent + inward, -tangent + inward, inward]
    } else {
        [lateral, -lateral, lateral + away * 0.45, -lateral + away * 0.45,
            lateral + away * 0.75, -lateral + away * 0.75, away]
    };
    headings
        .into_iter().filter_map(|heading| heading.try_normalized())
        .filter_map(|direction| {
            let step = direction.with_z(0.0);
            let point = actual.pos + step * 2.1;
            let runway = actual.pos + step * 4.0;
            let runway_edge = mindflayer_arena_edge(runway.xy(), arena_center);
            let motion = |actor: Actor| actor.pos + actor.vel.xy().with_z(0.0) * coast;
            let predicted = |actor: Actor| motion(actor) + step * progress;
            let expected = clearance(predicted(player)).min(clearance(predicted(actual)));
            let supported = |actor: Actor| {
                let coasting = motion(actor);
                let forecast = predicted(actor);
                let walk = body.supported_walk(&terrain, actor.pos, coasting)
                    && body.supported_walk(&terrain, coasting, runway)
                    && body.supported_walk(&terrain, coasting, forecast);
                walk || wall.is_some_and(|wall| {
                    actor.vel.xy().magnitude_squared() <= 4.0 && actor.vel.xy().dot(direction) >= -0.5
                        && mindflayer_contact_step(&terrain, body, actor.pos, point, wall)
                        && body.supported_walk(&terrain, point, runway)
                })
            };
            let fits_lane = if near_edge { direction.dot(inward) >= 0.12 }
                else { projectile_direction.is_none_or(|flight| direction.dot(flight).abs() <= 0.55) };
            let clears_partner = partner.is_none_or(|actor| {
                let offset = actual.pos.xy() - actor.pos.xy();
                let closing = (actor.vel.xy() * 0.55 - (runway.xy() - actual.pos.xy())) / 0.55;
                closest_relative_separation(offset, closing, 0.55) + 0.1 >= offset.magnitude().min(7.0)
            });
            (fits_lane && runway_edge <= edge.max(MINDFLAYER_RUNWAY_RADIUS) && clears_partner
                && clearance(point) >= clearance(actual.pos) + 0.25
                && clearance(runway) >= clearance(point)
                && (expected >= original_clearance + 0.12
                    || impact.seconds <= 0.12 && clearance(runway) >= clearance(actual.pos) + 1.0)
                && wall.is_none_or(|wall| direction.dot(wall) <= 0.1)
                && supported(player) && supported(actual))
                .then_some((point, direction, expected, expected + (edge - runway_edge) * 0.15))
        })
        .max_by(|left, right| left.3.total_cmp(&right.3))
        .map(|(point, direction, expected_clearance, _)| PurpleGroundEscape {
            point, direction, impact, original_clearance, expected_clearance,
        })
}

fn mindflayer_imminent_attack(client: &Client, player: Actor, boss: BowTarget) -> bool {
    use common::{comp::projectile::ProjectileConstructorKind, states::utils::StageSection};

    let ecs = client.state().ecs();
    let states = ecs.read_storage::<comp::CharacterState>();
    let distance = player.pos.distance(boss.actor.pos);
    let imminent =
        |timer: Duration, duration: Duration| duration.saturating_sub(timer).as_secs_f32() <= 0.3;
    match states.get(boss.entity) {
        Some(comp::CharacterState::RapidMelee(attack)) => {
            distance <= mindflayer_vortex_clearance(client, boss.actor.uid, player.uid) + 0.35
                && match attack.stage_section {
                    StageSection::Buildup => {
                        imminent(attack.timer, attack.static_data.buildup_duration)
                    }
                    StageSection::Action => {
                        !attack.exhausted || imminent(attack.timer, attack.static_data.swing_duration)
                    }
                    _ => false,
                }
        }
        Some(comp::CharacterState::BasicBeam(attack)) => {
            distance <= attack.static_data.range + 1.0
                && attack.stage_section == StageSection::Buildup
                && imminent(attack.timer, attack.static_data.buildup_duration)
        }
        Some(comp::CharacterState::BasicRanged(attack)) => {
            let in_blast_range = match &attack.static_data.projectile.kind {
                ProjectileConstructorKind::Explosive { radius, .. }
                    if attack.static_data.projectile_speed == 0.0 =>
                {
                    distance <= radius + 3.0
                }
                _ => false,
            };
            in_blast_range
                && attack.stage_section == StageSection::Buildup
                && imminent(attack.timer, attack.static_data.buildup_duration)
        }
        _ => false,
    }
}

fn can_dodge_mindflayer(client: &Client, player: Actor, movement: Vec2<f32>) -> bool {
    use common::states::utils::StageSection;

    if !player.grounded || movement == Vec2::zero() {
        return false;
    }
    let state = client.current::<comp::CharacterState>();
    let comp::CharacterAbility::Roll { energy_cost, .. } =
        comp::CharacterAbility::default_roll(state.as_ref())
    else {
        return false;
    };
    state.as_ref().is_some_and(|state| {
            matches!(state, comp::CharacterState::Idle(_) | comp::CharacterState::Wielding(_))
                || matches!(state.stage_section(), Some(StageSection::Buildup | StageSection::Recover))
                    && !matches!(state, comp::CharacterState::Roll(_))
        })
        && stock_energy(client).is_some_and(|energy| energy >= energy_cost + 5.0)
        && BodyClearance::own(client).is_some_and(|body| {
            body.supported_walk(
                &client.state().terrain(),
                player.pos,
                player.pos + movement.with_z(0.0) * 4.0,
            )
        })
}

fn bow_movement(
    client: &Client,
    player: Actor,
    target: Actor,
    reason: CombatReason,
    action_id: u64,
) -> Vec2<f32> {
    let offset = player.pos.xy() - target.pos.xy();
    let Some(outward) = offset.try_normalized() else {
        return Vec2::zero();
    };
    let radius = offset.magnitude();
    let side = if (action_id / 6) % 2 == 0 { 1.0 } else { -1.0 };
    let terrain = client.state().terrain();
    let lower_bound = match reason {
        CombatReason::CrossbowClearance => 0.35,
        _ => 0.0,
    };
    let radial = ((20.0 - radius) / 9.0).clamp(lower_bound, 1.5);
    let tangent = Vec2::new(-outward.y, outward.x) * side;
    let feet = (player.pos.z + 0.12).floor() as i32;
    [
        tangent + outward * radial,
        -tangent + outward * radial,
        outward * radial,
    ]
    .into_iter()
    .filter_map(|direction| direction.try_normalized())
    .find(|direction| {
        [0.8, 1.6, 2.4].into_iter().all(|step| {
            let column = (player.pos.xy() + *direction * step).map(|value| value.floor() as i32);
            terrain
                .get(column.with_z(feet - 1))
                .is_ok_and(|block| block.is_solid())
                && dry_air(&terrain, column.with_z(feet))
                && dry_air(&terrain, column.with_z(feet + 1))
        })
    })
    .unwrap_or_else(Vec2::zero)
}

fn bow_released(client: &Client) -> bool {
    matches!(client.current::<comp::CharacterState>(),
        Some(comp::CharacterState::BasicRanged(attack)) if attack.exhausted)
}

#[derive(Clone, Copy)]
struct MindflayerBeamCone {
    path: vek::QuadraticBezier3<f32>,
    range: f32,
    start_radius: f32,
    end_radius: f32,
}

#[derive(Clone, Copy)]
struct MindflayerBeamLane {
    target_uid: u64,
    heading: Vec2<f32>,
    until_tick: u64,
}

impl MindflayerBeamCone {
    fn clearance(self, position: Vec3<f32>, body: BodyClearance) -> f32 {
        let center = position + Vec3::unit_z() * (body.height * 0.5);
        let (fraction, closest) = self.path.binary_search_point_by_steps(center, (self.range * 5.0) as u16, 0.1);
        let radius = self.start_radius + fraction * (self.end_radius - self.start_radius);
        let horizontal = closest.xy().distance(center.xy()) - radius - body.radius;
        let vertical = (closest.z - center.z).abs() - radius - body.height * 0.5;
        horizontal.max(vertical)
    }
}

#[test]
fn beam_clearance_rewards_a_lateral_departure_from_the_native_cone() {
    let cone = MindflayerBeamCone {
        path: vek::QuadraticBezier3 {
            start: Vec3::new(0.0, 0.0, 1.0),
            ctrl: Vec3::new(8.4, 0.0, 1.0),
            end: Vec3::new(28.0, 0.0, 1.0),
        },
        range: 28.0,
        start_radius: 0.0,
        end_radius: 7.0,
    };
    let body = BodyClearance { radius: 0.55, height: 2.0 };
    assert!(cone.clearance(Vec3::new(14.0, 0.0, 0.0), body) < 0.0);
    assert!(cone.clearance(Vec3::new(14.0, 8.0, 0.0), body) > 0.0);
}

fn mindflayer_beam_escape(
    client: &Client,
    player: Actor,
    actual: Actor,
    boss: BowTarget,
    arena_center: Vec2<f32>,
    preferred: Option<Vec2<f32>>,
) -> Option<(Vec3<f32>, Vec2<f32>)> {
    use common::states::{basic_beam::beam_offsets, utils::StageSection};

    if !player.grounded || !actual.grounded || !actual.alive || player.uid != actual.uid
        || player.pos.distance_squared(actual.pos) > 1.0
    {
        return None;
    }
    let ecs = client.state().ecs();
    let states = ecs.read_storage::<comp::CharacterState>();
    let comp::CharacterState::BasicBeam(beam) = states.get(boss.entity)? else { return None; };
    if !matches!(beam.stage_section, StageSection::Buildup | StageSection::Action)
        || actual.pos.distance_squared(boss.actor.pos) > (beam.static_data.range + 5.0).powi(2)
    {
        return None;
    }
    let purple = observed_purple_impact(client, player);
    if purple.is_some_and(|impact| impact.seconds <= 0.27) {
        return None;
    }
    let (origin, aim) = if beam.stage_section == StageSection::Action {
        (boss.actor.pos + beam.beam_offset, beam.aim_dir)
    } else {
        let orientation = *ecs.read_storage::<comp::Ori>().get(boss.entity)?;
        let activity = ecs.read_storage::<comp::CharacterActivity>();
        let look = activity.get(boss.entity).and_then(|activity| activity.look_dir)
            .unwrap_or_else(|| orientation.look_dir());
        let owner_bodies = ecs.read_storage::<comp::Body>();
        let physics = ecs.read_storage::<comp::PhysicsState>();
        let ground = physics.get(boss.entity);
        let offset = beam_offsets(owner_bodies.get(boss.entity)?, look, orientation.look_vec(),
            boss.actor.vel - ground.map_or_else(Vec3::zero, |state| state.ground_vel),
            ground.and_then(|state| state.on_ground));
        (boss.actor.pos + offset, look.merge_z(orientation.look_dir()))
    };
    let range = beam.static_data.range;
    let projected = MindflayerBeamCone {
        path: vek::QuadraticBezier3 {
            start: origin,
            ctrl: origin + *aim * (range * 0.3),
            end: origin + *aim * range,
        },
        range,
        start_radius: 0.0,
        end_radius: beam.static_data.end_radius,
    };
    let beams = ecs.read_storage::<comp::Beam>();
    let active = beams.get(boss.entity).map(|beam| MindflayerBeamCone {
        path: beam.bezier, range: beam.range, start_radius: beam.start_radius, end_radius: beam.end_radius,
    });
    let body = BodyClearance::own(client)?;
    let clearance = |position| {
        let aimed = projected.clearance(position, body);
        active.map_or(aimed, |cone| aimed.min(cone.clearance(position, body)))
    };
    let baseline = clearance(actual.pos);
    if baseline > 1.2 || (actual.pos - origin).dot(*aim) <= 0.0 {
        return None;
    }
    let terrain = client.state().terrain();
    let line = aim.xy().try_normalized()?;
    let lateral = Vec2::new(-line.y, line.x);
    let wall = observed_wall_contact(client);
    let edge = mindflayer_arena_edge(actual.pos.xy(), arena_center);
    [lateral, -lateral, (lateral + line * 0.4).normalized(), (-lateral + line * 0.4).normalized(),
        (lateral - line * 0.4).normalized(), (-lateral - line * 0.4).normalized()]
        .into_iter()
        .chain(preferred)
        .filter_map(|direction| {
            let point = (player.pos.xy() + direction * 2.1).with_z(player.pos.z.floor());
            let stable = |actor: Actor| {
                let velocity = actor.vel.xy();
                let momentum = actor.pos + velocity.with_z(0.0) * 0.14;
                velocity.magnitude_squared() <= 4.0 && velocity.dot(direction) >= -1.0
                    || velocity.magnitude_squared() <= 9.0_f32.powi(2)
                        && (velocity.try_normalized().is_some_and(|heading| heading.dot(direction) >= 0.9)
                            || mindflayer_arena_edge(momentum.xy(), arena_center) <= edge.max(MINDFLAYER_RUNWAY_RADIUS)
                                && body.supported_walk(&terrain, actor.pos, momentum)
                                && body.supported_walk(&terrain, momentum, point))
            };
            let supported = |actor: Actor| {
                body.supported_walk(&terrain, actor.pos, point)
                    || wall.is_some_and(|wall| mindflayer_contact_step(&terrain, body, actor.pos, point, wall))
            };
            let improvement = clearance(point) - baseline;
            let whole_path = (1..=4).all(|step| {
                let position = actual.pos + (point - actual.pos) * (step as f32 / 4.0);
                clearance(position) >= if baseline >= 0.0 { 0.0 } else { baseline - 0.15 }
            });
            let continuous = preferred.is_some_and(|heading| heading.dot(direction) >= 0.70);
            let minimum_improvement = if continuous { -0.05 } else { 0.20 };
            (stable(player) && stable(actual) && improvement >= minimum_improvement
                && whole_path
                && supported(player) && supported(actual)
                && wall.is_none_or(|wall| direction.dot(wall) <= 0.1)
                && mindflayer_arena_edge(point.xy(), arena_center) <= edge.max(MINDFLAYER_RUNWAY_RADIUS)
                && purple.is_none_or(|impact| point.distance_squared(impact.position)
                    >= actual.pos.distance_squared(impact.position)))
                .then_some((point, direction, continuous, improvement))
        })
        .max_by(|left, right| left.2.cmp(&right.2).then_with(|| left.3.total_cmp(&right.3)))
        .map(|(point, direction, _, _)| (point, direction))
}

fn certified_mindflayer_beam_roll(
    client: &Client,
    player: Actor,
    actual: Actor,
    boss: BowTarget,
    direction: Vec2<f32>,
    arena_center: Vec2<f32>,
) -> bool {
    use common::{comp::ability::Dodgeable, states::utils::StageSection};

    let ecs = client.state().ecs();
    let states = ecs.read_storage::<comp::CharacterState>();
    let beams = ecs.read_storage::<comp::Beam>();
    if !matches!(states.get(boss.entity), Some(comp::CharacterState::BasicBeam(attack))
        if attack.stage_section == StageSection::Action)
        || !beams.get(boss.entity).is_some_and(|beam| beam.dodgeable == Dodgeable::Roll)
        || !can_dodge_mindflayer(client, player, direction)
        || !client.current::<comp::Ori>().and_then(|ori| ori.look_dir().xy().try_normalized())
            .is_some_and(|facing| facing.dot(direction) >= 0.998)
        || player.vel.xy().magnitude_squared().max(actual.vel.xy().magnitude_squared()) > 2.0_f32.powi(2)
    {
        return false;
    }
    let Some(body) = BodyClearance::own(client) else { return false; };
    let terrain = client.state().terrain();
    let lateral = Vec2::new(-direction.y, direction.x);
    [player, actual].into_iter().all(|actor| {
        let floor = actor.pos.z.floor() as i32;
        let edge = mindflayer_arena_edge(actor.pos.xy(), arena_center).max(MINDFLAYER_RUNWAY_RADIUS);
        (0..=18).all(|step| {
            let at = actor.pos.xy() + direction * (step as f32 * 0.5);
            [-0.65, 0.0, 0.65].into_iter().all(|offset| {
                let center = at + lateral * offset;
                mindflayer_arena_edge(center, arena_center) <= edge
                    && body.columns(center).all(|column| dry_floor(&terrain, column.with_z(floor)))
                    && body.clear(&terrain, center, floor, floor)
            })
        })
    })
}

fn mindflayer_floor_escape(
    client: &Client,
    player: Actor,
    actual: Actor,
    boss: Actor,
    arena_center: Vec2<f32>,
    action_id: u64,
    teammate: Option<Actor>,
) -> Option<(Vec3<f32>, Vec2<f32>, bool, bool)> {
    if !player.grounded || !actual.grounded || !actual.alive || player.uid != actual.uid
        || player.pos.distance_squared(actual.pos) > 1.0
        || actual.pos.distance_squared(boss.pos) > CombatReason::Mindflayer.range().powi(2)
    {
        return None;
    }
    let initial_distance = actual.pos.xy().distance(boss.pos.xy());
    let vortex = mindflayer_vortex_clearance(client, boss.uid, actual.uid);
    let separating = initial_distance < vortex + 0.55;
    let purple = observed_purple_impact(client, player);
    if separating && purple.is_some_and(|impact| impact.seconds <= 0.27) {
        return None;
    }
    let wall = observed_wall_contact(client);
    let edge = mindflayer_arena_edge(actual.pos.xy(), arena_center);
    let near_edge = edge >= MINDFLAYER_RUNWAY_RADIUS;
    let ordinary = mindflayer_bow_stride(client, player, boss, arena_center, action_id, teammate);
    let arc_goal = mindflayer_far_arc_goal(boss.pos.xy(), arena_center, 1.0, CombatReason::Mindflayer.range());
    let within_arc = arc_goal.is_some_and(|goal| actual.pos.xy().distance_squared(goal) <= 2.7_f32.powi(2));
    if !separating && !near_edge && (ordinary != Vec2::zero() || within_arc)
        && wall.is_none_or(|wall| ordinary.dot(wall) <= 0.2)
    {
        return None;
    }
    let away = (player.pos.xy() - boss.pos.xy()).try_normalized()
        .or_else(|| (player.pos.xy() - arena_center).try_normalized())
        .unwrap_or_else(Vec2::unit_x);
    let lateral = Vec2::new(-away.y, away.x);
    let floor = player.pos.z.floor();
    let terrain = client.state().terrain();
    let body = BodyClearance::own(client)?;
    let certified_step = |actor: Actor, point: Vec3<f32>| {
        verified_ascent_neighbor(client, actor, point).or_else(|| {
            let toward = (point.xy() - actor.pos.xy()).try_normalized()?;
            mindflayer_contact_step(&terrain, body, actor.pos, point, wall?)
                .then_some((toward, false))
        })
    };
    [away, (away + lateral).normalized(), (away - lateral).normalized(), lateral, -lateral,
        (-away + lateral).normalized(), (-away - lateral).normalized(), -away,
        (arena_center - player.pos.xy()).try_normalized().unwrap_or(-away)]
        .into_iter()
        .flat_map(|heading| [1.2, 1.8, 2.1].into_iter().flat_map(move |distance| {
            let point = player.pos.xy() + heading * distance;
            [point.with_z(floor), point.with_z(floor - 1.0), point.with_z(floor + 1.0)]
        }))
        .filter_map(|point| {
            let (direction, jump) = certified_step(player, point)?;
            let (native_direction, native_jump) = certified_step(actual, point)?;
            let speed_limit = if jump { 1.2_f32 } else { 2.0_f32 };
            let stable = |actor: Actor| {
                let velocity = actor.vel.xy();
                let speed = velocity.magnitude_squared();
                (speed <= speed_limit.powi(2) && velocity.dot(direction) >= -1.0)
                    || (separating && !jump && speed <= 9.0_f32.powi(2)
                        && velocity.try_normalized().is_some_and(|heading| heading.dot(direction) >= 0.9))
            };
            let separation = point.xy().distance(boss.pos.xy());
            let escape_gain = separation - initial_distance;
            let remains_outside_vortex = outside_vortex_path(actual.pos.xy(), point.xy(), boss.pos.xy(), vortex);
            let edge_gain = edge - mindflayer_arena_edge(point.xy(), arena_center);
            let runway = point + direction.with_z(0.0) * (4.5 - actual.pos.xy().distance(point.xy()));
            let has_runway = near_edge && !jump && body.supported_walk(&terrain, point, runway)
                && mindflayer_arena_edge(runway.xy(), arena_center) <= MINDFLAYER_RUNWAY_RADIUS
                && (!remains_outside_vortex || outside_vortex_path(point.xy(), runway.xy(), boss.pos.xy(), vortex));
            let onward_separation = separating && !jump && escape_gain >= -0.15
                && (point.xy() - boss.pos.xy()).try_normalized().is_some_and(|away| {
                    [direction, (direction + away).try_normalized().unwrap_or(direction), away].into_iter().any(|heading| {
                        let next = point + heading.with_z(0.0) * 2.4;
                        next.xy().distance(boss.pos.xy()) >= initial_distance + 0.9
                            && mindflayer_arena_edge(next.xy(), arena_center) <= edge.max(MINDFLAYER_RUNWAY_RADIUS)
                            && (!remains_outside_vortex || outside_vortex_path(point.xy(), next.xy(), boss.pos.xy(), vortex))
                            && body.supported_walk(&terrain, point, next)
                    })
                });
            let continuity = if separating && actual.vel.xy().magnitude_squared() > 1.44 {
                actual.vel.xy().try_normalized().map_or(0.0, |heading| heading.dot(direction) * 1.2)
            } else {
                0.0
            };
            let score = if remains_outside_vortex && !separating {
                edge_gain + escape_gain * 0.2
            } else {
                escape_gain + if near_edge { edge_gain * 1.4 } else { 0.0 }
            };
            let arc_progress = arc_goal.map_or(0.0, |goal| {
                (actual.pos.xy().distance(goal) - point.xy().distance(goal)) * 0.35
            });
            (jump == native_jump && direction.dot(native_direction) >= 0.9
                && stable(player) && stable(actual)
                && mindflayer_arena_edge(point.xy(), arena_center) <= edge.max(MINDFLAYER_RUNWAY_RADIUS)
                && (initial_distance <= vortex || remains_outside_vortex)
                && (escape_gain >= 0.25 || !separating && remains_outside_vortex || onward_separation)
                && (!near_edge || edge_gain >= 0.25 || has_runway || onward_separation)
                && wall.is_none_or(|wall| direction.dot(wall) <= 0.1)
                && purple.is_none_or(|impact| point.distance_squared(impact.position)
                    >= actual.pos.distance_squared(impact.position)))
                .then_some((point, direction, jump, score + arc_progress + continuity + if has_runway { 1.5 } else { 0.0 }))
        })
        .min_by(|left, right| left.2.cmp(&right.2).then_with(|| right.3.total_cmp(&left.3)))
        .map(|(point, direction, jump, _)| (point, direction, jump, separating))
}

fn mindflayer_connected_escape(
    client: &Client,
    player: Actor,
    actual: Actor,
    boss: Actor,
    arena_center: Vec2<f32>,
) -> Option<(Vec3<f32>, Vec2<f32>, bool, Vec3<f32>, usize)> {
    let separation = actual.pos.xy().distance(boss.pos.xy());
    let vortex = mindflayer_vortex_clearance(client, boss.uid, actual.uid);
    let target_distance = vortex + 0.55;
    if !(12.0..target_distance).contains(&separation) || !player.grounded || !actual.grounded || !actual.alive
        || player.uid != actual.uid || player.pos.distance_squared(actual.pos) > 1.0
        || player.vel.xy().magnitude_squared().max(actual.vel.xy().magnitude_squared()) > 4.0
        || observed_purple_impact(client, player).is_some_and(|impact| impact.seconds <= 0.65)
    {
        return None;
    }
    let away = (player.pos.xy() - boss.pos.xy()).try_normalized()?;
    let lateral = Vec2::new(-away.y, away.x);
    let excluded = std::collections::HashSet::new();
    let edge = mindflayer_arena_edge(actual.pos.xy(), arena_center).max(MINDFLAYER_RUNWAY_RADIUS);
    [away, (away + lateral).normalized(), (away - lateral).normalized()].into_iter()
        .find_map(|heading| {
            let destination = player.pos.xy() + heading * 12.0;
            let route = Exploration::connected_floor_search(client, player, destination,
                (arena_center, 0.0), &excluded, true);
            let goal = route.path.back().copied()?;
            if goal.xy().distance(boss.pos.xy()) <= target_distance {
                return None;
            }
            let mut previous = player;
            for point in route.path.iter().copied() {
                if mindflayer_arena_edge(point.xy(), arena_center) > edge
                    || point.xy().distance(boss.pos.xy()) + 0.25 < separation
                    || (separation > vortex && !outside_vortex_path(previous.pos.xy(), point.xy(), boss.pos.xy(), vortex))
                {
                    return None;
                }
                verified_ascent_neighbor(client, previous, point)?;
                previous.pos = point;
            }
            let first = route.path.front().copied()?;
            let (direction, jump) = verified_ascent_neighbor(client, player, first)?;
            let (native_direction, native_jump) = verified_ascent_neighbor(client, actual, first)?;
            (jump == native_jump && direction.dot(native_direction) >= 0.9
                && player.vel.xy().dot(direction) >= -1.0 && actual.vel.xy().dot(direction) >= -1.0
                && (!jump || player.vel.xy().magnitude_squared().max(actual.vel.xy().magnitude_squared()) <= 1.44))
                .then_some((first, direction, jump, goal, route.path.len()))
        })
}

#[derive(Clone, Copy)]
struct MindflayerCloseWallEscape {
    point: Vec3<f32>,
    direction: Vec2<f32>,
    goal: Vec3<f32>,
    covered: bool,
}

fn mindflayer_close_wall_escape(
    client: &Client,
    player: Actor,
    actual: Actor,
    target: BowTarget,
    boss: Actor,
    center: Vec2<f32>,
    partner: Option<Actor>,
) -> Option<MindflayerCloseWallEscape> {
    let separation = actual.pos.xy().distance(boss.pos.xy());
    let edge = mindflayer_arena_edge(actual.pos.xy(), center);
    if edge < 28.4 || !(1.0..9.0).contains(&separation) || !boss.alive
        || boss.uid != target.actor.uid || !actual.alive || !actual.grounded || !player.grounded
        || player.uid != actual.uid || player.pos.distance_squared(actual.pos) > 1.0
        || player.vel.xy().magnitude_squared().max(actual.vel.xy().magnitude_squared()) > 1.8_f32.powi(2)
        || matches!(client.current::<comp::CharacterState>(), Some(comp::CharacterState::Roll(_)))
    {
        return None;
    }
    let ecs = client.state().ecs();
    let boss_radius = ecs.read_storage::<comp::Body>().get(target.entity)?.max_radius()
        * ecs.read_storage::<comp::Scale>().get(target.entity).map_or(1.0, |scale| scale.0);
    let body = BodyClearance::own(client)?;
    let terrain = client.state().terrain();
    let wall = observed_wall_contact(client);
    let purple = observed_purple_impact(client, player);
    let hull = (boss_radius + body.radius + 0.25).min(separation - 0.025);
    let from = actual.pos.xy();
    let floor = actual.pos.z.floor();
    let inward = (center - from).try_normalized()?;
    let tangent = Vec2::new(-inward.y, inward.x);
    let away = (from - boss.pos.xy()).try_normalized()?;
    let partner = partner.filter(|actor| actor.alive && (actor.pos.z - actual.pos.z).abs() <= 4.0);
    let clears_hulls = |start: Vec3<f32>, end: Vec3<f32>| {
        outside_vortex_path(start.xy(), end.xy(), boss.pos.xy(), hull)
            && partner.is_none_or(|actor| {
                let clearance = start.xy().distance(actor.pos.xy()).min(2.0).max(0.05) - 0.025;
                outside_vortex_path(start.xy(), end.xy(), actor.pos.xy(), clearance)
            })
    };
    let allows_blast = |point: Vec3<f32>| purple.is_none_or(|impact| {
        point.distance_squared(impact.position) >= actual.pos.distance_squared(impact.position)
    });
    let level_or_drop = |actor: Actor, point: Vec3<f32>| {
        verified_ascent_neighbor(client, actor, point).filter(|(_, jump)| !jump).map(|(direction, _)| direction)
            .or_else(|| wall.and_then(|wall| {
                let direction = (point.xy() - actor.pos.xy()).try_normalized()?;
                mindflayer_contact_step(&terrain, body, actor.pos, point, wall).then_some(direction)
            }))
    };
    [tangent, -tangent, tangent + inward * 0.35, -tangent + inward * 0.35, inward, away]
        .into_iter().filter_map(|heading| heading.try_normalized())
        .flat_map(|direction| [0.9, 1.45].into_iter().flat_map(move |distance| {
            let step = from + direction * distance;
            [step.with_z(floor), step.with_z(floor - 1.0)]
        }))
        .filter_map(|point| {
            let direction = level_or_drop(player, point)?;
            let native_direction = level_or_drop(actual, point)?;
            if direction.dot(native_direction) < 0.90 || player.vel.xy().dot(direction) < -0.55
                || actual.vel.xy().dot(direction) < -0.55 || !clears_hulls(actual.pos, point) || !clears_hulls(player.pos, point)
                || mindflayer_arena_edge(point.xy(), center) > edge || !allows_blast(point)
            {
                return None;
            }
            let foothold = Actor { pos: point, vel: Vec3::zero(), ..actual };
            [direction, direction + inward * 0.45, inward, away, direction + away * 0.55]
                .into_iter().filter_map(|heading| heading.try_normalized())
                .flat_map(|heading| {
                    let next = point.xy() + heading * 2.1;
                    [next.with_z(point.z), next.with_z(floor - 1.0)]
                })
                .filter_map(|goal| {
                    let gain = goal.xy().distance(boss.pos.xy()) - separation;
                    let edge_gain = edge - mindflayer_arena_edge(goal.xy(), center);
                    if gain < 0.60 || edge_gain < 0.50 || !allows_blast(goal) || !clears_hulls(point, goal)
                         || !verified_ascent_neighbor(client, foothold, goal).is_some_and(|(_, jump)| !jump)
                    {
                        return None;
                    }
                    let covered = terrain_covers_actor(&terrain, boss.pos + Vec3::unit_z() * 3.0, goal, body.height);
                    let score = gain + edge_gain * 0.6 + if covered { 2.0 } else { 0.0 };
                    Some((MindflayerCloseWallEscape { point, direction, goal, covered }, score))
                }).max_by(|left, right| left.1.total_cmp(&right.1))
        })
        .max_by(|left, right| left.1.total_cmp(&right.1))
        .map(|(escape, _)| escape)
}

fn lead_firebomb_safe(client: &Client, player: Actor, actual: Actor, boss: Actor) -> bool {
    boss.alive && boss.health > BOSS_TEST_TEAMMATE_STOP_HP
        && player.uid == actual.uid && actual.alive && player.grounded && actual.grounded
        && player.health.min(actual.health) > 45.0 && player.pos.distance_squared(actual.pos) <= 1.0
        && (actual.pos.z - boss.pos.z).abs() <= 5.0
        && actual.pos.xy().distance_squared(boss.pos.xy())
            >= mindflayer_vortex_clearance(client, boss.uid, actual.uid).powi(2)
        && observed_purple_impact(client, player).is_none_or(|impact| impact.seconds > 0.60)
        && boss_teammate::firebomb_recovery_window(client, player, boss)
}

fn attack_target(
    game: &mut NativeGame,
    core: &mut gamer::Host,
    action_id: u64,
    sample: Authority,
    player: Actor,
    target: BowTarget,
    reason: CombatReason,
    arena_center: Vec2<f32>,
    beam_lane: Option<MindflayerBeamLane>,
    firebomb: Option<(Actor, common::util::Dir)>,
    ranged_recovery_orbit: bool,
    max_ticks: u64,
    trace: &mut Trace,
) -> Result<u64> {
    let energy_before = (reason == CombatReason::Mindflayer).then(|| stock_energy(&game.client)).flatten();
    let mut view = observed(target.actor.pos.xy(), player);
    view.family = 2;
    view.flags |= 8;
    view.target_uid = target.actor.uid;
    view.target = xyz(target.actor.pos);
    view.target_health = target.actor.health.into();
    core.frame(sample.tick, sample.simulation_ns)?;
    core.observe_playthrough_target(&mut view, sample.tick, sample.simulation_ns)?;
    let bow_shot = |client: &Client, player, target, ally| {
        if matches!(reason, CombatReason::Mindflayer | CombatReason::MindflayerHusk)
            && let Some(aim) = mindflayer_precision_aim(client, player, target, ally)
        {
            return Some(aim);
        }
        bow_aim(client, player, target)
    };
    let direction = firebomb.map(|(_, aim)| aim).or_else(|| bow_shot(&game.client, player, target, sample.teammate))
        .ok_or("unable to aim the native ranged weapon")?;
    let weapon = game.boss_lead_weapon(sample);
    let command = gamer::Command {
        size: size_of::<gamer::Command>() as u32,
        kind: 2,
        direction: xyz(*direction),
        argument: target.actor.uid,
        ..Default::default()
    };
    let packet = core.start(action_id, command)?;
    if !core.deliver(&packet)? {
        return Err("the native bow attack was not admitted".into());
    }
    trace.add(json!({"type":"native_action_started","action_id":action_id,"action":"primary","server_tick":sample.tick,
        "core_request_id":packet.packet.request_id,"core_observation_sequence":view.sequence,"target_uid":target.actor.uid,
        "direction":command.direction,"reason":reason.label(),"weapon":weapon,
        "ranged_recovery_orbit":ranged_recovery_orbit}))?;
    game.client
        .handle_input(comp::InputKind::Primary, true, None, None);
    let mut used = 0;
    let mut attacking = false;
    let mut released = false;
    let mut previous_release = bow_released(&game.client);
    let mut damage_events = 0;
    let mut last_boss = target.actor;
    let mut lost_boss_ticks = 0;
    let mut dodge_heading = None;
    let mut dodge_observed = false;
    let mut last_purple_report = None;
    let mut firebomb_renewed = false;
    let mut latest_authority = sample;
    // Allow the stock bow to finish its windup at minimum durability speed.
    let burst_ticks = if player.wielding && firebomb.is_none() { 36 } else { 54 };
    for _ in 0..max_ticks.min(burst_ticks) {
        let current = game.player().filter(|actor| actor.alive);
        let tracked = current.and_then(|player| {
            let range = if firebomb.is_some() { reason.range().max(40.0) } else { reason.range() };
            visible_bow_target(&game.client, player, target.entity, range)
                .filter(|current| current.actor.uid == target.actor.uid)
                .map(|target| (player, target))
        });
        if reason == CombatReason::Mindflayer && firebomb.is_none() && used > 0
            && game.boss_lead_staff_available()
            && let Some((player, target)) = tracked
            && let Some(actual) = latest_authority.player
            && let Some(boss) = latest_authority.mindflayer.filter(|boss| boss.uid == target.actor.uid)
            && boss_teammate::visible_husk_summon(&game.client, player, target, boss, false)
            && lead_firebomb_safe(&game.client, player, actual, boss)
        {
            break;
        }
        if reason == CombatReason::Mindflayer && used > 0
            && let Some((player, boss)) = tracked
            && let Some(actual) = latest_authority.player
            && (mindflayer_blink_escape(&game.client, player, actual, boss, arena_center).is_some()
                || mindflayer_beam_escape(&game.client, player, actual, boss, arena_center,
                    beam_lane.filter(|lane| lane.target_uid == boss.actor.uid
                        && latest_authority.tick < lane.until_tick).map(|lane| lane.heading)).is_some())
        {
            break;
        }
        if reason == CombatReason::MindflayerHusk && used > 0
            && let Some((player, actual)) = current.zip(latest_authority.player)
            && let Some(owner) = latest_authority.mindflayer
            && mindflayer_husk_pack_escape(&game.client, player, actual, owner, arena_center,
                latest_authority.teammate, firebomb.is_some() && game.boss_lead_weapon(latest_authority) == Some(BOSS_TEST_STAFF)).is_some()
        {
            break;
        }
        let purple = current.filter(|_| matches!(reason, CombatReason::Mindflayer | CombatReason::MindflayerHusk))
            .and_then(|player| observed_purple_impact(&game.client, player));
        let purple_forecast = purple.map(PurpleForecast::from).or_else(|| {
            let player = current.filter(|_| matches!(reason, CombatReason::Mindflayer | CombatReason::MindflayerHusk))?;
            let boss = latest_authority.mindflayer.filter(|actor| actor.alive)?;
            let target = bow_target_by_uid(&game.client, player, boss.uid, CombatReason::Mindflayer.range())?;
            observed_purple_windup(&game.client, player, target)
        });
        if used > 0 && let Some(((player, actual), forecast)) = current.zip(latest_authority.player).zip(purple_forecast)
            && purple_ground_escape(&game.client, player, actual, forecast, arena_center, latest_authority.teammate).is_some()
        {
            break;
        }
        if used > 0 && matches!(reason, CombatReason::Mindflayer | CombatReason::MindflayerHusk)
            && let Some((player, actual)) = current.zip(latest_authority.player)
            && let Some(native_boss) = latest_authority.mindflayer.filter(|boss| boss.alive)
            && let Some(target) = (if reason == CombatReason::Mindflayer {
                tracked.map(|(_, target)| target)
            } else {
                bow_target_by_uid(&game.client, player, native_boss.uid, CombatReason::Mindflayer.range())
            })
            && (mindflayer_summon_spacing(&game.client, player, actual, target, native_boss, arena_center,
                    latest_authority.teammate).is_some()
                || native_boss.vel.xy().magnitude_squared() >= 1.25_f32.powi(2)
                    && mindflayer_chase_escape(&game.client, player, actual, target, native_boss, arena_center,
                        latest_authority.teammate).is_some())
        {
            break;
        }
        let purple_stride = current.zip(purple).and_then(|(player, impact)| {
            purple_escape_heading(&game.client, player, impact, 2.4)
        });
        let recovery_heading = ranged_recovery_orbit.then(|| {
            let (player, target) = tracked?;
            let (actual, boss) = latest_authority.player.zip(latest_authority.mindflayer)?;
            mindflayer_ranged_recovery_orbit(&game.client, player, actual, target, boss, arena_center,
                latest_authority.teammate, reason.range())
        }).flatten();
        if ranged_recovery_orbit && used > 0 && recovery_heading.is_none()
            && latest_authority.player.zip(latest_authority.mindflayer).is_some_and(|(role, boss)| {
                role.pos.xy().distance(boss.pos.xy())
                    < mindflayer_vortex_clearance(&game.client, boss.uid, role.uid) + 0.55
            })
        {
            break;
        }
        let move_dir = if reason == CombatReason::Mindflayer {
            if let Some((_, boss)) = tracked {
                last_boss = boss.actor;
                lost_boss_ticks = 0;
            } else {
                lost_boss_ticks += 1;
            }
            purple_stride.or(recovery_heading).unwrap_or_else(|| current.map_or_else(Vec2::zero, |actor| {
                mindflayer_bow_stride(&game.client, actor, last_boss, arena_center, action_id, latest_authority.teammate)
            }))
        } else {
            tracked.map_or_else(Vec2::zero, |(actor, target)| {
                bow_movement(&game.client, actor, target.actor, reason, action_id)
            })
        };
        let rolling = dodge_heading.is_some()
            && matches!(game.client.current::<comp::CharacterState>(), Some(comp::CharacterState::Roll(_)));
        if dodge_observed && !rolling {
            break;
        }
        let requested_heading = if reason == CombatReason::Mindflayer && dodge_heading.is_none() {
            current.zip(purple.filter(|impact| impact.seconds <= 0.27))
                .and_then(|(actor, impact)| purple_escape_heading(&game.client, actor, impact, 8.0))
                .or_else(|| tracked.filter(|(actor, boss)| mindflayer_imminent_attack(&game.client, *actor, *boss))
                    .map(|_| move_dir))
                .filter(|heading| current.is_some_and(|actor| can_dodge_mindflayer(&game.client, actor, *heading)))
        } else {
            None
        };
        if let Some(impact) = purple.filter(|impact| last_purple_report != Some(impact.projectile_uid)) {
            last_purple_report = Some(impact.projectile_uid);
            trace.add(json!({"type":"native_mindflayer_purple_threat","server_tick":game.authority()?.tick,
                "uid":player.uid,"action_id":action_id,"projectile_uid":impact.projectile_uid,
                "forecast_impact":xyz(impact.position),"impact_seconds":impact.seconds,"radius":impact.radius,
                "stride":purple_stride,"roll_requested":requested_heading.is_some()}))?;
        }
        let request_dodge = requested_heading.is_some();
        if let Some(heading) = requested_heading {
            dodge_heading = Some(heading);
            game.client
                .handle_input(comp::InputKind::Roll, true, None, None);
        }
        let retreat_safe = if reason == CombatReason::WithdrawingFromWolf {
            let authority = game.authority()?;
            tracked.is_some_and(|(player, target)| {
                player.grounded
                    && player.health >= 80.0
                    && authority.player.is_some_and(|own| {
                        own.uid == player.uid && own.alive && own.grounded && own.health >= 80.0
                    })
                    && player.pos.xy().distance_squared(target.actor.pos.xy()) >= 36.0
                    && outward_bow_lane(player, target.actor, move_dir)
            })
        } else if reason == CombatReason::CrossbowClearance {
            let authority = game.authority()?;
            tracked.is_some_and(|(player, target)| {
                crossbow_clearance_safe(game, player, authority, target, move_dir)
            }) && sample.player.zip(authority.player).is_some_and(|(initial, actual)| {
                actual.health >= initial.health
            })
        } else {
            true
        };
        if !retreat_safe && used > 0 {
            break;
        }
        let mut renewed_aim = false;
        let aimed = tracked
            .filter(|(player, _)| {
                retreat_safe && (reason != CombatReason::RecentAttacker || player.health >= 75.0)
            })
            .and_then(|(player, target)| {
                if let Some((owner, _)) = firebomb {
                    let (actual, boss) = latest_authority.player.zip(latest_authority.mindflayer)?;
                    if boss.uid != owner.uid || !lead_firebomb_safe(&game.client, player, actual, boss) {
                        return None;
                    }
                    boss_teammate::lead_firebomb_aim(&game.client, player, latest_authority.teammate, boss,
                        None, Some(target.actor.uid)).map(|(_, aim)| aim).or_else(|| {
                            let aim = stock_firebomb_windup_aim(&game.client, boss, latest_authority.teammate,
                                target.actor.uid, latest_authority.tick.saturating_sub(sample.tick));
                            renewed_aim = aim.is_some();
                            aim
                        })
                } else {
                    bow_shot(&game.client, player, target, latest_authority.teammate)
                }
            });
        if renewed_aim && !firebomb_renewed {
            let native_stage = game.client.current::<comp::CharacterState>().and_then(|state| match state {
                comp::CharacterState::Idle(_) => Some(String::from("Idle")),
                comp::CharacterState::Wielding(_) => Some(String::from("Wielding")),
                _ => state.stage_section().map(|stage| format!("{stage:?}")),
            });
            trace.add(json!({"type":"native_boss_lead_firebomb_windup_retained","server_tick":latest_authority.tick,
                "uid":player.uid,"target_uid":target.actor.uid,"action_id":action_id,"native_stage":native_stage}))?;
            firebomb_renewed = true;
        }
        if released || aimed.is_none() || request_dodge || purple.is_some_and(|impact| impact.seconds <= 0.30) {
            game.client
                .handle_input(comp::InputKind::Primary, false, None, None);
        }
        let dodge_dir = dodge_heading.filter(|_| request_dodge || rolling);
        let inputs = comp::ControllerInputs {
            move_dir: if retreat_safe {
                dodge_dir.unwrap_or(move_dir)
            } else {
                Vec2::zero()
            },
            look_dir: dodge_dir
                .and_then(|heading| common::util::Dir::from_unnormalized(heading.with_z(0.0)))
                .or(aimed)
                .unwrap_or(direction),
            ..Default::default()
        };
        let tick = game.tick(inputs);
        if request_dodge {
            game.client
                .handle_input(comp::InputKind::Roll, false, None, None);
        }
        let events = match tick {
            Ok(events) => events,
            Err(error) => {
                core.unknown()?;
                return Err(error);
            }
        };
        used += 1;
        let sample = game.authority()?;
        latest_authority = sample;
        if let Some(heading) = dodge_heading.filter(|_| !dodge_observed)
            && matches!(game.client.current::<comp::CharacterState>(), Some(comp::CharacterState::Roll(_)))
        {
            dodge_observed = true;
            trace.add(json!({"type":"native_mindflayer_dodge_observed","server_tick":sample.tick,
                "uid":player.uid,"target_uid":target.actor.uid,"action_id":action_id,
                "movement":xyz(heading.with_z(0.0))}))?;
        }
        attacking |= sample
            .player
            .is_some_and(|actor| actor.uid == player.uid && actor.attacking);
        let release = bow_released(&game.client);
        released |= release && !previous_release;
        previous_release = release;
        for event in events {
            if let Some((owner, _)) = firebomb
                && let veloren_client::Event::Outcome(Outcome::HealthChange { ref info, .. }) = event
                && info.by.is_some_and(|source| source.uid().0.get() == player.uid) && info.amount < 0.0
                && matches!(info.cause, Some(common::DamageSource::Attack(common::combat::AttackSource::Explosion)))
            {
                let ecs = game.client.state().ecs();
                let entity = ecs.read_resource::<common::uid::IdMaps>().uid_entity(info.target);
                let bodies = ecs.read_storage::<comp::Body>();
                let alignments = ecs.read_storage::<comp::Alignment>();
                let owned_husk = entity.and_then(|entity| alignments.get(entity).zip(bodies.get(entity)))
                    .is_some_and(|(alignment, body)| owned_mindflayer_husk(alignment, body, owner.uid));
                damage_events += 1;
                trace.add(json!({"type":"native_boss_lead_firebomb_damage","server_tick":sample.tick,
                    "observed_during_action_id":action_id,"uid":player.uid,"target_uid":info.target.0.get(),
                    "owner_uid":owner.uid,"owned_husk":owned_husk,"weapon":weapon,
                    "amount":info.amount,"instance":info.instance}))?;
            }
            if let veloren_client::Event::Outcome(Outcome::HealthChange { info, .. }) = event
                && info.target.0.get() == target.actor.uid
                && info
                    .by
                    .is_some_and(|source| source.uid().0.get() == player.uid)
                && info.amount < 0.0
                && info.cause
                    == Some(common::DamageSource::Attack(
                        common::combat::AttackSource::Projectile,
                    ))
            {
                damage_events += 1;
                trace.add(
                    json!({"type":"native_projectile_damage","server_tick":sample.tick,
                    "observed_during_action_id":action_id,"uid":player.uid,"target_uid":target.actor.uid,
                    "amount":info.amount,"instance":info.instance,"precise":info.precise}),
                )?;
            }
        }
        if reason == CombatReason::WithdrawingFromWolf && released {
            break;
        }
        if reason == CombatReason::CrossbowClearance && damage_events > 0 {
            break;
        }
        if (reason == CombatReason::Mindflayer || firebomb.is_some()) && released && !rolling
            && matches!(game.client.current::<comp::CharacterState>(), Some(comp::CharacterState::Wielding(_)))
            && sample.player.is_some_and(|actor| {
                actor.uid == player.uid && actor.alive && actor.wielding && !actor.attacking
            })
        {
            break;
        }
        if lost_boss_ticks >= 8 && !rolling {
            break;
        }
    }
    game.client
        .handle_input(comp::InputKind::Primary, false, None, None);
    let after = match game.authority_after(sample.tick) {
        Ok(sample) => sample,
        Err(error) => {
            core.unknown()?;
            return Err(error);
        }
    };
    if after.player.is_none_or(|actor| actor.uid != player.uid) {
        core.unknown()?;
        return Err("no native bow action receipt".into());
    }
    core.frame(after.tick, after.simulation_ns)?;
    core.complete(after.tick, after.simulation_ns, attacking)?;
    trace.add(json!({"type":"native_action_receipt","action_id":action_id,"action":"primary","server_tick":after.tick,
        "core_request_id":packet.packet.request_id,"target_uid":target.actor.uid,"confirmed":attacking,
        "ranged_release_observed":released,"attributed_damage_events_observed":damage_events,"weapon":weapon,
        "ranged_recovery_orbit":ranged_recovery_orbit}))?;
    if reason == CombatReason::Mindflayer {
        let distance = |own: Option<Actor>, boss: Option<Actor>| {
            own.zip(boss).map(|(own, boss)| own.pos.distance(boss.pos))
        };
        let boss_before = sample.mindflayer.filter(|boss| boss.uid == target.actor.uid);
        let boss_after = after.mindflayer.filter(|boss| boss.uid == target.actor.uid);
        trace.add(json!({"type":"native_mindflayer_burst","server_tick":after.tick,"action_id":action_id,
            "uid":player.uid,"target_uid":target.actor.uid,
            "player_health_before":sample.player.map(|actor|actor.health),"player_health_after":after.player.map(|actor|actor.health),
            "boss_health_before":boss_before.map(|actor|actor.health),"boss_health_after":boss_after.map(|actor|actor.health),
            "player_position_before":sample.player.map(|actor|xyz(actor.pos)),"player_position_after":after.player.map(|actor|xyz(actor.pos)),
            "boss_position_before":boss_before.map(|actor|xyz(actor.pos)),"boss_position_after":boss_after.map(|actor|xyz(actor.pos)),
            "distance_before":distance(sample.player,boss_before),"distance_after":distance(after.player,boss_after),
            "client_energy_before":energy_before,"client_energy_after":stock_energy(&game.client)}))?;
    }
    Ok(used)
}

pub(super) fn play(
    game: &mut NativeGame,
    core: &mut gamer::Host,
    opts: &Options,
    home: Vec3<f32>,
    goal: Option<Vec2<f32>>,
    trace: &mut Trace,
) -> Result<Value> {
    if opts.ticks == 0 {
        return Ok(json!({"stage":"native_start","passed":false}));
    }
    let goal = goal.ok_or("the native player map has no Cultist Dungeon")?;
    // The map marker reports the origin of the site chunk. Cultist generation uses its center.
    let cultist_center = TerrainChunkSize::center_wpos(overland::chunk(goal)).as_::<f32>();
    let (mut module, return_radius) = opts
        .route
        .as_ref()
        .map(|route| recovery(route, trace))
        .transpose()?
        .map_or((None, 24.0), |(module, radius)| (Some(module), radius));
    let mut gamer = Gamer::new();
    let observed_surface_routes = opts.observed_surface_routes(&goal).collect::<Vec<_>>();
    let mut elapsed = 0;
    let mut previous_host_tick = 0;
    let mut stage = "overland_route";
    let mut route_calls = 0;
    let mut receipts = 0;
    let mut attempts = std::collections::HashSet::new();
    let mut attempted_trades = std::collections::HashSet::new();
    let mut attempted_bow_trades = std::collections::HashSet::new();
    let mut hunter_approach = None::<(u64, u64, Vec3<f32>, u64)>;
    let mut next_town_observation = 0;
    let mut attempted_chests = std::collections::HashSet::new();
    let mut chest_approach = None::<(Vec3<i32>, Vec3<f32>, u64)>;
    let mut attempted_repairs = std::collections::HashSet::new();
    let mut repair_approach: Option<(Vec3<i32>, Vec3<f32>, u64)> = None;
    let mut next_equipment_probe = 0;
    let mut supplies = 0;
    let mut supply_search = SupplySearch::default();
    let mut glide = GlideDescent { observed_glide: opts.observed_ascent_glide(&goal), ..Default::default() };
    let mut exploration = Exploration::new();
    let mut cultist_descent = CultistDescent::default();
    let mut tier_descent = CultistDescent::default();
    let mut observed_center = ObservedCultistCenter::default();
    let mut portal_route = None::<CultistPortalRoute>;
    let mut next_portal_survey = 0;
    let mut committed_entrance_tier = None;
    let mut next_ground_shockwave_hop = 0;
    let mut next_ranged_cover_report = 0;
    let mut portals_used = std::collections::HashSet::new();
    let mut portal_attempts = std::collections::HashMap::<u64, u64>::new();
    let mut blocked_portals = std::collections::HashSet::new();
    let mut defensive_bursts = std::collections::HashMap::<u64, u8>::new();
    let mut entered = false;
    let mut observed_cultist_site = false;
    let mut outside_cultist: Option<(u64, u64, u8)> = None;
    let mut returning_to_cultist = false;
    let mut boss_seen = std::collections::HashSet::new();
    let mut boss_defeated = false;
    let mut focused_mindflayer_husk = None;
    let mut mindflayer_beam_lane = None::<MindflayerBeamLane>;
    let mut next_arena_roll = 0;
    let mut surface_exit: Option<SurfaceExit> = None;
    let mut last_heal: Option<u64> = None;
    let mut boss_moving_potion = BossMovingPotion::default();
    let mut next_craft_probe = 0;
    let mut next_cauldron_scan = 0;
    let mut cauldron_approach: Option<(Vec3<i32>, Vec3<f32>)> = None;
    let mut escape_route = EscapeRoute::default();
    let mut recent_dungeon_retreat = None::<(Vec2<f32>, u64, u64)>;
    let mut retreat_wait_reported = false;
    let mut escape_roll = EscapeRoll::default();
    let mut moving_potion = MovingPotion::default();
    let mut precontact_route = PrecontactRoute::default();
    let mut bypass_sneak = BypassSneak::default();
    let mut visible_hostile_costs = VisibleHostileCosts::default();
    let mut coarse_route = overland::OverlandRoute::default();
    let mut coarse_leg = None::<Vec2<f32>>;
    let mut next_no_gain_report = 0;
    let mut next_ground_recovery = 0;
    let mut hovering_ground = None::<(Vec3<f32>, u64)>;
    let mut uphill_progress = None::<UphillProgress>;
    let mut uphill_climb = None::<CultistWallClimb>;
    let mut uphill_footsteps = std::collections::VecDeque::<Vec3<f32>>::new();
    let mut uphill_backtrack = None::<(Vec3<f32>, u64)>;
    let mut uphill_detour = None::<UphillDetour>;
    let mut attempted_uphill_footholds = std::collections::HashSet::<Vec3<i32>>::new();
    let mut attempted_observed_inputs = std::collections::HashSet::<usize>::new();
    let mut hazards = opts.hazards.clone();
    let mut rejoin: Option<ObservedRejoin> = None;
    let mut rejoin_considered = false;
    let mut goal_flank: Option<GoalFlank> = None;
    let mut cultist_approach = CultistSurfaceApproach::default();
    let mut flank_considered = false;
    let mut flank_progress: Option<(f32, u64)> = None;
    let mut respawns = 0;
    let mut checked_fires = std::collections::HashSet::new();
    let mut campfire_progress = std::collections::HashMap::<u64, (f32, u64)>::new();
    let mut attempted_cauldron_approaches = std::collections::HashSet::new();
    let mut last_local_source: Option<LocalGoalSource> = None;
    let mut local_progress: Option<(f32, u64)> = None;
    let mut last_confirmed_waypoint = game.authority()?.waypoint;
    let mut last_checkpoint = game
        .player()
        .ok_or("missing player at initial checkpoint")?
        .pos;
    let initial_stock = supply_counts(game.client.state().ecs(), game.client.entity());
    let initial_authority = game.authority()?;
    let mut observed_camp = if opts.skip_town_restock && !opts.prepare_bow
        && (opts.replay_observed_path
            || last_checkpoint.xy().distance_squared(goal) > ObservedCampApproach::DIRECT_DUNGEON_RANGE.powi(2))
    {
        ObservedCampApproach::select(opts, &game.client, last_checkpoint, goal, initial_authority.tick, trace)?
    } else {
        None
    };
    let requested_town = if let Some(town) = opts.prepare_bow_town {
        if !game.client.sites().values().any(|site| site.marker.kind == MarkerKind::Town && site.marker.wpos == town) {
            return Err("preparation requires a town on the native player map".into());
        }
        Some(town)
    } else {
        None
    };
    let mut bow_preparation = if opts.prepare_bow
        && (initial_authority.bow.is_some_and(|bow| bow.power <= 0.25 && bow.durability_multiplier <= 0.5)
            || requested_town.is_some() && !opts.preparation_completed && initial_stock[minor_potion_index()] == 0)
        && let Some(town) = requested_town.or_else(|| nearby_town(&game.client, last_checkpoint.xy(), 3000.0))
    {
        let distance = last_checkpoint.xy().distance(town);
        if requested_town.is_some() {
            observed_camp = ObservedCampApproach::toward_destination(
                opts, &game.client, last_checkpoint, town, initial_authority.tick, trace,
            )?;
        }
        let routed_distance = observed_camp.as_ref().map_or(distance, |camp| {
            last_checkpoint.xy().distance(camp.point.xy()) + camp.point.xy().distance(town)
        });
        let travel_ticks = if requested_town.is_some() {
            ((f64::from(routed_distance) * 24.0) as u64).clamp(BowPreparation::TRAVEL_TICKS, 132_000)
        } else {
            BowPreparation::TRAVEL_TICKS
        };
        trace.add(json!({"type":"native_bow_preparation_selected","server_tick":initial_authority.tick,
            "town":[town.x,town.y],"distance":distance,"start":xyz(last_checkpoint),
            "travel_limit_ticks":travel_ticks,"town_scan_ticks":BowPreparation::SCOUT_TICKS}))?;
        Some(BowPreparation {
            town,
            require_potion: requested_town.is_some(),
            travel_ticks,
            best_distance: distance,
            improved_at: 0,
            arrived_at: None,
            visited: Default::default(),
            scout_index: 0,
            scout_target: None,
            scouted_waypoints: Default::default(),
        })
    } else {
        None
    };
    if requested_town.is_some() && bow_preparation.is_none() {
        if opts.preparation_completed {
            trace.add(json!({"type":"native_prior_preparation_resumed","server_tick":initial_authority.tick,
                "position":xyz(last_checkpoint),"authoritative_bow_power":initial_authority.bow.map(|bow|bow.power),
                "owned_minor_potions":initial_stock[minor_potion_index()]}))?;
        }
        observed_camp = ObservedCampApproach::toward_destination(
            opts, &game.client, last_checkpoint, goal, initial_authority.tick, trace,
        )?;
    }
    let mut restock_town = if !opts.skip_town_restock && bow_preparation.is_none() && opts.hazards.len() >= 8
        && initial_stock[minor_potion_index()] == 0
    {
        nearby_town(&game.client, last_checkpoint.xy(), 450.0)
    } else {
        None
    };
    let mut restock_started = 0u64;
    let mut restock_reopened = false;
    let mut checkpoint_town = if restock_town.is_none() && bow_preparation.is_none() {
        overland::settlement_checkpoint(&game.client, last_checkpoint.xy(), goal)
    } else {
        None
    };
    if let Some(town) = restock_town {
        trace.add(
            json!({"type":"native_town_restock_selected","server_tick":game.authority()?.tick,
            "town":[town.x,town.y],"camp":xyz(last_checkpoint),"owned_minor_potions":0,
            "own_death_hazards":opts.hazards.len(),"client_tick_limit":TOWN_RESTOCK_TICKS}),
        )?;
    }
    let mut town_scan_started = None;
    let mut town_best_progress: Option<(f32, u64)> = None;
    let mut town_respawns = 0u32;
    if let Some(town) = checkpoint_town {
        trace.add(
            json!({"type":"native_checkpoint_town_selected","server_tick":game.authority()?.tick,
            "position":[town.x,town.y]}),
        )?;
    }
    let pause_path = opts.output.join("stop.request");
    while elapsed < opts.ticks {
        if pause_path.is_file() {
            let tick = game.authority()?.tick;
            if bypass_sneak.update(game, false, tick, trace)? {
                game.tick(comp::ControllerInputs::default())?;
                elapsed += 1;
                continue;
            }
            stage = "paused";
            trace.add(
                json!({"type":"native_pause_requested","server_tick":game.authority()?.tick,
                "elapsed_client_ticks":elapsed,"completed_action_batches":gamer.next_action - 1}),
            )?;
            break;
        }
        let player = game.player().ok_or("missing client player")?;
        if moving_potion.pending.is_some() {
            moving_potion.observe(game, game.authority()?, trace)?;
        }
        boss_defeated |= game.record_deaths(trace, Some(&mut *core))?;
        if !player.alive {
            stage = "player_died";
            observed_cultist_site = false;
            outside_cultist = None;
            returning_to_cultist = false;
            let death_sample = game.authority()?;
            boss_moving_potion.observe(game, death_sample, Some("native_player_death"), trace)?;
            if let Some(actual) = death_sample.player.filter(|actual| actual.uid == player.uid) {
                observed_center.stop(actual, death_sample.tick, "native_death", trace)?;
            }
            cultist_approach.finish(&mut game.client, death_sample.tick, "native_death", trace)?;
            cultist_approach = CultistSurfaceApproach::default();
            last_local_source = None;
            local_progress = None;
            if let Some(flank) = goal_flank.take() {
                trace.add(json!({"type":"native_goal_flank_ended","server_tick":game.authority()?.tick,
                    "reason":"native_death","point":[flank.point.x,flank.point.y],
                    "position":xyz(player.pos)}))?;
            }
            flank_progress = None;
            if let Some(candidate) = rejoin.take() {
                trace.add(json!({"type":"native_observed_rejoin_ended","server_tick":game.authority()?.tick,
                    "reason":"native_death","point":[candidate.point.x,candidate.point.y],
                    "leg":candidate.leg,"position":xyz(player.pos)}))?;
            }
            if boss_defeated {
                break;
            }
            let (used, revived) = respawn(game, player, (opts.ticks - elapsed).min(120), trace)?;
            elapsed += used;
            if !revived {
                break;
            }
            respawns += 1;
            if requested_town.is_some() {
                let restored = game.authority()?;
                observed_camp = if let Some(actual) = restored.player.filter(|actor| actor.uid == player.uid && actor.alive) {
                    let destination = bow_preparation.as_ref().map_or(goal, |preparation| preparation.town);
                    ObservedCampApproach::toward_destination(opts, &game.client, actual.pos, destination, restored.tick, trace)?
                } else {
                    None
                };
            } else if opts.skip_town_restock && !opts.prepare_bow {
                observed_camp = None;
                let restored = game.authority()?;
                if let Some(actual) = restored.player.filter(|actor| {
                    actor.uid == player.uid && actor.alive
                        && (opts.replay_observed_path
                            || actor.pos.xy().distance_squared(goal) > ObservedCampApproach::DIRECT_DUNGEON_RANGE.powi(2))
                }) {
                    observed_camp = ObservedCampApproach::select(
                        opts, &game.client, actual.pos, goal, restored.tick, trace,
                    )?;
                }
            }
            cauldron_approach = None;
            repair_approach = None;
            chest_approach = None;
            hunter_approach = None;
            uphill_climb = None;
            uphill_footsteps.clear();
            uphill_backtrack = None;
            uphill_detour = None;
            attempted_observed_inputs.clear();
            next_cauldron_scan = 0;
            if !opts.skip_town_restock && !restock_reopened && restock_town.is_none() && bow_preparation.is_none() {
                let restored = game.authority()?;
                let stock = PotionStock::read(restored.supplies);
                if stock.recipe_inputs()
                    && let Some(actual) = restored
                        .player
                        .filter(|actor| actor.uid == player.uid && actor.alive)
                    && let Some(town) = nearby_town(&game.client, actual.pos.xy(), 450.0)
                {
                    restock_town = Some(town);
                    restock_started = elapsed;
                    restock_reopened = true;
                    checkpoint_town = None;
                    supply_search = SupplySearch::default();
                    trace.add(json!({"type":"native_town_restock_selected","server_tick":restored.tick,
                        "reason":"native_respawn_with_ingredients","town":[town.x,town.y],"camp":xyz(actual.pos),
                        "owned_minor_potions":stock.potions,"stock_before":stock.evidence(),
                        "start_client_ticks":restock_started,"client_tick_limit":TOWN_RESTOCK_TICKS}))?;
                }
            }
            if checkpoint_town.is_some() {
                town_respawns += 1;
                town_best_progress = None;
            }
            stage = "overland_route";
            entered = false;
            last_heal = None;
            boss_moving_potion = BossMovingPotion::default();
            game.recent_threat = None;
            game.recent_projectile_hit = None;
            game.recent_melee_hit = None;
            escape_route = EscapeRoute::default();
            recent_dungeon_retreat = None;
            retreat_wait_reported = false;
            escape_roll = EscapeRoll::default();
            moving_potion = MovingPotion::default();
            precontact_route = PrecontactRoute::default();
            bypass_sneak = BypassSneak::default();
            coarse_route = overland::OverlandRoute::default();
            coarse_leg = None;
            town_scan_started = None;
            if let Some(position) = game.last_death_position.take() {
                hazards.retain(|hazard| hazard.distance_squared(position) >= 32.0_f32.powi(2));
                if hazards.len() == 64 {
                    hazards.remove(0);
                }
                hazards.push(position);
                trace.add(json!({"type":"native_learned_death_hazard","server_tick":game.authority()?.tick,
                    "position":[position.x,position.y],"own_death_hazards":hazards.len()}))?;
            }
            gamer.chaser = Chaser::default();
            gamer.waypoint = None;
            gamer.candidate_id = 1;
            glide = GlideDescent { observed_glide: opts.observed_ascent_glide(&goal), ..Default::default() };
            exploration = Exploration::new();
            cultist_descent = CultistDescent::default();
            tier_descent = CultistDescent::default();
            observed_center = ObservedCultistCenter::default();
            portal_route = None;
            next_portal_survey = 0;
            committed_entrance_tier = None;
            focused_mindflayer_husk = None;
            game.set_boss_teammate_husk_focus(None);
            mindflayer_beam_lane = None;
            next_arena_roll = 0;
            next_ground_shockwave_hop = 0;
            next_ranged_cover_report = 0;
            portals_used.clear();
            portal_attempts.clear();
            blocked_portals.clear();
            if let Some(module) = &mut module {
                module.clear()?;
                trace.add(json!({"type":"strategy_module_cleared","tag":TAG,
                    "server_tick":game.authority()?.tick,"reason":"native_respawn"}))?;
            }
            continue;
        }
        glide.update(game, trace)?;
        let exited = surface_exit.is_some();
        let sample = game.authority()?;
        let cultist_site = SiteKindMeta::Dungeon(DungeonKindMeta::Cultist);
        let client_site = game.client.current_site();
        let in_dungeon = client_site == cultist_site;
        let observed_surface = opts.observed_surface(&goal);
        let first_tier_minimum = observed_surface.map(|surface| surface.z - 118.0);
        if in_dungeon && !boss_defeated && sample.tick >= next_portal_survey {
            next_portal_survey = sample.tick + 120;
            let portals = synced_portals(&game.client);
            if let Some(route) = cultist_portal_route(&portals, cultist_center)
                && portal_route.is_none_or(|prior| prior.entrance.uid != route.entrance.uid
                    || prior.boss_gate.uid != route.boss_gate.uid)
            {
                portal_route = Some(route);
                exploration = Exploration::new();
                gamer.waypoint = None;
                gamer.chaser = Chaser::default();
                trace.add(json!({"type":"native_cultist_portal_route_selected","server_tick":sample.tick,
                    "entrance_uid":route.entrance.uid,"entrance":xyz(route.entrance.position),
                    "entrance_tier":route.entrance_tier(),"boss_gate_uid":route.boss_gate.uid,
                    "boss_gate":xyz(route.boss_gate.position),"boss_room":xyz(route.boss_gate.destination)}))?;
            }
        }
        if bow_preparation.is_none() && !observed_cultist_site
            && in_dungeon
            && sample.site == Some(cultist_site)
        {
            stage = "cultist_site_reached";
            observed_cultist_site = true;
            let actual = sample
                .player
                .ok_or("missing authoritative dungeon position")?;
            trace.add(
                json!({"type":"server_dungeon_site","server_tick":sample.tick,"uid":actual.uid,
                "position":xyz(actual.pos),"kind":"Cultist"}),
            )?;
            if returning_to_cultist {
                trace.add(json!({"type":"native_cultist_boundary_returned","server_tick":sample.tick,
                    "uid":actual.uid,"position":xyz(actual.pos),"grounded":actual.grounded}))?;
                returning_to_cultist = false;
            }
        }
        if sample.tick <= previous_host_tick || sample.player.is_none() {
            game.tick(comp::ControllerInputs::default())?;
            elapsed += 1;
            continue;
        }
        previous_host_tick = sample.tick;
        if let Some(camp) = &mut observed_camp
            && let Some(actual) = sample.player.filter(|actor| actor.uid == player.uid && actor.alive)
        {
            if let Some(join) = &mut camp.join {
                let distance = actual.pos.xy().distance(join.point);
                if join.best_distance - distance >= 12.0 {
                    join.best_distance = distance;
                    join.last_improvement_tick = sample.tick;
                }
                let reason = if distance <= 28.0 && actual.grounded {
                    Some("near_observed_route")
                } else if sample.tick.saturating_sub(join.last_improvement_tick) >= 6_000
                    || sample.tick.saturating_sub(join.started_tick) >= 18_000
                {
                    Some("no_native_join_progress")
                } else {
                    None
                };
                if let Some(reason) = reason {
                    trace.add(json!({"type":"native_observed_camp_route_join_ended","server_tick":sample.tick,
                        "point":[join.point.x,join.point.y],"route_index":join.route_index,
                        "position":xyz(actual.pos),"distance":distance,"reason":reason}))?;
                    camp.join = None;
                }
            }
            let distance = actual.pos.distance(camp.point);
            if camp.best_distance - distance >= 8.0 {
                camp.best_distance = distance;
                camp.improved_at = sample.tick;
            }
            let travel_goal = bow_preparation.as_ref().map_or(goal, |preparation| preparation.town);
            let reason = if sample.waypoint.is_some_and(|point| point.distance_squared(camp.point) <= 25.0) {
                Some("native_waypoint_reached")
            } else if requested_town.is_some() && actual.grounded
                && actual.pos.xy().distance(travel_goal) + 240.0 < camp.point.xy().distance(travel_goal)
            {
                Some("passed_observed_camp_on_native_route")
            } else if actual.grounded && player.grounded && distance <= 12.0 {
                let since = *camp.near_since.get_or_insert(sample.tick);
                (sample.tick.saturating_sub(since) >= 600)
                    .then_some("native_grounded_near_camp")
            } else if sample.tick.saturating_sub(camp.improved_at) >= 18_000 {
                Some("no_native_camp_progress")
            } else if sample.tick.saturating_sub(camp.started_at) >= 72_000 {
                Some("bounded_time")
            } else {
                None
            };
            if let Some(reason) = reason {
                trace.add(json!({"type":"native_observed_camp_approach_ended","server_tick":sample.tick,
                    "point":xyz(camp.point),"position":xyz(actual.pos),"distance":distance,"reason":reason}))?;
                observed_camp = if matches!(reason, "native_waypoint_reached" | "native_grounded_near_camp"
                    | "passed_observed_camp_on_native_route") {
                    if requested_town.is_some() {
                        ObservedCampApproach::toward_destination(opts, &game.client, actual.pos, travel_goal, sample.tick, trace)?
                    } else {
                        ObservedCampApproach::select(opts, &game.client, actual.pos, goal, sample.tick, trace)?
                    }
                } else {
                    None
                };
            }
        }
        if let Some(preparation) = &mut bow_preparation
            && let Some(actual) = sample.player.filter(|actual| actual.uid == player.uid && actual.alive)
            && let Some(reason) = preparation.update(actual, elapsed, sample, trace)?
        {
            let town = preparation.town;
            trace.add(json!({"type":"native_bow_preparation_ended","server_tick":sample.tick,
                "reason":reason,"town":[town.x,town.y],"position":xyz(actual.pos),
                "authoritative_bow_power":sample.bow.map(|bow|bow.power)}))?;
            if preparation.require_potion {
                observed_camp = ObservedCampApproach::toward_destination(
                    opts, &game.client, actual.pos, goal, sample.tick, trace,
                )?;
            }
            bow_preparation = None;
            glide.goal_progress = None;
            coarse_route = overland::OverlandRoute::default();
            coarse_leg = None;
            gamer.waypoint = None;
            gamer.chaser = Chaser::default();
            if let Some(module) = &mut module {
                module.clear()?;
                trace.add(json!({"type":"strategy_module_cleared","tag":TAG,
                    "server_tick":sample.tick,"reason":"native_bow_preparation_ended"}))?;
            }
        }
        let camp_destination = observed_camp.as_ref().map(|camp| {
            camp.join.as_ref().map_or(camp.point, |join| join.point.with_z(camp.point.z))
        });
        let bow_town = bow_preparation.as_ref().map(|preparation| preparation.town);
        if observed_cultist_site
            && !exited
            && !boss_defeated
            && portals_used.is_empty()
            && !in_dungeon
            && sample.site != Some(cultist_site)
            && player.grounded
            && let Some(actual) = sample
                .player
                .filter(|actual| actual.uid == player.uid && actual.alive && actual.grounded)
            && overland::chunk(player.pos.xy()) == overland::chunk(actual.pos.xy())
            && game.client.state().terrain().get_key_real(overland::chunk(actual.pos.xy()))
                .is_some_and(|chunk| chunk.meta().site() != Some(cultist_site))
        {
            let (since, _, count) = outside_cultist
                .filter(|(_, last, _)| sample.tick.saturating_sub(*last) <= 24)
                .unwrap_or((sample.tick, sample.tick, 0));
            let count = count.saturating_add(1);
            outside_cultist = Some((since, sample.tick, count));
            if count >= 3 && sample.tick.saturating_sub(since) >= 12 {
                entered = false;
                committed_entrance_tier = None;
                observed_cultist_site = false;
                stage = "overland_route";
                returning_to_cultist = true;
                outside_cultist = None;
                exploration = Exploration::new();
                cultist_descent.approach = None;
                cultist_descent.lowest = None;
                cultist_descent.survey_candidate = None;
                observed_center.stop(actual, sample.tick, "native_boundary_left", trace)?;
                coarse_route = overland::OverlandRoute::default();
                coarse_leg = None;
                gamer.waypoint = None;
                gamer.chaser = Chaser::default();
                gamer.candidate_id = 1;
                trace.add(json!({"type":"native_cultist_boundary_left","server_tick":sample.tick,
                    "uid":actual.uid,"position":xyz(actual.pos),"grounded_samples":count,
                    "client_site":format!("{client_site:?}"),"server_site":sample.site.map(|site|format!("{site:?}")),
                    "goal":[goal.x,goal.y]}))?;
                if let Some(module) = &mut module {
                    module.clear()?;
                    trace.add(json!({"type":"strategy_module_cleared","tag":TAG,"server_tick":sample.tick,
                        "reason":"cultist_boundary_left"}))?;
                }
            }
        } else {
            outside_cultist = None;
        }
        if committed_entrance_tier.is_none() && entered && portals_used.is_empty()
            && sample.site == Some(cultist_site)
            && let Some(tier) = portal_route.map(CultistPortalRoute::entrance_tier)
            && let Some(actual) = sample.player.filter(|actual| actual.uid == player.uid
                && grounded_at_entrance_tier(*actual, cultist_center, tier))
        {
            committed_entrance_tier = Some(tier);
            trace.add(json!({"type":"native_cultist_entrance_tier_committed","server_tick":sample.tick,
                "uid":actual.uid,"position":xyz(actual.pos),"entrance_tier":tier}))?;
        }
        let entrance_tier_locked = committed_entrance_tier.is_some();
        let lower_cultist = entrance_tier_locked || !exited
            && in_dungeon
            && sample.site == Some(cultist_site)
            && observed_surface.is_some_and(|surface| {
                sample.player.is_some_and(|actual| {
                    actual.uid == player.uid
                        && actual.alive
                        && actual.pos.distance_squared(player.pos) <= 1.0
                        && actual.pos.xy().distance_squared(cultist_center) <= 85.0_f32.powi(2)
                        && surface.z - actual.pos.z >= 32.0
                })
            });
        let same_floor = entrance_tier_locked || lower_cultist
            && observed_surface.is_some_and(|surface| surface.z - player.pos.z >= 70.0);
        if let Some(tier) = committed_entrance_tier
            && sample.tick >= next_ground_shockwave_hop
            && in_dungeon && sample.site == Some(cultist_site)
            && glide.pending.is_none() && player.grounded && !player.attacking
            && let Some(actual) = sample.player.filter(|actual| {
                actual.uid == player.uid && actual.alive && actual.grounded
                    && (actual.pos.z - tier).abs() <= 8.0
                    && actual.pos.distance_squared(player.pos) <= 1.0
            })
            && let Some(wave) = observed_ground_shockwave(&game.client, player)
        {
            if player.vel.xy().magnitude_squared().max(actual.vel.xy().magnitude_squared())
                > 0.8_f32.powi(2)
            {
                game.tick(comp::ControllerInputs::default())?;
                elapsed += 1;
                continue;
            }
            if wave.arrival <= 0.25 && grounded_hop_clearance(&game.client, player)
                && grounded_hop_clearance(&game.client, actual)
            {
                let direction = (player.pos.xy() - wave.origin.xy()).normalized();
                let action_id = gamer.next_action;
                let command = gamer::Command {
                    size: size_of::<gamer::Command>() as u32,
                    kind: 1,
                    direction: xyz(direction.with_z(0.0)),
                    argument: 1,
                    ..Default::default()
                };
                core.frame(sample.tick, sample.simulation_ns)?;
                let mut view = observed(goal, player);
                view.home = xyz(home);
                core.observe(&mut view, sample.tick, sample.simulation_ns)?;
                elapsed += move_action(game, core, command, action_id, view.sequence, sample,
                    (opts.ticks - elapsed).min(2), 0.0, None, &mut glide, None, None,
                    &mut escape_roll, &mut moving_potion, trace)?;
                let after = game.authority()?;
                trace.add(json!({"type":"native_ground_shockwave_hop","server_tick":after.tick,
                    "request_tick":sample.tick,"uid":player.uid,"attacker_uid":wave.owner,
                    "action_id":action_id,"wave_origin":xyz(wave.origin),"arrival_seconds":wave.arrival,
                    "airborne_observed":after.player.is_some_and(|actor| actor.uid == player.uid
                        && actor.alive && (!actor.grounded || actor.vel.z > 1.0))}))?;
                next_ground_shockwave_hop = after.tick + 30;
                gamer.next_action += 1;
                receipts += 1;
                previous_host_tick = after.tick;
                continue;
            }
        }
        if let Some(tier) = committed_entrance_tier
            && in_dungeon && sample.site == Some(cultist_site)
            && glide.pending.is_none() && player.grounded && !player.attacking
            && let Some(actual) = sample.player.filter(|actual| {
                actual.uid == player.uid && actual.alive && actual.grounded
                    && (actual.pos.z - tier).abs() <= 8.0
                    && actual.pos.distance_squared(player.pos) <= 1.0
            })
            && let Some((cue, point)) = observed_ranged_cover(&game.client, player, actual)
        {
            if sample.tick >= next_ranged_cover_report {
                trace.add(json!({"type":"native_entrance_ranged_cue","server_tick":sample.tick,
                    "uid":player.uid,"shooter_uid":cue.shooter,"native_state":cue.state,
                    "buildup_remaining_seconds":cue.buildup_remaining,"muzzle":xyz(cue.muzzle),
                    "position":xyz(actual.pos),"covered_step":point.map(xyz)}))?;
                next_ranged_cover_report = sample.tick + 30;
            }
            if let Some(point) = point
                && let Some(direction) = (point.xy() - player.pos.xy()).try_normalized()
            {
                let stable = |actor: Actor| {
                    actor.vel.xy().magnitude_squared() <= 16.0 && actor.vel.xy().dot(direction) >= -1.0
                };
                if !stable(player) || !stable(actual) {
                    game.tick(comp::ControllerInputs::default())?;
                    elapsed += 1;
                    continue;
                }
                let action_id = gamer.next_action;
                let command = gamer::Command {
                    size: size_of::<gamer::Command>() as u32,
                    kind: 1,
                    direction: xyz(direction.with_z(0.0)),
                    ..Default::default()
                };
                core.frame(sample.tick, sample.simulation_ns)?;
                let mut view = observed(goal, player);
                view.home = xyz(home);
                core.observe(&mut view, sample.tick, sample.simulation_ns)?;
                elapsed += move_action(game, core, command, action_id, view.sequence, sample,
                    (opts.ticks - elapsed).min(3), 0.48, None, &mut glide, None, None,
                    &mut escape_roll, &mut moving_potion, trace)?;
                let after = game.authority()?;
                trace.add(json!({"type":"native_entrance_ranged_cover_step","server_tick":after.tick,
                    "request_tick":sample.tick,"uid":player.uid,"shooter_uid":cue.shooter,
                    "native_state":cue.state,"action_id":action_id,"point":xyz(point),
                    "position":after.player.map(|actor|xyz(actor.pos))}))?;
                gamer.next_action += 1;
                receipts += 1;
                previous_host_tick = after.tick;
                continue;
            }
        }
        if observed_cultist_site
            && !entered
            && in_dungeon
            && sample.site == Some(cultist_site)
            && (lower_cultist || (escape_route.disengaging.is_none() && game.recent_threat.as_ref()
                .is_none_or(|threat| sample.tick.saturating_sub(threat.tick) > 120)))
            && let Some(actual) = sample
                .player
                .filter(|actual| actual.uid == player.uid && actual.alive)
        {
            let pad = cultist_approach.target.as_ref()
                .filter(|target| cultist_approach.historical_vantage != Some(target.point))
                .map(|target| target.point);
            let reason = if lower_cultist && player.grounded && actual.grounded {
                Some("grounded_below_observed_surface")
            } else if player.grounded && actual.grounded
                && observed_surface.is_some_and(|surface| {
                    actual.pos.distance_squared(surface) <= 16.0_f32.powi(2)
                        && BodyClearance::own(&game.client).is_some_and(|body| {
                            resolve_observed_center(&game.client.state().terrain(), surface, body).is_some()
                        })
                })
            {
                Some("near_observed_surface_foothold")
            } else if actual.grounded && pad.is_some_and(|point| {
                actual.pos.distance_squared(point) <= 24.0_f32.powi(2)
                    && game.client.state().terrain().contains_key_real(overland::chunk(point.xy()))
            }) {
                Some("near_loaded_surface_foothold")
            } else if visible_portal(&game.client, player, &portals_used, portal_route, boss_defeated).is_some() {
                Some("native_portal_visible")
            } else if nearby_mindflayer(
                game.client.state().ecs(),
                player.pos,
                CombatReason::Mindflayer.range(),
            )
            .and_then(|boss| bow_target_by_uid(&game.client, player, boss.uid, CombatReason::Mindflayer.range()))
            .is_some()
            {
                Some("native_mindflayer_visible")
            } else if cultist_approach.finished
                && cultist_approach.rearm_gain(actual.pos.xy().distance(goal), actual.pos).is_none()
                && observed_surface.is_none_or(|surface| {
                    actual.pos.distance_squared(surface) <= 64.0_f32.powi(2)
                })
            {
                Some("bounded_surface_approach_finished")
            } else {
                None
            };
            if let Some(reason) = reason {
                entered = true;
                trace.add(json!({"type":"native_cultist_local_handoff","server_tick":sample.tick,
                    "reason":reason,"position":xyz(actual.pos),"surface_foothold":pad.map(xyz)}))?;
                cultist_approach.finish(&mut game.client, sample.tick, "native_dungeon_handoff", trace)?;
                cultist_approach.verified_surface_altitude = None;
                if let Some(module) = &mut module {
                    module.clear()?;
                    trace.add(json!({"type":"strategy_module_cleared","tag":TAG,"server_tick":sample.tick,
                        "reason":"cultist_local_handoff"}))?;
                }
            }
        }
        if observed_cultist_site && !exited && !boss_defeated && portals_used.is_empty()
            && !lower_cultist
            && in_dungeon && sample.site == Some(cultist_site) && player.grounded
            && !observed_center.target.as_ref().is_some_and(|target| target.viewpoint)
            && let Some(actual) = sample.player.filter(|actual| {
                actual.uid == player.uid && actual.alive && actual.grounded
                    && actual.pos.distance_squared(player.pos) <= 1.0
            })
        {
            cultist_descent.survey(&game.client, actual, cultist_center, sample.tick,
                first_tier_minimum.unwrap_or(f32::NEG_INFINITY)..=f32::INFINITY, trace)?;
        }
        let surface_range = if observed_surface.is_some() { 1_600.0_f32 } else { 768.0_f32 };
        let verified_elevation = cultist_approach.verified_surface_altitude
            .or(observed_surface.map(|point| point.z)).filter(|altitude| {
            !entered && sample.player.is_some_and(|actual| {
                actual.uid == player.uid && actual.alive
                    && actual.pos.xy().distance_squared(goal) <= surface_range.powi(2)
                    && actual.pos.z + 24.0 < *altitude
            })
        });
        let preferred_elevation = |destination| {
            if destination == goal {
                verified_elevation
            } else {
                camp_destination.filter(|point| point.xy() == destination && player.pos.z + 16.0 < point.z)
                    .map(|point| point.z)
            }
        };
        if let Some((from, landed)) = glide.passive_landing.take()
            && !entered && !exited
            && camp_destination.map(|point| point.z).or(verified_elevation)
                .is_some_and(|altitude| landed.z + 48.0 < altitude)
            && game.recent_threat.is_none_or(|threat| sample.tick.saturating_sub(threat.tick) > 120)
            && let Some(leg) = coarse_leg.filter(|leg| leg.distance_squared(from.xy()) <= 64.0_f32.powi(2))
            && overland::chunk(leg) != overland::chunk(landed.xy())
        {
            let cell = overland::chunk(leg);
            coarse_route.avoid_cell(cell, sample.tick);
            coarse_leg = None;
            gamer.reroute();
            trace.add(json!({"type":"native_overland_passive_drop_avoided","server_tick":sample.tick,
                "cell":[cell.x,cell.y],"position_before":xyz(from),"landed":xyz(landed),"drop":from.z-landed.z}))?;
            if let Some(module) = &mut module {
                module.clear()?;
                trace.add(json!({"type":"strategy_module_cleared","tag":TAG,
                    "server_tick":sample.tick,"reason":"native_passive_drop_avoided"}))?;
            }
        }
        if let Some(actual) = sample
            .player
            .filter(|actual| actual.uid == player.uid && actual.alive)
        {
            let distance = actual.pos.xy().distance(goal);
            if flank_progress.is_none_or(|(best, _)| best - distance >= 24.0) {
                flank_progress = Some((distance, sample.tick));
            }
            if let Some(flank) = goal_flank {
                let age = sample.tick.saturating_sub(flank.started_tick);
                let reason = if observed_cultist_site {
                    Some("native_dungeon_entered")
                } else if verified_elevation.is_some() {
                    Some("verified_cultist_elevation_priority")
                } else if cultist_approach.precedes_flank(distance, actual.pos) {
                    Some(if cultist_approach.finished {
                        "verified_cultist_elevation_priority"
                    } else {
                        "cultist_surface_approach_priority"
                    })
                } else if actual.grounded && actual.pos.xy().distance(flank.point) <= 32.0 {
                    Some("arrived")
                } else if flank.best_goal_distance - distance >= 24.0 {
                    Some("new_goal_progress")
                } else if age >= 21_600 {
                    Some("bounded_time")
                } else {
                    None
                };
                if let Some(reason) = reason {
                    trace.add(json!({"type":"native_goal_flank_ended","server_tick":sample.tick,
                        "reason":reason,"point":[flank.point.x,flank.point.y],"position":xyz(actual.pos),
                        "goal_distance":distance,"elapsed_server_ticks":age,
                        "verified_surface_altitude":cultist_approach.verified_surface_altitude}))?;
                    goal_flank = None;
                }
            }
        }
        if let Some(candidate) = &mut rejoin
            && let Some(actual) = sample
                .player
                .filter(|actual| actual.uid == player.uid && actual.alive)
        {
            let distance = actual.pos.xy().distance(candidate.point);
            if candidate.best_distance - distance >= 24.0 {
                candidate.best_distance = distance;
                candidate.last_improvement_tick = sample.tick;
            }
            let quiet = sample.tick.saturating_sub(candidate.last_improvement_tick);
            let age = sample.tick.saturating_sub(candidate.started_tick);
            let reached = if distance <= 30.0 {
                Some("near_observed_point")
            } else if actual.pos.xy().distance(goal) <= candidate.point.distance(goal) {
                Some("goal_distance_passed")
            } else {
                None
            };
            let reason = if observed_cultist_site {
                Some("native_dungeon_entered")
            } else if age >= ObservedRejoin::MAX_AGE {
                Some("bounded_time")
            } else if quiet >= ObservedRejoin::MAX_QUIET {
                Some("no_authoritative_progress")
            } else if let Some(reached) = reached {
                let next_index = candidate.route_index + 1;
                let observed = opts.observed_chunks(&goal);
                if candidate.leg < ObservedRejoin::MAX_LEGS
                    && let Some((index, point)) = overland::observed_rejoin(
                        actual.pos.xy(),
                        goal,
                        &observed[next_index..],
                        &hazards,
                    )
                {
                    let previous = candidate.point;
                    candidate.point = point;
                    candidate.route_index = next_index + index;
                    candidate.leg += 1;
                    candidate.best_distance = actual.pos.xy().distance(point);
                    candidate.last_improvement_tick = sample.tick;
                    trace.add(json!({"type":"native_observed_rejoin_advanced","server_tick":sample.tick,
                        "reason":reached,"leg":candidate.leg,"previous_point":[previous.x,previous.y],
                        "point":[point.x,point.y],"position":xyz(actual.pos),
                        "elapsed_server_ticks":age,"route_index":candidate.route_index}))?;
                    None
                } else {
                    Some(reached)
                }
            } else {
                None
            };
            if let Some(reason) = reason {
                trace.add(json!({"type":"native_observed_rejoin_ended","server_tick":sample.tick,
                    "reason":reason,"point":[candidate.point.x,candidate.point.y],"position":xyz(actual.pos),
                    "leg":candidate.leg,"elapsed_server_ticks":age,
                    "approach_distance":distance,"ticks_without_meaningful_progress":quiet}))?;
                rejoin = None;
            }
        }
        if let Some(town) = restock_town {
            let owned = sample.supplies[minor_potion_index()];
            let time = elapsed.saturating_sub(restock_started);
            if owned > 0 || time >= TOWN_RESTOCK_TICKS || observed_cultist_site {
                trace.add(json!({"type":"native_town_restock_ended","server_tick":sample.tick,
                    "town":[town.x,town.y],"elapsed_client_ticks":time,"owned_minor_potions":owned,
                    "reason":if owned > 0 { "native_potion_obtained" } else if observed_cultist_site { "dungeon_reached" } else { "bounded_time" }}))?;
                restock_town = None;
                cauldron_approach = None;
                supply_search = SupplySearch::default();
            }
        }
        if let Some(town) = checkpoint_town
            && let Some(own) = sample
                .player
                .filter(|actual| actual.uid == player.uid && actual.alive)
        {
            let distance = own.pos.xy().distance(town);
            if town_best_progress.is_none_or(|(best, _)| best - distance >= 24.0) {
                town_best_progress = Some((distance, sample.tick));
            }
            let quiet = town_best_progress.map_or(0, |(_, tick)| sample.tick.saturating_sub(tick));
            if distance > 46.0
                && let Some(saved) = sample.waypoint
                && (quiet >= 2700 || town_respawns >= 2)
            {
                let reason = if town_respawns >= 2 {
                    "native_respawns"
                } else {
                    "no_authoritative_progress"
                };
                trace.add(json!({"type":"native_checkpoint_town_detour_ended","server_tick":sample.tick,
                    "reason":reason,"town":[town.x,town.y],"saved_waypoint":xyz(saved),
                    "authoritative_position":xyz(own.pos),"town_distance":distance,
                    "native_respawns_on_detour":town_respawns,"ticks_without_meaningful_progress":quiet}))?;
                checkpoint_town = None;
                town_scan_started = None;
            }
        }
        let dungeon_sneak = !exited && !boss_defeated && portals_used.is_empty()
            && (player.grounded || bypass_sneak.engaged()) && !player.attacking
            && glide.pending.is_none()
            && player.pos.xy().distance_squared(goal)
                <= if bypass_sneak.engaged() { 230.0_f32.powi(2) } else { 200.0_f32.powi(2) }
            && (lower_cultist || observed_surface.is_some_and(|surface| player.pos.z + 48.0 >= surface.z))
            && sample.bow.is_some_and(|bow| bow.power <= CULTIST_STARTER_BOW_POWER)
            && sample.player.is_some_and(|actual| {
                actual.uid == player.uid && actual.alive && !actual.attacking
                    && actual.pos.distance_squared(player.pos) <= 1.0
            })
            && game.recent_threat.is_none_or(|threat| sample.tick.saturating_sub(threat.tick) > 120)
            && visible_navigation_enemies(&game.client, player, Some(13.0)).into_iter().all(|(enemy, _)| {
                !enemy.attacking && enemy.pos.distance_squared(player.pos) >= 8.0_f32.powi(2)
            })
            && nearby_mindflayer(game.client.state().ecs(), player.pos, CombatReason::Mindflayer.range())
                .and_then(|boss| bow_target_by_uid(&game.client, player, boss.uid, CombatReason::Mindflayer.range()))
                .is_none();
        let stay_sneaking = bypass_sneak.engaged()
            && (!entered || exited)
            && escape_route.disengaging.is_none()
            && precontact_route
                .waypoint
                .is_some_and(|(point, expires, enemy)| {
                    sample.tick < expires
                        && player.pos.distance_squared(point) > 6.25
                        && safe_sneak_bypass(game, player, sample, enemy)
                });
        if bypass_sneak.update(game, stay_sneaking || dungeon_sneak, sample.tick, trace)? {
            game.tick(comp::ControllerInputs::default())?;
            elapsed += 1;
            continue;
        }
        if visible_hostile_costs.expire(sample.tick) {
            coarse_route = overland::OverlandRoute::default();
            coarse_leg = None;
        }
        if (!entered || exited)
            && visible_hostile_costs.observe_own_hit(game, player, sample.tick, trace)?
        {
            coarse_route = overland::OverlandRoute::default();
            coarse_leg = None;
        }
        if let Some(exit) = &mut surface_exit
            && let Some(actual) = sample
                .player
                .filter(|actual| actual.uid == player.uid && actual.alive)
        {
            if exit.grounded_inside(sample.tick, actual, return_radius) {
                stage = "returned_alive";
                trace.add(
                    json!({"type":"server_return","server_tick":sample.tick,"uid":actual.uid,
                    "position":xyz(actual.pos),"health":actual.health,"alive":true,"grounded":true,
                    "stable_ground_ticks":exit.grounded_samples}),
                )?;
                break;
            }
            if actual.pos.xy().distance_squared(exit.to.xy()) <= (return_radius * 0.84).powi(2)
                && (!actual.grounded || actual.pos.z >= exit.from.z + 80.0)
            {
                game.tick(comp::ControllerInputs::default())?;
                elapsed += 1;
                continue;
            }
        }
        let retaliation = if (!entered || exited) && glide.pending.is_none() {
            recent_attacker(
                game,
                player,
                sample,
                &defensive_bursts,
                escape_route.disengaging,
                gamer.next_action,
            )
            .or_else(|| {
                let uid = precontact_route.blocked_enemy?;
                if !observed_cultist_site || entered || exited || boss_defeated
                    || player.pos.xy().distance_squared(goal) > 140.0_f32.powi(2)
                    || escape_route.disengaging.is_some_and(|enemy| enemy != uid)
                {
                    return None;
                }
                crossbow_clearance(game, player, sample, uid, &defensive_bursts, gamer.next_action)
            })
        } else {
            None
        };
        let cultist_evasion = entered && !exited && in_dungeon
                && sample.site == Some(cultist_site)
                && !boss_defeated && portals_used.is_empty()
                && glide.pending.is_none()
                && player.grounded
                && sample.player.is_some_and(|actual| {
                    actual.uid == player.uid && actual.alive && actual.grounded
                        && actual.pos.distance_squared(player.pos) <= 1.0
                })
                && sample.bow.is_some_and(|bow| bow.power <= CULTIST_STARTER_BOW_POWER)
                && nearby_mindflayer(game.client.state().ecs(), player.pos, CombatReason::Mindflayer.range())
                    .and_then(|boss| bow_target_by_uid(&game.client, player, boss.uid, CombatReason::Mindflayer.range()))
                    .is_none();
        let cultist_hit = cultist_evasion.then(|| {
            [game.recent_projectile_hit.filter(|threat| threat.amount <= -15.0),
                game.recent_melee_hit.filter(|threat| threat.amount <= -18.0)]
                .into_iter().flatten()
                .filter(|threat| sample.tick.saturating_sub(threat.tick) <= 120
                    && visible_navigation_actor(&game.client, player, threat.attacker, Some(24.0)).is_some())
                .max_by_key(|threat| threat.tick)
        }).flatten();
        let approaching_cultist = if cultist_evasion && cultist_hit.is_none() {
            visible_navigation_enemies(&game.client, player, Some(23.0)).into_iter()
                .filter_map(|(enemy, _)| {
                    let direction = player.pos.xy() - enemy.pos.xy();
                    let squared = enemy.pos.distance_squared(player.pos);
                    (enemy.attacking || squared <= 9.0_f32.powi(2)
                        || (escape_route.disengaging == Some(enemy.uid) && squared <= 18.0_f32.powi(2))
                        || direction.try_normalized().is_some_and(|toward| enemy.vel.xy().dot(toward) >= 1.5))
                        .then_some((squared, enemy.uid))
                })
                .min_by(|(left, _), (right, _)| left.total_cmp(right))
                .map(|(_, uid)| uid)
        } else {
            None
        };
        let cultist_withdrawal = cultist_hit.is_some() || approaching_cultist.is_some();
        let preserve_escape_elevation = bow_preparation.is_some() || (!exited && !boss_defeated
            && player.pos.xy().distance_squared(cultist_center) <= 280.0_f32.powi(2)
            && observed_surface.is_some());
        let mut escape =
            if (!entered || exited || cultist_withdrawal) && retaliation.is_none() && glide.directed_landing.is_none() {
                escape_route.choose(game, player, sample, cultist_hit, approaching_cultist, preserve_escape_elevation, trace)?
            } else {
                None
            };
        if cultist_withdrawal
            && let Some((point, enemy)) = escape.zip(escape_route.disengaging)
            && let Some(direction) = (point.xy() - player.pos.xy()).try_normalized()
        {
            recent_dungeon_retreat = Some((direction, enemy, sample.tick + 75));
            retreat_wait_reported = false;
        }
        if entered && in_dungeon && !exited && !player.grounded && glide.pending.is_none()
            && recent_dungeon_retreat.is_some_and(|(_, _, until)| sample.tick < until)
        {
            game.tick(comp::ControllerInputs::default())?;
            elapsed += 1;
            continue;
        }
        let mut retreat_continuation = None;
        let mut covered_retreat = false;
        if cultist_evasion && escape.is_none()
            && let Some((heading, enemy, _)) = recent_dungeon_retreat.filter(|(_, _, until)| sample.tick < *until)
        {
            let enemies = visible_navigation_enemies(&game.client, player, Some(18.0));
            let lateral = Vec2::new(-heading.y, heading.x);
            retreat_continuation = [heading, heading * 0.5 + lateral * 0.866_025_4, heading * 0.5 - lateral * 0.866_025_4]
                .into_iter()
                .map(|direction| (player.pos.xy() + direction * 3.7).with_z(player.pos.z.floor()))
                .find(|point| {
                    supported_flat_withdrawal(&game.client, player.pos, *point)
                        && lane_clears_other_enemies(player.pos, *point, enemy, &enemies)
                        && enemies.iter().find(|(actor, _)| actor.uid == enemy)
                            .is_none_or(|(actor, _)| point.distance_squared(actor.pos) > player.pos.distance_squared(actor.pos))
                });
            if retreat_continuation.is_none() {
                retreat_continuation = covered_crossbow_withdrawal(game, player, sample, enemy, heading);
                covered_retreat = retreat_continuation.is_some();
            }
            if let Some(point) = retreat_continuation {
                escape = Some(point);
                escape_route.disengaging = Some(enemy);
            } else {
                if !retreat_wait_reported {
                    trace.add(json!({"type":"native_cultist_retreat_waiting","server_tick":sample.tick,
                        "position":xyz(player.pos),"attacker_uid":enemy}))?;
                    retreat_wait_reported = true;
                }
                game.tick(comp::ControllerInputs::default())?;
                elapsed += 1;
                continue;
            }
        }
        if let Some(enemy) = escape_route.disengaging
            && visible_hostile_costs.observe(game, player, enemy, sample.tick, trace)?
        {
            coarse_route = overland::OverlandRoute::default();
            coarse_leg = None;
            gamer.waypoint = None;
            gamer.chaser = Chaser::default();
            if escape.is_none() && !entrance_tier_locked {
                let destination = surface_exit.as_ref().map_or_else(
                    || {
                        camp_destination.map(|point| point.xy()).or(bow_town).or(restock_town)
                            .or(checkpoint_town)
                            .or_else(|| rejoin.as_ref().map(|candidate| candidate.point))
                            .or_else(|| goal_flank.map(|candidate| candidate.point))
                            .unwrap_or(goal)
                    },
                    |exit| exit.to.xy(),
                );
                observed_overland_leg(
                    &game.client,
                    opts,
                    &mut coarse_route,
                    player,
                    destination,
                    sample.tick,
                    &hazards,
                    &visible_hostile_costs,
                    preferred_elevation(destination),
                    trace,
                )?;
            }
        }
        if (!entered || exited) && escape.is_none() && escape_route.disengaging.is_some() {
            if let Some(actual) = sample.player.filter(|actual| actual.uid == player.uid) {
                observed_center.stop(actual, sample.tick, "native_escape_priority", trace)?;
            }
            game.tick(comp::ControllerInputs::default())?;
            elapsed += 1;
            continue;
        }
        let checkpoint = sample.waypoint.or(last_confirmed_waypoint);
        let checkpoint_goal = bow_town.filter(|town| {
            checkpoint.is_some_and(|saved| {
                saved.xy().distance(*town) - player.pos.xy().distance(*town) >= 300.0
            })
        }).unwrap_or(goal);
        let checkpoint_progress = CheckpointProgress { waypoint: checkpoint, goal: checkpoint_goal };
        let campfire = if !entered
            && !bypass_sneak.engaged()
            && glide.directed_landing.is_none()
            && escape.is_none()
            && retaliation.is_none()
            && checked_fires.len() < 64
            && player.pos.xy().distance_squared(last_checkpoint.xy()) > 96.0_f32.powi(2)
        {
            visible_campfire(&game.client, player, &checked_fires, 80.0, |position| {
                checkpoint_progress.allows(position, common::consts::MAX_WAYPOINT_RANGE)
            })
        } else {
            None
        };
        if let Some((fire, position)) = campfire
            && player.grounded
            && player.pos.distance_squared(position) <= (common::consts::MAX_WAYPOINT_RANGE - 0.35).powi(2)
            && sample.player.is_some_and(|actual| {
                actual.uid == player.uid && actual.alive && actual.grounded
                    && actual.pos.distance_squared(position) < common::consts::MAX_CAMPFIRE_RANGE.powi(2)
            })
            && checkpoint_progress.allows(player.pos, 0.0)
            && healing_threat(&game.client, player).is_none()
        {
            checked_fires.insert(fire);
            let wait = if player.health < 75.0 { 900 } else { 35 };
            let (used, checkpoint) = set_checkpoint(
                game,
                player,
                fire,
                position,
                checkpoint_progress,
                (opts.ticks - elapsed).min(wait),
                trace,
            )?;
            elapsed += used;
            if let Some(checkpoint) = checkpoint {
                last_checkpoint = checkpoint;
                last_confirmed_waypoint = Some(checkpoint);
                if checkpoint_town
                    .is_some_and(|town| checkpoint.xy().distance_squared(town) <= 64.0_f32.powi(2))
                {
                    checkpoint_town = None;
                }
            }
            continue;
        }
        let mut town_scout = if let Some(preparation) = &mut bow_preparation
            && let Some(actual) = sample.player.filter(|actor| actor.uid == player.uid && actor.alive)
        {
            preparation.scout(&game.client, actual, elapsed, sample, &attempted_trades, trace)?
        } else {
            None
        };
        if !entered
            && let Some(town) = checkpoint_town
            && player.pos.xy().distance_squared(town) <= 46.0_f32.powi(2)
        {
            let began = *town_scan_started.get_or_insert(sample.tick);
            let search_ticks = sample.tick.saturating_sub(began);
            if search_ticks >= 600 {
                checkpoint_town = None;
                trace.add(
                    json!({"type":"native_checkpoint_town_scan_ended","server_tick":sample.tick,
                    "position":[town.x,town.y],"elapsed_server_ticks":search_ticks}),
                )?;
            } else {
                let offsets = [
                    Vec2::zero(),
                    Vec2::new(13.0, 0.0),
                    Vec2::new(0.0, 13.0),
                    Vec2::new(-13.0, 0.0),
                    Vec2::new(0.0, -13.0),
                ];
                let index = (search_ticks / 120) as usize;
                town_scout = foothold(&game.client, player.pos.z, town + offsets[index]);
            }
        }
        let stock = supply_counts(game.client.state().ecs(), game.client.entity());
        let potion_stock = PotionStock::read(stock);
        let remaining_restock_ticks = TOWN_RESTOCK_TICKS
            .saturating_sub(elapsed.saturating_sub(restock_started))
            .min(opts.ticks - elapsed);
        if potion_stock.recipe_inputs()
            && sample.tick >= next_craft_probe
            && player.grounded
            && escape.is_none()
            && retaliation.is_none()
            && !bypass_sneak.engaged()
            && moving_potion.pending.is_none()
        {
            next_craft_probe = sample.tick + 30;
            if healing_threat(&game.client, player).is_none()
                && let Some(station) =
                    nearby_cauldron(&game.client, player, common::consts::MAX_PICKUP_RANGE)
            {
                let ticks = (opts.ticks - elapsed).min(36);
                let ticks = if restock_town.is_some() {
                    ticks.min(remaining_restock_ticks)
                } else {
                    ticks
                };
                let used = craft_minor_potion(game, player, station, ticks, trace)?;
                next_craft_probe = sample.tick + 180;
                if used > 0 {
                    elapsed += used;
                    continue;
                }
            }
        }
        if ((restock_town.is_some() && remaining_restock_ticks > 0)
            || bow_preparation.as_ref().is_some_and(|preparation| preparation.require_potion))
            && potion_stock.recipe_inputs()
            && escape.is_none()
            && retaliation.is_none()
            && !bypass_sneak.engaged()
            && healing_threat(&game.client, player).is_none()
        {
            if cauldron_approach
                .is_some_and(|(station, _)| !visible_cauldron(&game.client, player, station))
            {
                cauldron_approach = None;
            }
            if cauldron_approach.is_none() && sample.tick >= next_cauldron_scan {
                next_cauldron_scan = sample.tick + 45;
                if let Some(station) = nearby_cauldron(&game.client, player, 18.0)
                    && !attempted_cauldron_approaches.contains(&station)
                    && let Some(foot) = cauldron_foothold(&game.client, player, station)
                {
                    cauldron_approach = Some((station, foot));
                    trace.add(json!({"type":"native_cauldron_approach_selected","server_tick":sample.tick,
                        "uid":player.uid,"station":[station.x,station.y,station.z],"foothold":xyz(foot),
                        "stock_before":potion_stock.evidence()}))?;
                }
            }
        } else {
            cauldron_approach = None;
        }
        let reserve_apples =
            potion_stock.preparing() && potion_stock.apples <= 4 && player.health > 35.0;
        let boss_room = !boss_defeated && !exited && in_dungeon && sample.site == Some(cultist_site);
        let healing_boss = sample.mindflayer.filter(|boss| boss.alive && boss_room);
        if healing_boss.is_some() {
            boss_moving_potion.last_boss_tick = Some(sample.tick);
        }
        let reserve_large_potions = boss_room && boss_moving_potion.last_boss_tick
            .is_some_and(|tick| sample.tick.saturating_sub(tick) <= 180);
        if !boss_defeated && !exited && glide.pending.is_none() && moving_potion.pending.is_none()
            && let Some(step) = boss_moving_potion.step(game, sample, player, healing_boss, gamer.next_action, trace)?
        {
            let direction = step.direction;
            if direction == Vec2::zero() {
                game.tick(comp::ControllerInputs::default())?;
                elapsed += 1;
                continue;
            }
            let command = gamer::Command {
                size: size_of::<gamer::Command>() as u32,
                kind: 1,
                direction: xyz(direction.with_z(0.0)),
                ..Default::default()
            };
            core.frame(sample.tick, sample.simulation_ns)?;
            let mut view = observed(goal, player);
            view.home = xyz(home);
            core.observe(&mut view, sample.tick, sample.simulation_ns)?;
            elapsed += move_action(game, core, command, gamer.next_action, view.sequence, sample,
                (opts.ticks - elapsed).min(step.ticks), 0.95, None, &mut glide, None, None,
                &mut escape_roll, &mut moving_potion, trace)?;
            gamer.next_action += 1;
            receipts += 1;
            previous_host_tick = game.authority()?.tick;
            continue;
        }
        if escape.is_none()
            && retaliation.is_none()
            && !bypass_sneak.engaged()
            && moving_potion.pending.is_none()
            && boss_moving_potion.pending.is_none()
            && player.grounded
            && last_heal.is_none_or(|tick| sample.tick >= tick + 180)
            && let Some((slot, item)) = healing_item(&game.client, player.health, reserve_apples, reserve_large_potions)
            && healing_threat(&game.client, player).is_none()
        {
            last_heal = Some(sample.tick);
            let native_duration = if item.starts_with("common.items.consumable.potion") {
                48
            } else {
                180
            };
            elapsed += use_healing_item(
                game,
                player,
                slot,
                &item,
                (opts.ticks - elapsed).min(native_duration),
                trace,
            )?;
            continue;
        }
        let carried_healing = SUPPLIES
            .iter()
            .zip(stock)
            .filter(|((kind, _), _)| is_healing_supply(*kind))
            .map(|(_, amount)| amount)
            .sum::<u32>();
        let wanted = WantedSupplies {
            potion: restock_town.is_some() || carried_healing < 3,
            apples: potion_stock.preparing() && potion_stock.apples < 4,
            healing: carried_healing < 3,
            materials: bow_town.is_none() && restock_town.is_none() && supplies < 4,
        };
        if !entered
            && escape.is_none()
            && retaliation.is_none()
            && !bypass_sneak.engaged()
            && (wanted.potion || wanted.apples || wanted.healing || wanted.materials)
            && attempts.len() < 128
            && let Some((position, item)) =
                nearby_supply(&game.client, player, &attempts, 4, wanted)
        {
            attempts.insert((position.x, position.y, position.z));
            let (used, acquired) = collect_supply(
                game,
                player,
                position,
                item,
                (opts.ticks - elapsed).min(40),
                trace,
            )?;
            supplies += usize::from(acquired);
            if acquired
                || supply_search
                    .target
                    .is_some_and(|(target, _, _)| target == position)
            {
                supply_search.target = None;
            }
            elapsed += used;
            continue;
        }
        let in_preparation_town = bow_preparation.as_ref().is_some_and(|preparation| {
            preparation.arrived_at.is_some()
        });
        let merchant_budget = if restock_town.is_some() {
            remaining_restock_ticks
        } else if in_preparation_town && bow_preparation.as_ref().is_some_and(|preparation| preparation.require_potion) {
            (opts.ticks - elapsed).min(240)
        } else {
            0
        };
        if !entered
            && merchant_budget >= 24
            && sample.supplies[minor_potion_index()] == 0
            && escape.is_none()
            && retaliation.is_none()
            && !bypass_sneak.engaged()
            && moving_potion.pending.is_none()
            && player.grounded
            && attempted_trades.len() < 3
            && healing_threat(&game.client, player).is_none()
            && let Some((merchant, _)) =
                trade::potion_merchant(&game.client, player, &attempted_trades, trade::RANGE)
        {
            attempted_trades.insert(merchant.0.get());
            let (used, _) =
                trade::barter_minor_potion(game, player, merchant, merchant_budget, trace)?;
            if used > 0 {
                elapsed += used;
                continue;
            }
        }
        if let Some((bench, point, expires)) = repair_approach
            && (sample.tick >= expires
                || !(equipment::visible_repair_bench(&game.client, player, bench)
                    || in_preparation_town && equipment::loaded_repair_bench(&game.client, bench))
                || sample.bow.is_none_or(|bow| bow.durability_multiplier >= 1.0))
        {
            repair_approach = None;
            if sample.tick >= expires {
                attempted_repairs.insert((bench.x, bench.y, bench.z));
            }
            trace.add(json!({"type":"native_repair_bench_approach_ended","server_tick":sample.tick,
                "reason":if sample.tick >= expires { "bounded_time" } else { "observation_changed" },
                "bench":[bench.x,bench.y,bench.z],"point":xyz(point),"position":xyz(player.pos)}))?;
        }
        if let Some((hunter, bow, point, expires)) = hunter_approach
            && (sample.tick >= expires || bow_preparation.is_none())
        {
            if bow_preparation.is_some() {
                attempted_bow_trades.insert((hunter, bow));
            }
            hunter_approach = None;
            trace.add(json!({"type":"native_hunter_approach_ended","server_tick":sample.tick,
                "hunter_uid":hunter,"point":xyz(point),"position":xyz(player.pos)}))?;
        }
        if let Some((chest, point, expires)) = chest_approach
            && (sample.tick >= expires || !entered || !in_dungeon
                || !equipment::visible_unowned_chest(&game.client, player, chest))
        {
            if sample.tick >= expires {
                attempted_chests.insert((chest.x, chest.y, chest.z));
            }
            chest_approach = None;
            trace.add(json!({"type":"native_chest_approach_ended","server_tick":sample.tick,
                "position":[chest.x,chest.y,chest.z],"point":xyz(point),
                "reason":if sample.tick >= expires { "bounded_time" } else { "observation_changed" }}))?;
        }
        if player.grounded
            && escape.is_none()
            && retaliation.is_none()
            && !bypass_sneak.engaged()
            && moving_potion.pending.is_none()
            && sample.tick >= next_equipment_probe
            && game
                .recent_threat
                .is_none_or(|threat| sample.tick.saturating_sub(threat.tick) > 90)
            && healing_threat(&game.client, player).is_none()
            && ((!entered && !observed_cultist_site)
                || (in_dungeon
                    && sample.site == Some(cultist_site)
                    && !exited
                    && !boss_defeated
                    && glide.pending.is_none()
                    && cultist_descent.approach.is_none()
                    && sample.player.is_some_and(|actual| {
                        actual.uid == player.uid && actual.alive && actual.grounded
                    })
                    && nearby_mindflayer(
                        game.client.state().ecs(),
                        player.pos,
                        CombatReason::Mindflayer.range(),
                    )
                    .and_then(|boss| {
                        bow_target_by_uid(&game.client, player, boss.uid, CombatReason::Mindflayer.range())
                    })
                    .is_none()))
        {
            next_equipment_probe = sample.tick + 90;
            let ticks = opts.ticks - elapsed;
            let ticks = if restock_town.is_some() {
                ticks.min(remaining_restock_ticks)
            } else {
                ticks
            };
            let observe_town = in_preparation_town && sample.tick >= next_town_observation;
            if observe_town
                && let Some(active) = sample.bow
            {
                next_town_observation = sample.tick + 600;
                let (visible, with_stock) = trade::visible_hunters(&game.client, player, active);
                trace.add(json!({"type":"native_hunter_survey","server_tick":sample.tick,
                    "position":xyz(player.pos),"visible_hunters":visible,"with_stronger_bow":with_stock}))?;
            }
            if ticks >= 8 {
                let (used, _) = equipment::equip_stronger_bow(game, player, ticks.min(30), trace)?;
                if used > 0 {
                    elapsed += used;
                    continue;
                }
            }
            if ticks >= 8
                && attempted_repairs.len() < 4
                && sample
                    .bow
                    .is_some_and(|bow| bow.durability_multiplier < 1.0)
                && let Some(bench) =
                    equipment::nearby_repair_bench(&game.client, player, &attempted_repairs)
            {
                attempted_repairs.insert((bench.x, bench.y, bench.z));
                repair_approach = None;
                let (used, _) =
                    equipment::repair_worn_bow(game, player, bench, ticks.min(30), trace)?;
                if used > 0 {
                    elapsed += used;
                    continue;
                }
            }
            if ticks >= 105
                && attempted_repairs.len() < 4
                && repair_approach.is_none()
                && player.health >= 55.0
                && sample.bow.is_some_and(|bow| bow.durability_multiplier <= 0.5)
            {
                let (visible, loaded, approach) = equipment::repair_bench_approach(
                    &game.client, player, &attempted_repairs, in_preparation_town,
                );
                if observe_town {
                    trace.add(json!({"type":"native_repair_bench_survey","server_tick":sample.tick,
                        "position":xyz(player.pos),"visible_bench":visible,"loaded_bench":loaded,
                        "interaction_foothold":approach.is_some()}))?;
                }
                if let Some((bench, point)) = approach {
                    repair_approach = Some((bench, point, sample.tick + 360));
                    trace.add(json!({"type":"native_repair_bench_approach_selected","server_tick":sample.tick,
                        "bench":[bench.x,bench.y,bench.z],"point":xyz(point),"position":xyz(player.pos),
                        "station_visible_from_player":equipment::visible_repair_bench(&game.client, player, bench)}))?;
                }
            }
            if ticks >= 120 && attempted_bow_trades.len() < 4 && repair_approach.is_none()
                && in_preparation_town
                && let Some(active) = sample.bow.filter(|bow| bow.power < 0.45)
                && let Some(offer) = trade::hunter_bow_in_range(
                    &game.client, player, active, &attempted_bow_trades,
                )
            {
                attempted_bow_trades.insert((offer.hunter.0.get(), offer.bow.item_hash));
                hunter_approach = None;
                let (used, _) = trade::barter_hunter_bow(game, player, offer, ticks.min(240), trace)?;
                if used > 0 {
                    elapsed += used;
                    continue;
                }
            }
            if in_preparation_town && repair_approach.is_none() && attempted_bow_trades.len() < 4
                && let Some(active) = sample.bow.filter(|bow| bow.power < 0.45)
            {
                let visible = trade::visible_hunter_bow(&game.client, player, active, &attempted_bow_trades);
                if let Some((offer, hunter_pos)) = visible
                    && let Some(point) = [Vec2::unit_x(), -Vec2::unit_x(), Vec2::unit_y(), -Vec2::unit_y()]
                        .into_iter().filter_map(|direction| {
                            foothold(&game.client, hunter_pos.z, hunter_pos.xy() + direction * 2.4)
                        })
                        .filter(|point| point.distance_squared(hunter_pos) <= 3.5_f32.powi(2))
                        .min_by(|left, right| {
                            left.distance_squared(player.pos).total_cmp(&right.distance_squared(player.pos))
                        })
                {
                    let owner = offer.hunter.0.get();
                    let bow = offer.bow.item_hash;
                    let old = hunter_approach.filter(|(uid, item, _, _)| *uid == owner && *item == bow);
                    let expires = old.map_or(sample.tick + 450, |(_, _, _, expires)| expires);
                    if old.is_none() {
                        trace.add(json!({"type":"native_hunter_approach_selected","server_tick":sample.tick,
                            "hunter_uid":owner,"bow":offer.bow.record(),"point":xyz(point),
                            "hunter_position":xyz(hunter_pos),"position":xyz(player.pos)}))?;
                    }
                    hunter_approach = Some((owner, bow, point, expires));
                } else {
                    hunter_approach = None;
                }
            }
            if ticks >= 105
                && attempted_chests.len() < 4
                && let Some(chest) =
                    equipment::nearby_unowned_chest(&game.client, player, &attempted_chests)
            {
                attempted_chests.insert((chest.x, chest.y, chest.z));
                chest_approach = None;
                let (used, _) =
                    equipment::collect_chest(game, player, chest, ticks.min(120), trace)?;
                if used > 0 {
                    elapsed += used;
                    continue;
                }
            }
            if entered && in_dungeon && ticks >= 105 && attempted_chests.len() < 4
                && chest_approach.is_none() && player.health >= 55.0
                && let Some((chest, point)) = equipment::chest_approach(
                    &game.client, player, &attempted_chests,
                )
            {
                chest_approach = Some((chest, point, sample.tick + 450));
                trace.add(json!({"type":"native_chest_approach_selected","server_tick":sample.tick,
                    "chest":[chest.x,chest.y,chest.z],"point":xyz(point),"position":xyz(player.pos)}))?;
            }
        }
        let forage = if !entered
            && escape.is_none()
            && retaliation.is_none()
            && glide.directed_landing.is_none()
            && !bypass_sneak.engaged()
            && bow_preparation.as_ref().is_none_or(|preparation| {
                preparation.arrived_at.is_some() || player.health < 90.0 || carried_healing == 0
            })
            && (wanted.potion || wanted.apples || wanted.healing || supplies == 0)
            && attempts.len() < 128
        {
            let stock_area = bow_town.or(restock_town).map_or(home, |town| town.with_z(player.pos.z));
            supply_search.seek(
                game,
                player,
                stock_area,
                sample,
                &mut attempts,
                wanted,
                trace,
            )?
        } else {
            None
        };
        let portal = if entered && !exited {
            visible_portal(&game.client, player, &portals_used, portal_route, boss_defeated)
        } else {
            None
        };
        let boss = if entered && !boss_defeated && glide.pending.is_none() {
            nearby_mindflayer(
                game.client.state().ecs(),
                player.pos,
                CombatReason::Mindflayer.range(),
            )
            .and_then(|boss| {
                bow_target_by_uid(
                    &game.client,
                    player,
                    boss.uid,
                    CombatReason::Mindflayer.range(),
                )
            })
        } else {
            None
        };
        if let Some(portal) = portal.filter(|portal| sample.portal.nearby_uid == Some(portal.uid) && !sample.portal.aggro)
            && blocked_portals.remove(&portal.uid)
        {
            portal_attempts.remove(&portal.uid);
            trace.add(json!({"type":"native_portal_aggro_cleared","server_tick":sample.tick,
                "portal_uid":portal.uid,"uid":player.uid}))?;
        }
        let portal_defense = portal.is_some_and(|portal| blocked_portals.contains(&portal.uid));
        let worn_bow_before_portal = !boss_defeated && portals_used.is_empty()
            && sample.bow.is_some_and(|bow| bow.power <= 0.25 && bow.durability_multiplier <= 0.5);
        let arena_husk = sample.mindflayer.filter(|owner| {
            owner.alive && owner.health > 0.0 && entered && !boss_defeated && !exited
                && in_dungeon && sample.site == Some(cultist_site) && glide.pending.is_none()
        }).and_then(|owner| nearby_mindflayer_husk(&game.client, player, owner.uid, focused_mindflayer_husk))
            .filter(|_| observed_purple_impact(&game.client, player).is_none_or(|impact| impact.seconds > 0.27));
        let combat = if let Some(husk) = arena_husk {
            Some((husk, CombatReason::MindflayerHusk))
        } else if let Some(choice) = retaliation {
            Some(choice)
        } else if let Some(boss) = boss {
            Some((boss, CombatReason::Mindflayer))
        } else if entered
            && !exited
            && in_dungeon
            && escape.is_none()
            && escape_roll.pending.is_none()
            && (!worn_bow_before_portal || portal_defense)
            && (!cultist_evasion || cultist_hit.is_some())
            && (player.grounded || sample.bow.is_none_or(|bow| bow.power > CULTIST_STARTER_BOW_POWER))
            && glide.pending.is_none()
            && sample.site == Some(SiteKindMeta::Dungeon(DungeonKindMeta::Cultist))
            && sample.player.is_some_and(|actual| {
                actual.alive && actual.uid == player.uid && actual.health.min(player.health) >= 58.0
            })
        {
            let reason = if portal_defense {
                CombatReason::PortalDefense
            } else {
                CombatReason::NearbyEnemy
            };
            nearby_dungeon_enemy(&game.client, player, reason).map(|target| (target, reason))
        } else {
            None
        };
        if let Some((target, reason)) = combat {
            if let Some(actual) = sample.player.filter(|actual| actual.uid == player.uid) {
                observed_center.stop(actual, sample.tick, "native_combat_priority", trace)?;
            }
            if reason == CombatReason::Mindflayer
                && let Some(actual) = sample
                    .mindflayer
                    .filter(|actual| actual.uid == target.actor.uid)
                && boss_seen.insert(actual.uid)
            {
                trace.add(json!({"type":"server_mindflayer_seen","server_tick":sample.tick,"uid":actual.uid,
                    "position":xyz(actual.pos),"health":actual.health,"body":"Mindflayer"}))?;
            }
            if matches!(
                reason,
                CombatReason::RecentAttacker | CombatReason::WithdrawingFromWolf
                    | CombatReason::CrossbowClearance
            ) {
                *defensive_bursts.entry(target.actor.uid).or_default() += 1;
                if let Some(threat) = game
                    .recent_threat
                    .as_ref()
                    .filter(|threat| threat.attacker == target.actor.uid)
                {
                    trace.add(json!({"type":"native_defense_engaged","server_tick":sample.tick,
                        "attacker_uid":threat.attacker,"own_damage_tick":threat.tick,"own_damage":threat.amount,
                        "reason":reason.label(),"target_health":target.actor.health}))?;
                }
            }
            let defensive_boss = boss.filter(|_| matches!(reason, CombatReason::Mindflayer | CombatReason::MindflayerHusk));
            let staff_active = game.boss_lead_staff_available() && game.boss_lead_weapon(sample) == Some(BOSS_TEST_STAFF);
            let ranged_recovery_orbit = reason == CombatReason::Mindflayer && sample.player.zip(sample.mindflayer)
                .zip(defensive_boss).is_some_and(|((actual, owner), target)| {
                    mindflayer_ranged_recovery_orbit(&game.client, player, actual, target, owner, cultist_center,
                        sample.teammate, reason.range()).is_some()
                });
            if defensive_boss.is_some() && mindflayer_beam_lane.is_some()
                && observed_purple_impact(&game.client, player).is_some_and(|impact| impact.seconds <= 0.27)
            {
                mindflayer_beam_lane = None;
            }
            let preferred_beam_lane = mindflayer_beam_lane.filter(|lane| {
                defensive_boss.is_some_and(|boss| lane.target_uid == boss.actor.uid) && sample.tick < lane.until_tick
            });
            let purple_edge = sample.player.filter(|_| {
                matches!(reason, CombatReason::Mindflayer | CombatReason::MindflayerHusk)
            }).and_then(|actual| {
                let forecast = observed_purple_impact(&game.client, player).map(PurpleForecast::from).or_else(|| {
                    defensive_boss.and_then(|boss| observed_purple_windup(&game.client, player, boss))
                })?;
                purple_ground_escape(&game.client, player, actual, forecast, cultist_center, sample.teammate)
            });
            let blink_escape = sample.player.zip(defensive_boss).filter(|(_, target)| {
                purple_edge.is_none() && sample.mindflayer.is_some_and(|boss| boss.uid == target.actor.uid && boss.alive)
            }).and_then(|(actual, boss)| mindflayer_blink_escape(&game.client, player, actual, boss, cultist_center));
            let mut pack_escape = None;
            let mut chase_escape = None;
            let mut summon_escape = None;
            let mut close_wall_escape = None;
            if let Some(actual) = sample.player
                && let Some(boss) = sample.mindflayer.filter(|owner| owner.alive && (
                    reason == CombatReason::MindflayerHusk
                        || defensive_boss.is_some_and(|target| owner.uid == target.actor.uid)))
                && let Some((point, direction, jump, separating, beam_escape, connected_escape)) =
                    purple_edge.map(|escape| (escape.point, escape.direction, false, false, false, None))
                        .or_else(|| blink_escape.map(|escape| (escape.point, escape.direction, false, false, false, None)))
                        .or_else(|| defensive_boss.and_then(|target| mindflayer_beam_escape(&game.client, player, actual, target, cultist_center,
                            preferred_beam_lane.map(|lane| lane.heading))
                            .map(|(point, direction)| (point, direction, false, false, true, None))))
                        .or_else(|| {
                            if reason == CombatReason::MindflayerHusk || staff_active {
                                pack_escape = mindflayer_husk_pack_escape(&game.client, player, actual, boss, cultist_center,
                                    sample.teammate, staff_active);
                            }
                            pack_escape.as_ref().map(|escape| (escape.point, escape.direction, false, false, false, None))
                        })
                        .or_else(|| {
                            summon_escape = defensive_boss.and_then(|target| mindflayer_summon_spacing(
                                &game.client, player, actual, target, boss, cultist_center, sample.teammate,
                            ));
                            summon_escape.map(|escape| (escape.point, escape.direction, false, false, false, None))
                        })
                        .or_else(|| {
                            chase_escape = defensive_boss.and_then(|target| mindflayer_chase_escape(
                                &game.client, player, actual, target, boss, cultist_center, sample.teammate,
                            ));
                            chase_escape.map(|escape| (escape.point, escape.direction, false, false, false, None))
                        })
                        .or_else(|| defensive_boss.filter(|_| !ranged_recovery_orbit).and_then(|_| mindflayer_floor_escape(&game.client, player, actual, boss,
                            cultist_center, gamer.next_action, sample.teammate)
                            .map(|(point, direction, jump, separating)| (point, direction, jump, separating, false, None))))
                        .or_else(|| defensive_boss.filter(|_| !ranged_recovery_orbit).and_then(|_| mindflayer_connected_escape(&game.client, player, actual, boss, cultist_center)
                            .map(|(point, direction, jump, goal, steps)| (point, direction, jump, true, false, Some((goal, steps))))))
                        .or_else(|| {
                            close_wall_escape = defensive_boss.and_then(|target| mindflayer_close_wall_escape(
                                &game.client, player, actual, target, boss, cultist_center, sample.teammate,
                            ));
                            close_wall_escape.map(|escape| (escape.point, escape.direction, false, true, false, None))
                        })
            {
                let action_id = gamer.next_action;
                let command = gamer::Command {
                    size: size_of::<gamer::Command>() as u32,
                    kind: 1,
                    direction: xyz(direction.with_z(0.0)),
                    argument: u64::from(jump),
                    ..Default::default()
                };
                core.frame(sample.tick, sample.simulation_ns)?;
                let mut view = observed(point.xy(), player);
                view.home = xyz(home);
                core.observe(&mut view, sample.tick, sample.simulation_ns)?;
                let wall_contact = observed_wall_contact(&game.client);
                let roll_ready = sample.tick >= next_arena_roll && opts.ticks - elapsed >= 14;
                let arena_roll = if roll_ready && beam_escape && defensive_boss.is_some_and(|target| {
                    certified_mindflayer_beam_roll(&game.client, player, actual, target, direction, cultist_center)
                }) {
                    Some(ArenaRoll::Beam)
                } else if roll_ready && pack_escape.as_ref().is_some_and(|pack| {
                    certified_husk_pack_roll(&game.client, player, actual, pack, cultist_center, sample.teammate)
                }) {
                    Some(ArenaRoll::Husk)
                } else { None };
                let beam_roll = arena_roll == Some(ArenaRoll::Beam);
                let (ticks, strength) = if jump {
                    (2, 0.28)
                } else if arena_roll.is_some() {
                    (14, if beam_roll { 0.4 } else { 1.0 })
                } else if beam_escape || blink_escape.is_some() || pack_escape.is_some()
                    || purple_edge.is_some() || chase_escape.is_some() || summon_escape.is_some() {
                    (4, 1.0)
                } else if separating {
                    let long_step = actual.pos.xy().distance_squared(point.xy()) >= 1.75_f32.powi(2);
                    (if long_step { 4 } else { 2 }, 1.0)
                } else if actual.pos.xy().distance_squared(point.xy()) >= 1.75_f32.powi(2) {
                    (8, 0.65)
                } else {
                    (6, 0.65)
                };
                elapsed += move_action(game, core, command, action_id, view.sequence, sample,
                    (opts.ticks - elapsed).min(ticks), strength, arena_roll, &mut glide, None, None,
                    &mut escape_roll, &mut moving_potion, trace)?;
                let after = game.authority()?;
                let continuous_beam_lane = beam_escape && preferred_beam_lane.is_some_and(|lane| {
                    lane.heading.dot(direction) >= 0.70
                });
                if let Some(arena_roll) = arena_roll {
                    next_arena_roll = after.tick + if arena_roll == ArenaRoll::Beam { 45 } else { 20 };
                }
                if beam_escape && (!continuous_beam_lane || beam_roll) {
                    mindflayer_beam_lane = Some(MindflayerBeamLane {
                        target_uid: boss.uid, heading: direction,
                        until_tick: if beam_roll { after.tick + 12 } else { sample.tick + 16 },
                    });
                }
                let mut escape_event = json!({"type":if purple_edge.is_some_and(|escape| escape.impact.windup.is_some()) {
                    "native_mindflayer_purple_windup_escape"
                } else if purple_edge.is_some() { "native_mindflayer_purple_edge_escape" }
                else if blink_escape.is_some() { "native_mindflayer_blink_escape" } else if beam_escape {
                    "native_mindflayer_beam_escape"
                } else if pack_escape.is_some() {
                    "native_mindflayer_husk_pack_escape"
                } else if summon_escape.is_some() {
                    "native_mindflayer_summon_spacing"
                } else if chase_escape.is_some() {
                    "native_mindflayer_chase_escape"
                } else if close_wall_escape.is_some() {
                    "native_mindflayer_close_wall_escape"
                } else if connected_escape.is_some() {
                    "native_mindflayer_connected_escape"
                } else { "native_mindflayer_floor_escape" },"server_tick":after.tick,
                    "request_tick":sample.tick,"uid":player.uid,"target_uid":boss.uid,"action_id":action_id,
                    "from":xyz(actual.pos),"point":xyz(point),"boss_position":xyz(boss.pos),"jump":jump,
                    "vortex_separation":separating,"wall_contact":wall_contact,
                    "arena_edge_before":mindflayer_arena_edge(actual.pos.xy(),cultist_center),
                    "beam_lane_continued":continuous_beam_lane,
                    "beam_lane_until_tick":mindflayer_beam_lane.filter(|_|beam_escape).map(|lane|lane.until_tick),
                    "beam_roll_requested":beam_roll,
                    "blink_destination":blink_escape.map(|escape|xyz(escape.destination)),
                    "blink_seconds_at_request":blink_escape.map(|escape|escape.seconds),
                    "purple_projectile_uid":purple_edge.and_then(|escape| escape.impact.projectile_uid),
                    "purple_caster_uid":purple_edge.and_then(|escape| escape.impact.windup.map(|(uid, _)| uid)),
                    "purple_windup_seconds":purple_edge.and_then(|escape| escape.impact.windup.map(|(_, remaining)| remaining)),
                    "purple_impact":purple_edge.map(|escape| xyz(escape.impact.position)),
                    "purple_impact_seconds":purple_edge.map(|escape| escape.impact.seconds),
                    "purple_radius":purple_edge.map(|escape| escape.impact.radius),
                    "purple_clearance_before":purple_edge.map(|escape| escape.original_clearance),
                    "purple_clearance_expected":purple_edge.map(|escape| escape.expected_clearance),
                    "chase_native_clearance":chase_escape.map(|escape| escape.native_clearance),
                    "chase_projected_original":chase_escape.map(|escape| escape.original_separation),
                    "chase_projected_move":chase_escape.map(|escape| escape.planned_separation),
                    "chase_boss_velocity":chase_escape.map(|_| xyz(boss.vel)),
                    "summon_spawn_radius":summon_escape.map(|escape| escape.radius),
                    "summon_buildup_seconds":summon_escape.map(|escape| escape.buildup_left),
                    "summon_spacing_before":summon_escape.map(|escape| escape.original_spacing),
                    "summon_spacing_planned":summon_escape.map(|escape| escape.planned_spacing),
                    "husk_uids":pack_escape.as_ref().map(|escape| &escape.husks),
                    "husk_staff_retreat":pack_escape.as_ref().is_some_and(|escape| escape.staff_retreat),
                    "husk_nearest_before":pack_escape.as_ref().map(|escape| escape.nearest_before),
                    "husk_nearest_planned":pack_escape.as_ref().map(|escape| escape.nearest_planned),
                    "connected_goal":connected_escape.map(|(goal, _)|xyz(goal)),
                    "connected_steps":connected_escape.map(|(_, steps)|steps),
                    "position":after.player.filter(|actor|actor.uid == player.uid).map(|actor|xyz(actor.pos))});
                escape_event["wall_escape_goal"] = json!(close_wall_escape.map(|escape| xyz(escape.goal)));
                escape_event["wall_escape_cover"] = json!(close_wall_escape.map(|escape| escape.covered));
                trace.add(escape_event)?;
                gamer.next_action += 1;
                receipts += 1;
                previous_host_tick = after.tick;
                continue;
            }
            let mut firebomb_plan = None;
            if game.boss_lead_staff_available()
                && matches!(reason, CombatReason::Mindflayer | CombatReason::MindflayerHusk)
                && let Some((actual, owner)) = sample.player.zip(sample.mindflayer)
            {
                let safe = lead_firebomb_safe(&game.client, player, actual, owner);
                let prearm = safe && defensive_boss.is_some_and(|boss| {
                    boss_teammate::visible_husk_summon(&game.client, player, boss, owner, staff_active)
                });
                let staff_shot = safe.then(|| boss_teammate::lead_firebomb_aim(
                    &game.client, player, sample.teammate, owner, focused_mindflayer_husk, None,
                )).flatten();
                let hold_staff = staff_active && safe && boss_teammate::visible_firebomb_pack(&game.client, player, owner);
                let prefer_staff = prearm || staff_shot.is_some() || hold_staff;
                if !game.update_boss_lead_weapon(sample, prefer_staff, trace)? || (prefer_staff && staff_shot.is_none()) {
                    game.tick(comp::ControllerInputs::default())?;
                    elapsed += 1;
                    continue;
                }
                firebomb_plan = staff_shot.map(|(target, aim)| (target, (owner, aim)));
            }
            let (target, reason, firebomb) = firebomb_plan.map_or((target, reason, None), |(target, shot)| {
                (target, CombatReason::MindflayerHusk, Some(shot))
            });
            if reason == CombatReason::MindflayerHusk {
                let owner = sample.mindflayer.map(|owner| owner.uid);
                let previous_focus = focused_mindflayer_husk;
                focused_mindflayer_husk = owner.map(|owner| (owner, target.actor.uid));
                game.set_boss_teammate_husk_focus(focused_mindflayer_husk);
                trace.add(json!({"type":"native_mindflayer_husk_target","server_tick":sample.tick,
                    "action_id":gamer.next_action,"uid":player.uid,"target_uid":target.actor.uid,
                    "owner_uid":owner,"health":target.actor.health,
                    "focus_retained":previous_focus.is_some() && previous_focus == focused_mindflayer_husk,
                    "distance":player.pos.distance(target.actor.pos)}))?;
            }
            let used = attack_target(
                game,
                core,
                gamer.next_action,
                sample,
                player,
                target,
                reason,
                cultist_center,
                preferred_beam_lane,
                firebomb,
                ranged_recovery_orbit && reason == CombatReason::Mindflayer,
                opts.ticks - elapsed,
                trace,
            )?;
            gamer.next_action += 1;
            elapsed += used;
            previous_host_tick = game.authority()?.tick;
            continue;
        }
        let portal_interaction = portal.as_ref().filter(|portal| escape.is_none()
            && portal_attempts.get(&portal.uid).is_none_or(|retry_at| sample.tick >= *retry_at)
        ).map(|portal| {
            let in_reach = player.pos.distance_squared(portal.position) <= (common::consts::TELEPORTER_RADIUS - 0.15).powi(2)
                && sample.player.is_some_and(|actual| actual.uid == player.uid && actual.alive
                    && actual.pos.distance_squared(portal.position) <= common::consts::TELEPORTER_RADIUS.powi(2));
            let ready = in_reach && player.vel.magnitude_squared() <= 1.0
                && sample.player.is_some_and(|actual| actual.vel.magnitude_squared() <= 1.0)
                && matches!(game.client.current::<comp::CharacterState>(), Some(
                    comp::CharacterState::Idle(_) | comp::CharacterState::Wielding(_)
                        | comp::CharacterState::Sit | comp::CharacterState::Dance
                ));
            (portal, InteractionReadiness::choose(in_reach, ready))
        });
        if let Some((_, InteractionReadiness::Prepare)) = portal_interaction {
            game.tick(comp::ControllerInputs::default())?;
            elapsed += 1;
            continue;
        }
        if let Some((portal, InteractionReadiness::Activate)) = portal_interaction {
            let portal = *portal;
            let id = portal.uid;
            let from = player.pos;
            let (used, arrived, denial) =
                take_portal(game, player, portal, (opts.ticks - elapsed).min(190), trace)?;
            elapsed += used;
            if let Some(arrival) = arrived {
                portals_used.insert(id);
                committed_entrance_tier = None;
                blocked_portals.remove(&id);
                exploration = Exploration::new();
                gamer.chaser = Chaser::default();
                if boss_defeated && arrival.position.z > from.z + 100.0 {
                    surface_exit = Some(SurfaceExit {
                        from,
                        to: arrival.outcome,
                        sampled_ground_tick: None,
                        grounded_samples: 0,
                    });
                    stage = "returned_to_surface";
                }
            } else {
                let stopped = game.authority()?.tick;
                let retry = match denial {
                    Some("native_aggro") => 24,
                    Some("native_charge_cancelled" | "native_charge_not_started") => 18,
                    Some(_) => 36,
                    None => 180,
                };
                portal_attempts.insert(id, stopped + retry);
                if portal.requires_no_aggro && (denial == Some("native_aggro") || used >= 150)
                    && blocked_portals.insert(id)
                {
                    trace.add(json!({"type":"native_portal_no_transition","server_tick":stopped,
                        "portal_uid":id,"requires_no_aggro":true,"elapsed_client_ticks":used,"reason":denial}))?;
                }
            }
            continue;
        }
        if !rejoin_considered
            && !entered
            && bow_town.is_none()
            && camp_destination.is_none()
            && restock_town.is_none()
            && checkpoint_town.is_none()
            && escape.is_none()
            && forage.is_none()
            && campfire.is_none()
            && cauldron_approach.is_none()
            && let Some(actual) = sample
                .player
                .filter(|actual| actual.uid == player.uid && actual.alive)
            && (verified_elevation.is_none()
                || actual.pos.xy().distance_squared(goal) > 1_100.0_f32.powi(2))
        {
            rejoin_considered = true;
            let observed = opts.observed_chunks(&goal);
            if let Some((route_index, point)) =
                overland::observed_rejoin(actual.pos.xy(), goal, observed, &hazards)
            {
                rejoin = Some(ObservedRejoin {
                    point,
                    route_index,
                    leg: 1,
                    started_tick: sample.tick,
                    best_distance: actual.pos.xy().distance(point),
                    last_improvement_tick: sample.tick,
                });
                trace.add(
                    json!({"type":"native_observed_rejoin_selected","server_tick":sample.tick,
                    "point":[point.x,point.y],"position":xyz(actual.pos),"goal":[goal.x,goal.y],
                    "observed_route_chunks":observed.len(),"leg":1,"route_index":route_index}),
                )?;
            }
        }
        if !flank_considered
            && !entered
            && bow_town.is_none()
            && camp_destination.is_none()
            && verified_elevation.is_none()
            && !observed_cultist_site
            && restock_town.is_none()
            && checkpoint_town.is_none()
            && rejoin.is_none()
            && retaliation.is_none()
            && escape.is_none()
            && escape_route.disengaging.is_none()
            && forage.is_none()
            && campfire.is_none()
            && cauldron_approach.is_none()
            && glide.pending.is_none()
            && let Some((best, improved_at)) = flank_progress
            && sample.tick.saturating_sub(improved_at) >= 3_600
            && let Some(actual) = sample
                .player
                .filter(|actual| actual.uid == player.uid && actual.alive && actual.grounded)
            && actual.pos.xy().distance_squared(goal) <= 1_600.0_f32.powi(2)
            && !cultist_approach.precedes_flank(actual.pos.xy().distance(goal), actual.pos)
        {
            flank_considered = true;
            if let Some(point) = overland::goal_flank(
                game.client.world_data(),
                actual.pos.xy(),
                goal,
                opts.observed_chunks(&goal),
                &hazards,
            ) {
                goal_flank = Some(GoalFlank {
                    point,
                    started_tick: sample.tick,
                    best_goal_distance: best,
                });
                trace.add(json!({"type":"native_goal_flank_selected","server_tick":sample.tick,
                    "point":[point.x,point.y],"position":xyz(actual.pos),"goal":[goal.x,goal.y],
                    "best_goal_distance":best,"ticks_without_goal_progress":sample.tick.saturating_sub(improved_at)}))?;
            }
        }
        let final_destination = surface_exit.as_ref().map_or_else(
            || {
                camp_destination.map(|point| point.xy()).or(bow_town).or(restock_town)
                    .or(checkpoint_town)
                    .or_else(|| rejoin.as_ref().map(|candidate| candidate.point))
                    .or_else(|| goal_flank.map(|candidate| candidate.point))
                    .unwrap_or(goal)
            },
            |exit| exit.to.xy(),
        );
        let mut planned_leg = None;
        let upper_cultist_bypass = entered && !exited && in_dungeon && !lower_cultist
            && sample.site == Some(cultist_site) && !boss_defeated && boss.is_none() && portal.is_none();
        let (precontact, blocked_enemy) = if (!entered || exited || upper_cultist_bypass)
            && escape.is_none()
            && forage.is_none()
            && glide.pending.is_none()
        {
            let leg = observed_overland_leg(
                &game.client,
                opts,
                &mut coarse_route,
                player,
                final_destination,
                sample.tick,
                &hazards,
                &visible_hostile_costs,
                preferred_elevation(final_destination),
                trace,
            )?;
            planned_leg = Some(leg);
            let approach = gamer
                .waypoint
                .filter(|waypoint| waypoint.destination == leg)
                .map(|waypoint| waypoint.position.xy())
                .unwrap_or(leg);
            let (waypoint, blocked) = precontact_route.choose(
                &game.client,
                player,
                approach,
                final_destination,
                sample.tick,
                bow_town.is_some(),
                trace,
            )?;
            if upper_cultist_bypass {
                (waypoint.filter(|point| point.z >= player.pos.z - 5.0), None)
            } else {
                (waypoint, blocked)
            }
        } else {
            (None, None)
        };
        if let Some(enemy) = blocked_enemy {
            let added_cost =
                visible_hostile_costs.observe(game, player, enemy.uid, sample.tick, trace)?;
            if added_cost {
                coarse_route = overland::OverlandRoute::default();
                coarse_leg = None;
                gamer.waypoint = None;
                gamer.chaser = Chaser::default();
            }
            escape_route.disengaging = Some(enemy.uid);
            escape_route.precontact = Some(enemy);
            escape = escape_route.choose(game, player, sample, None, None, preserve_escape_elevation, trace)?;
            if escape.is_none() {
                if let Some(actual) = sample.player.filter(|actual| actual.uid == player.uid) {
                    observed_center.stop(actual, sample.tick, "native_escape_priority", trace)?;
                }
                if added_cost {
                    observed_overland_leg(
                        &game.client,
                        opts,
                        &mut coarse_route,
                        player,
                        final_destination,
                        sample.tick,
                        &hazards,
                        &visible_hostile_costs,
                        preferred_elevation(final_destination),
                        trace,
                    )?;
                }
                game.tick(comp::ControllerInputs::default())?;
                elapsed += 1;
                continue;
            }
        }
        let sneak_enemy = precontact
            .and_then(|_| precontact_route.waypoint.map(|(_, _, uid)| uid))
            .filter(|uid| safe_sneak_bypass(game, player, sample, *uid));
        if bypass_sneak.update(game, sneak_enemy.is_some() || dungeon_sneak, sample.tick, trace)? {
            game.tick(comp::ControllerInputs::default())?;
            elapsed += 1;
            continue;
        }
        let first_tier = same_floor && portals_used.is_empty() && observed_surface.is_some_and(|surface| {
            (70.0..=118.0).contains(&(surface.z - player.pos.z))
        });
        let entrance_tier = portal_route.map(CultistPortalRoute::entrance_tier);
        let lower_entrance = entrance_tier.filter(|height| first_tier && player.pos.z > *height + 24.0);
        let entrance_passage = portals_used.is_empty() && (entrance_tier_locked || first_tier
            || same_floor && entrance_tier.is_some_and(|height| (player.pos.z - height).abs() <= 18.0));
        let portal_point = portal.and_then(|portal| portal_foothold(&game.client, player, portal));
        let direct_portal_step = portal_point.and_then(|point| portal_approach_input(&game.client, player, point));
        let floor_navigation = same_floor && entered && escape.is_none()
            && (portal.is_none() || entrance_tier_locked && direct_portal_step.is_none())
            && boss.is_none() && glide.pending.is_none();
        let mut floor_goal = None;
        if let Some(recovery) = exploration.floor_recovery.take() {
            let arrived = player.grounded && sample.player.is_some_and(|actual| {
                actual.grounded && actual.uid == player.uid && actual.alive
                    && actual.pos.distance_squared(recovery.point) <= 1.0
            });
            if floor_navigation && !arrived && sample.tick.saturating_sub(recovery.started_at) < 32
                && player.pos.z >= recovery.point.z - 1.2
            {
                floor_goal = Some(recovery.point);
                exploration.floor_recovery = Some(recovery);
            } else {
                if floor_navigation {
                    exploration.attempted_floor_recovery.insert(recovery.point.map(|value| value.floor() as i32));
                }
                trace.add(json!({"type":"native_dungeon_floor_recovery_ended","server_tick":sample.tick,
                    "point":xyz(recovery.point),"position":xyz(player.pos),"arrived":arrived}))?;
            }
        }
        if floor_goal.is_none() && floor_navigation && entrance_passage && !player.grounded {
            floor_goal = exploration.floor_steps.front().copied().filter(|point| {
                player.pos.xy().distance_squared(point.xy()) <= 3.0_f32.powi(2)
                    && player.pos.z >= point.z - 1.0
            });
        }
        if floor_goal.is_none() && floor_navigation && player.grounded && sample.player.is_some_and(|actual| {
            actual.uid == player.uid && actual.alive && actual.grounded
                && actual.pos.distance_squared(player.pos) <= 1.0
        }) {
            let room_focus = if let Some(point) = portal_point.filter(|_| entrance_tier_locked) {
                point.xy()
            } else if entrance_passage && lower_entrance.is_none() {
                let room = portal_route.map_or(cultist_center - Vec2::broadcast(55.0), |route| {
                    route.entrance.position.xy()
                });
                cultist_passage_focus(player.pos.xy(), cultist_center, room)
            } else {
                cultist_center
            };
            let shaft_limit = entrance_passage.then(|| (cultist_center, player.pos.xy().distance(cultist_center).min(16.0)));
            floor_goal = exploration.seek(&game.client, player, room_focus, true, None, shaft_limit);
            if entrance_tier_locked && floor_goal.is_none()
                && player.vel.xy().magnitude_squared() <= 1.2_f32.powi(2)
                && sample.player.is_some_and(|actual| actual.vel.xy().magnitude_squared() <= 1.2_f32.powi(2))
                && healing_threat(&game.client, player).is_none()
                && let Some(shaft_limit) = shaft_limit
            {
                floor_goal = exploration.refresh_connected_floor(
                    &game.client, player, room_focus, shaft_limit, sample.tick, trace,
                )?;
                if floor_goal.is_some() && let Some(module) = &mut module {
                    module.clear()?;
                    trace.add(json!({"type":"strategy_module_cleared","tag":TAG,
                        "server_tick":sample.tick,"reason":"certified_cultist_floor_refresh"}))?;
                }
            }
            if entrance_passage && floor_goal.is_none() && let Some(recovery) =
                exploration.begin_floor_recovery(&game.client, player, cultist_center, sample.tick)
            {
                trace.add(json!({"type":"native_dungeon_floor_recovery_selected","server_tick":sample.tick,
                    "position":xyz(player.pos),"point":xyz(recovery.point),"jump":recovery.jump}))?;
                floor_goal = Some(recovery.point);
            }
        }
        let dungeon_descent = if entered && !exited && in_dungeon
            && !entrance_tier_locked
            && sample.site == Some(cultist_site)
            && escape.is_none()
            && portal.is_none()
            && boss.is_none()
            && !boss_defeated
            && (lower_entrance.is_some() || !same_floor || (!entrance_passage && floor_goal.is_none()))
            && portals_used.is_empty()
            && let Some(actual) = sample.player.filter(|actual| {
                actual.uid == player.uid && actual.alive && actual.pos.distance_squared(player.pos) <= 1.0
            })
        {
            if let Some(height) = lower_entrance {
                tier_descent.survey(&game.client, actual, cultist_center, sample.tick,
                    height - 14.0..=height + 16.0, trace)?;
                tier_descent.aim(game, sample, actual, cultist_center, &mut glide, trace)?
            } else {
                if lower_cultist && player.grounded {
                    let minimum = first_tier_minimum.filter(|minimum| player.pos.z > *minimum + 4.0);
                    cultist_descent.survey(&game.client, actual, cultist_center, sample.tick,
                        minimum.unwrap_or(f32::NEG_INFINITY)..=f32::INFINITY, trace)?;
                }
                cultist_descent.aim(game, sample, actual, cultist_center, &mut glide, trace)?
            }
        } else {
            None
        };
        let mut center_target = None;
        if let Some(actual) = sample.player.filter(|actual| actual.uid == player.uid && actual.alive) {
            let preempt = if exited || boss_defeated || boss.is_some() {
                Some("native_boss_or_return_priority")
            } else if portal.is_some() || !portals_used.is_empty() {
                Some("native_portal_priority")
            } else if escape.is_some() || precontact.is_some() {
                Some("native_escape_priority")
            } else if dungeon_descent.is_some() || glide.pending.is_some() {
                Some("native_descent_priority")
            } else if lower_cultist {
                Some("native_lower_cultist_priority")
            } else if !observed_cultist_site {
                Some("native_site_unavailable")
            } else {
                None
            };
            let disagreement = if !in_dungeon || sample.site != Some(cultist_site) {
                Some("native_site_disagreement")
            } else if player.grounded != actual.grounded {
                Some("native_grounding_disagreement")
            } else if actual.pos.distance_squared(player.pos) > 1.0 {
                Some("native_position_disagreement")
            } else {
                None
            };
            if let Some(reason) = preempt {
                observed_center.stop(actual, sample.tick, reason, trace)?;
            } else if let Some(reason) = disagreement {
                if observed_center.wait_for_match(game, player, actual, sample.tick, reason, trace)? {
                    game.tick(comp::ControllerInputs::default())?;
                    elapsed += 1;
                    continue;
                }
            } else if player.grounded || observed_center.target.is_some() {
                if let Some(since) = observed_center.waiting_since.take() {
                    trace.add(json!({"type":"native_observed_cultist_center_resumed","server_tick":sample.tick,
                        "position":xyz(actual.pos),"elapsed_server_ticks":sample.tick.saturating_sub(since)}))?;
                }
                let (target, arrived) = observed_center.aim(
                    game, actual, sample.tick, opts.observed_descent_approach(&goal).or(observed_surface), trace,
                )?;
                center_target = target;
                if arrived && cultist_descent.last_survey_tick != Some(sample.tick) {
                    cultist_descent.next_survey = sample.tick;
                    cultist_descent.survey(&game.client, actual, cultist_center, sample.tick,
                        first_tier_minimum.unwrap_or(f32::NEG_INFINITY)..=f32::INFINITY, trace)?;
                }
            }
        }
        let repair_goal = repair_approach
            .filter(|_| !exited && !boss_defeated && !bypass_sneak.engaged()
                && glide.pending.is_none() && portal.is_none()
                && healing_threat(&game.client, player).is_none())
            .map(|(bench, point, _)| (LocalGoalSource::RepairBench(bench), point));
        let chest_goal = chest_approach.filter(|_| {
            !boss_defeated && glide.pending.is_none() && portal.is_none()
                && healing_threat(&game.client, player).is_none()
        }).map(|(chest, point, _)| (LocalGoalSource::Chest(chest), point));
        let hunter_goal = hunter_approach.filter(|_| {
            bow_preparation.is_some() && repair_goal.is_none() && !bypass_sneak.engaged()
                && glide.pending.is_none() && healing_threat(&game.client, player).is_none()
        }).map(|(hunter, _, point, _)| (LocalGoalSource::Hunter(hunter), point));
        let mut local_goal = if let Some(point) = escape {
            Some((LocalGoalSource::Escape, point))
        } else if let Some(point) = precontact {
            Some((LocalGoalSource::Precontact, point))
        } else if let Some(point) = center_target {
            Some((LocalGoalSource::ObservedCultistCenter, point))
        } else if entered && !exited {
            portal_point
                .filter(|_| !entrance_tier_locked || direct_portal_step.is_some())
                .map(|point| (LocalGoalSource::DungeonPortal, point))
                .or(dungeon_descent.map(|point| (LocalGoalSource::DungeonDescent, point)))
                .or(repair_goal)
                .or(chest_goal)
                .or_else(|| {
                    let point = if same_floor {
                        floor_goal
                    } else {
                        exploration.seek(&game.client, player, cultist_center, false, opts.observed_descent_approach(&goal), None)
                    };
                    point
                        .map(|point| (LocalGoalSource::DungeonExploration, point))
                })
        } else {
            campfire
                .and_then(|(uid, pos)| {
                    campfire_foothold(&game.client, player, pos, checkpoint_progress)
                        .map(|point| (LocalGoalSource::Campfire(uid), point))
                })
                .or(cauldron_approach.map(|(station, foot)| (LocalGoalSource::Cauldron(station), foot)))
                .or(repair_goal)
                .or(hunter_goal)
                .or(town_scout.map(|point| (LocalGoalSource::TownScout, point)))
                .or(forage.map(|point| {
                    let source = supply_search.target.map_or(
                        LocalGoalSource::SupplyScout(point),
                        |(block, _, _)| LocalGoalSource::Supply(block),
                    );
                    (source, point)
                }))
        };
        if let Some(mut climb) = uphill_climb.take()
            && escape.is_none() && precontact.is_none() && !entered && !exited
            && let Some(actual) = sample.player.filter(|actor| actor.uid == player.uid && actor.alive)
            && climb.still_active(&game.client, actual, sample.tick, "overland", trace)?
        {
            local_goal = Some((LocalGoalSource::UphillClimb, climb.landing));
            uphill_climb = Some(climb);
        }
        if let Some((point, expires)) = uphill_backtrack.take()
            && uphill_climb.is_none() && escape.is_none() && precontact.is_none()
            && !entered && !exited && sample.tick < expires
            && sample.player.is_some_and(|actual| {
                actual.uid == player.uid && actual.alive && actual.grounded
                    && actual.pos.distance_squared(player.pos) <= 1.0
                    && actual.pos.distance_squared(point) > 0.6_f32.powi(2)
            })
        {
            local_goal = Some((LocalGoalSource::UphillBacktrack, point));
            uphill_backtrack = Some((point, expires));
        }
        if let Some(mut detour) = uphill_detour.take()
            && uphill_climb.is_none() && uphill_backtrack.is_none()
            && escape.is_none() && precontact.is_none() && !entered && !exited
            && sample.tick < detour.expires && player.pos.distance_squared(detour.point) > 4.0
        {
            if player.grounded {
                detour.first_step = detour.first_step.filter(|step| {
                    (0.15_f32.powi(2)..=2.25_f32.powi(2))
                        .contains(&player.pos.xy().distance_squared(step.xy()))
                });
            }
            local_goal = Some((LocalGoalSource::UphillDetour, detour.point));
            uphill_detour = Some(detour);
        }
        let surface_approach_available = !entered
            && final_destination == goal
            && local_goal.is_none()
            && glide.pending.is_none()
            && (player.grounded
                || cultist_approach.wall_climb.is_some()
                || cultist_approach.observed_leg.is_some()
                || cultist_approach.target.as_ref().is_some_and(|target| target.ascent.is_some()));
        if let Some(actual) = sample
            .player
            .filter(|actual| actual.uid == player.uid && actual.alive)
            && let Some(surface) = cultist_approach.aim(
                &mut game.client,
                actual,
                goal,
                &observed_surface_routes,
                opts.observed_descent_approach(&goal),
                &hazards,
                sample.tick,
                surface_approach_available,
                trace,
            )?
        {
            local_goal = Some((LocalGoalSource::CultistSurface(surface), surface));
        }
        let local_source = local_goal.map(|(source, _)| source);
        if last_local_source != local_source {
            trace.add(json!({"type":"native_local_goal_changed","server_tick":sample.tick,
                "previous_source":last_local_source.map(LocalGoalSource::name),
                "source":local_source.map(LocalGoalSource::name),
                "point":local_goal.map(|(_, point)| xyz(point)),
                "authoritative_position":sample.player.map(|actual| xyz(actual.pos))}))?;
            if (matches!(local_source, Some(LocalGoalSource::CultistSurface(_)))
                || matches!(last_local_source, Some(LocalGoalSource::CultistSurface(_))))
                && let Some(module) = &mut module
            {
                module.clear()?;
                trace.add(json!({"type":"strategy_module_cleared","tag":TAG,"server_tick":sample.tick,
                    "reason":"cultist_surface_target_changed"}))?;
            } else if (local_source == Some(LocalGoalSource::ObservedCultistCenter)
                || last_local_source == Some(LocalGoalSource::ObservedCultistCenter))
                && let Some(module) = &mut module
            {
                module.clear()?;
                trace.add(json!({"type":"strategy_module_cleared","tag":TAG,"server_tick":sample.tick,
                    "reason":"observed_cultist_center_changed"}))?;
            }
            last_local_source = local_source;
            local_progress = None;
        }
        if let Some((source, point)) = local_goal
            && glide.pending.is_none()
            && let Some(anchor) = source.optional_anchor(campfire)
            && let Some(actual) = sample
                .player
                .filter(|actual| actual.uid == player.uid && actual.alive)
        {
            let distance = actual.pos.distance(anchor);
            let progress = if let LocalGoalSource::Campfire(uid) = source {
                campfire_progress.entry(uid).or_insert((distance, sample.tick))
            } else {
                local_progress.get_or_insert((distance, sample.tick))
            };
            if progress.0 - distance >= 1.5 {
                *progress = (distance, sample.tick);
            }
            let quiet = sample.tick.saturating_sub(progress.1);
            if quiet >= 900 {
                match source {
                    LocalGoalSource::Campfire(uid) => {
                        checked_fires.insert(uid);
                        campfire_progress.remove(&uid);
                    }
                    LocalGoalSource::Cauldron(station) => {
                        attempted_cauldron_approaches.insert(station);
                        cauldron_approach = None;
                    }
                    LocalGoalSource::Supply(_) | LocalGoalSource::SupplyScout(_) => {
                        supply_search.reject(&mut attempts);
                    }
                    _ => {}
                }
                trace.add(json!({"type":"native_optional_local_goal_abandoned","server_tick":sample.tick,
                    "source":source.name(),"point":xyz(point),"candidate_position":xyz(anchor),
                    "campfire_uid":match source { LocalGoalSource::Campfire(uid) => Some(uid), _ => None },
                    "authoritative_position":xyz(actual.pos),"ticks_without_progress":quiet}))?;
                local_goal = None;
                last_local_source = None;
                local_progress = None;
                coarse_leg = None;
                gamer.waypoint = None;
                gamer.chaser = Chaser::default();
                gamer.candidate_id = 1;
                if let Some(module) = &mut module {
                    module.clear()?;
                    trace.add(json!({"type":"strategy_module_cleared","tag":TAG,"server_tick":sample.tick,
                        "reason":"optional_local_goal_abandoned","source":source.name()}))?;
                }
            }
        } else {
            local_progress = None;
        }
        let local_goal = local_goal.map(|(_, point)| point);
        let destination = if let Some(landing) = glide.directed_landing {
            landing.xy()
        } else if let Some(local) = local_goal {
            coarse_leg = None;
            local.xy()
        } else if !entered || exited {
            let leg = match planned_leg {
                Some(leg) => leg,
                None => observed_overland_leg(
                    &game.client,
                    opts,
                    &mut coarse_route,
                    player,
                    final_destination,
                    sample.tick,
                    &hazards,
                    &visible_hostile_costs,
                    preferred_elevation(final_destination),
                    trace,
                )?,
            };
            if coarse_leg != Some(leg) {
                coarse_leg = Some(leg);
                if let Some(module) = &mut module {
                    module.clear()?;
                    trace.add(
                        json!({"type":"strategy_module_cleared","tag":TAG,"server_tick":sample.tick,
                        "reason":"new_overland_leg","leg":[leg.x,leg.y]}),
                    )?;
                }
            }
            leg
        } else {
            cultist_center
        };
        let uphill = preferred_elevation(final_destination).is_some();
        let overland = if !same_floor && local_goal.is_none() && glide.directed_landing.is_none() {
            gamer.overland_waypoint(&game.client, player, destination, uphill)
        } else {
            None
        };
        let uphill_movement = uphill && local_source.is_none() && glide.pending.is_none()
            && player.grounded && sample.player.is_some_and(|actual| {
                actual.uid == player.uid && actual.alive && actual.grounded
                    && actual.pos.distance_squared(player.pos) <= 1.0
            });
        if uphill_movement {
            if uphill_footsteps.back().is_none_or(|point| point.distance_squared(player.pos) >= 1.0) {
                if uphill_footsteps.len() == 24 {
                    uphill_footsteps.pop_front();
                }
                uphill_footsteps.push_back(player.pos.with_z(player.pos.z.floor()));
            }
            let progress = uphill_progress.get_or_insert(UphillProgress {
                position: player.pos, since: sample.tick, last_retry: sample.tick,
            });
            if progress.position.distance_squared(player.pos) > 9.0 {
                *progress = UphillProgress { position: player.pos, since: sample.tick, last_retry: sample.tick };
            } else if sample.tick.saturating_sub(progress.since) >= 720 {
                let wall = observed_wall_contact(&game.client);
                let energy = stock_energy(&game.client);
                if attempted_uphill_footholds.len() < 16
                    && let Some(climb) = CultistWallClimb::from_contact(&game.client, player, destination, sample.tick)
                    && attempted_uphill_footholds.insert(climb.landing.map(|value| value.floor() as i32))
                {
                    trace.add(json!({"type":"native_uphill_wall_climb_selected","server_tick":sample.tick,
                        "position":xyz(player.pos),"point":xyz(climb.landing),"wall":[climb.wall.x,climb.wall.y],"energy":energy}))?;
                    uphill_climb = Some(climb);
                }
                if uphill_climb.is_none() && attempted_uphill_footholds.len() < 16
                    && !player.attacking && player.vel.xy().magnitude_squared() <= 4.0
                    && let Some(point) = uphill_footsteps.iter().rev().copied().find(|point| {
                        (1.2_f32.powi(2)..=2.25_f32.powi(2)).contains(&point.distance_squared(player.pos))
                            && !attempted_uphill_footholds.contains(&point.map(|value| value.floor() as i32))
                            && verified_uphill_step(&game.client, player, *point).is_some_and(|(_, jump)| !jump)
                    })
                {
                    attempted_uphill_footholds.insert(point.map(|value| value.floor() as i32));
                    uphill_backtrack = Some((point, sample.tick + 90));
                    trace.add(json!({"type":"native_uphill_backtrack_selected","server_tick":sample.tick,
                        "position":xyz(player.pos),"point":xyz(point)}))?;
                }
                if uphill_climb.is_none() && uphill_backtrack.is_none()
                    && attempted_uphill_footholds.len() < 16 && !player.attacking
                    && let Some(heading) = (destination - player.pos.xy()).try_normalized()
                {
                    let detour = connected_overland_foothold(
                        &game.client, player, heading, 12.0,
                        FootholdSearch::PlateauDetour(&attempted_uphill_footholds),
                    );
                    if let Some(point) = detour.target
                        && attempted_uphill_footholds.insert(point.map(|value| value.floor() as i32))
                    {
                        uphill_detour = Some(UphillDetour {
                            point,
                            first_step: detour.first_step,
                            expires: sample.tick + 360,
                        });
                        trace.add(json!({"type":"native_uphill_detour_selected","server_tick":sample.tick,
                            "position":xyz(player.pos),"verified_foothold":xyz(point),
                            "connected_first_step":detour.first_step.map(xyz)}))?;
                    }
                }
                let blocked = if uphill_climb.is_none() {
                    coarse_route.reject_next_leg(player.pos.xy(), sample.tick)
                } else {
                    None
                };
                let reopened = if blocked.is_none() && uphill_climb.is_none() {
                    coarse_route.retry_oldest_terrain_cell(sample.tick)
                } else {
                    None
                };
                trace.add(json!({"type":"native_uphill_progress_stalled","server_tick":sample.tick,
                    "position":xyz(player.pos),"blocked_chunk":blocked.map(|cell|[cell.x,cell.y]),
                    "stationary_ticks":sample.tick.saturating_sub(progress.since),
                    "reopened_chunk":reopened.map(|cell|[cell.x,cell.y]),
                    "wall":wall.map(|wall|[wall.x,wall.y]),"energy":energy}))?;
                coarse_leg = None;
                gamer.reroute();
                uphill_progress = None;
                if let Some(module) = &mut module {
                    module.clear()?;
                    trace.add(json!({"type":"strategy_module_cleared","tag":TAG,"server_tick":sample.tick,
                        "reason":"native_uphill_stationary"}))?;
                }
                game.tick(comp::ControllerInputs::default())?;
                elapsed += 1;
                continue;
            }
        } else {
            uphill_progress = None;
        }
        let (ground_seeds, visited_cells) = gamer.ground_probe;
        if let Some((position, true, connected)) = overland {
            trace.add(json!({"type":"native_route_waypoint","server_tick":sample.tick,
                "candidate_id":gamer.candidate_id,"position":xyz(position),"destination":[destination.x,destination.y],
                "loaded_connected":connected,"native_start_correction":!connected,"ground_seed_count":ground_seeds,
                "visited_cell_count":visited_cells,"uphill_preference":uphill,
                "lane_angle_deg":OVERLAND_LANES[gamer.candidate_id as usize - 1].0}))?;
        } else if local_goal.is_none()
            && overland.is_none()
            && glide.directed_landing.is_none()
            && sample.tick >= next_no_gain_report
        {
            next_no_gain_report = sample.tick + 150;
            trace.add(
                json!({"type":"native_route_no_reachable_gain","server_tick":sample.tick,
                "candidate_id":gamer.candidate_id,"position":xyz(player.pos),
                "grounded":player.grounded,"destination":[destination.x,destination.y],
                    "wall":observed_wall_contact(&game.client).map(|wall|[wall.x,wall.y]),
                "ground_seed_count":ground_seeds,"visited_cell_count":visited_cells}),
            )?;
        }
        if !entered
            && (final_destination == goal || bow_town == Some(final_destination))
            && !uphill
            && local_goal.is_none()
            && glide.try_launch(
                game,
                player,
                sample,
                final_destination,
                overland.map(|(point, _, connected)| (point, connected)),
                trace,
            )?
        {
            coarse_leg = None;
            gamer.waypoint = None;
            gamer.chaser = Chaser::default();
            if let Some(module) = &mut module {
                module.clear()?;
                trace.add(
                    json!({"type":"strategy_module_cleared","tag":TAG,"server_tick":sample.tick,
                    "reason":"native_glide_launch"}),
                )?;
            }
        }
        let glide_landing = glide.directed_landing;
        let destination = glide_landing.map_or(destination, |landing| landing.xy());
        let action_id = gamer.next_action;
        let distance = f64::from(glide_landing.or(local_goal).map_or_else(
            || player.pos.xy().distance(destination),
            |local| player.pos.distance(local),
        ));
        if let Some(module) = &mut module {
            let decision = module.sample(gamer.candidate_id, sample.tick, distance)?;
            route_calls += 1;
            trace.add(json!({"type":"strategy_decision","tag":TAG,"server_tick":sample.tick,"action_id":action_id,
                "candidate_id":gamer.candidate_id,"remaining_distance":distance,"result":decision.as_str()}))?;
            if decision != RouteDecision::Continue {
                let rejected = gamer.candidate_id;
                gamer.reroute();
                if decision == RouteDecision::Stalled {
                    match local_source {
                        Some(LocalGoalSource::CultistSurface(_)) => cultist_approach.chaser = Chaser::default(),
                        Some(LocalGoalSource::ObservedCultistCenter) => observed_center.chaser = Chaser::default(),
                        _ => {}
                    }
                }
                if entered && !exited && (!entrance_tier_locked || decision == RouteDecision::Stalled) {
                    exploration.reject();
                }
                if forage.is_some() {
                    supply_search.reject(&mut attempts);
                }
                if cauldron_approach.is_some_and(|(_, foot)| local_goal == Some(foot)) {
                    cauldron_approach = None;
                    next_cauldron_scan = sample.tick + 120;
                }
                if let Some(LocalGoalSource::RepairBench(bench)) = local_source {
                    attempted_repairs.insert((bench.x, bench.y, bench.z));
                    repair_approach = None;
                }
                if let Some(LocalGoalSource::Chest(chest)) = local_source {
                    attempted_chests.insert((chest.x, chest.y, chest.z));
                    chest_approach = None;
                }
                if escape.is_some() {
                    escape_route.reject();
                }
                if precontact.is_some() {
                    precontact_route.waypoint = None;
                    precontact_route.preferred_side *= -1.0;
                }
                trace.add(json!({"type":"route_candidate_rejected","tag":TAG,"server_tick":sample.tick,
                    "action_id":action_id,"rejected_candidate_id":rejected,"next_candidate_id":gamer.candidate_id,"reason":decision.as_str()}))?;
                let pause = if decision == RouteDecision::CoolingDown {
                    8
                } else {
                    2
                };
                let pause = pause.min(opts.ticks - elapsed);
                for _ in 0..pause {
                    glide.update(game, trace)?;
                    game.tick(comp::ControllerInputs::default())?;
                }
                elapsed += pause;
                continue;
            }
        }
        let recoverable_pose = local_source.is_none() && (uphill || in_dungeon)
            && !lower_cultist && glide.pending.is_none() && !player.grounded && player.vel.z.abs() <= 2.0
            && sample.player.is_some_and(|actual| {
                actual.uid == player.uid && actual.alive && !actual.grounded
                    && actual.pos.distance_squared(player.pos) <= 1.0
            });
        if recoverable_pose && player.vel.xy().magnitude_squared() <= 1.0 {
            let anchor = hovering_ground.get_or_insert((player.pos, sample.tick));
            if anchor.0.distance_squared(player.pos) > 1.0 {
                *anchor = (player.pos, sample.tick);
            }
        } else {
            hovering_ground = None;
        }
        if hovering_ground.is_some_and(|(_, since)| sample.tick.saturating_sub(since) >= 90)
            && attempted_uphill_footholds.len() < 16
            && healing_threat(&game.client, player).is_none()
            && let Some(climb) = CultistWallClimb::from_contact(&game.client, player, destination, sample.tick)
            && attempted_uphill_footholds.insert(climb.landing.map(|value| value.floor() as i32))
        {
            trace.add(json!({"type":"native_uphill_wall_climb_selected","server_tick":sample.tick,
                "source":"airborne_contact","position":xyz(player.pos),"point":xyz(climb.landing),
                "wall":[climb.wall.x,climb.wall.y],"energy":stock_energy(&game.client)}))?;
            uphill_climb = Some(climb);
            hovering_ground = None;
            game.tick(comp::ControllerInputs::default())?;
            elapsed += 1;
            continue;
        }
        let ground_recovery = if recoverable_pose && sample.tick >= next_ground_recovery
            && (overland.is_none() || hovering_ground.is_some_and(|(_, since)| sample.tick.saturating_sub(since) >= 45))
            && healing_threat(&game.client, player).is_none()
        {
            next_ground_recovery = sample.tick + 8;
            nearby_ground_recovery(&game.client, player, destination)
        } else {
            None
        };
        let target = local_goal.or(ground_recovery).or_else(|| overland.map(|(position, _, _)| position));
        let uphill_landing = uphill && local_source.is_none() && glide.pending.is_none()
            && !player.grounded && overland.is_some_and(|(point, _, _)| {
                point.z <= player.pos.z + 1.0 || player.vel.z >= 2.0
            })
            && sample.player.is_some_and(|actual| {
                actual.uid == player.uid && actual.alive && !actual.grounded
                    && actual.pos.distance_squared(player.pos) <= 1.0
            });
        let fixture_stance = target.filter(|point| {
            matches!(local_source, Some(LocalGoalSource::RepairBench(_) | LocalGoalSource::Chest(_)))
                && player.grounded && !player.attacking && player.pos.distance_squared(*point) <= 2.6_f32.powi(2)
                && sample.player.is_some_and(|actual| actual.uid == player.uid && actual.alive && actual.grounded
                    && actual.pos.distance_squared(player.pos) <= 1.0)
                && BodyClearance::own(&game.client).is_some_and(|body| {
                    body.supported_walk(&game.client.state().terrain(), player.pos, *point)
                })
        });
        let steer = glide_landing
            .map(|landing| landing.xy())
            .or_else(|| (exited && !player.grounded).then_some(final_destination));
        let surface = matches!(local_source, Some(LocalGoalSource::CultistSurface(_)));
        let observed_surface_step = surface && cultist_approach.observed_leg.is_some();
        let verified_ascent_step = surface && cultist_approach.target.as_ref()
            .is_some_and(|target| target.ascent.is_some());
        let connected_floor = entrance_passage && local_source == Some(LocalGoalSource::DungeonExploration)
            && !exploration.floor_steps.is_empty() && exploration.floor_recovery.is_none();
        if observed_surface_step && !player.grounded && player.vel.z >= -1.5
            && target.is_some_and(|point| point.distance_squared(player.pos) <= 2.4_f32.powi(2))
        {
            game.tick(comp::ControllerInputs::default())?;
            elapsed += 1;
            continue;
        }
        let center = local_source == Some(LocalGoalSource::ObservedCultistCenter);
        let overland_climb = local_source == Some(LocalGoalSource::UphillClimb);
        let climb = overland_climb || surface && cultist_approach.wall_climb.is_some();
        let backtrack = local_source == Some(LocalGoalSource::UphillBacktrack);
        let uphill_detour_step = local_source == Some(LocalGoalSource::UphillDetour);
        let command = if let Some(steer) = steer.or_else(|| ground_recovery.map(|point| point.xy()))
            .or_else(|| retreat_continuation.map(|point| point.xy()))
            .or_else(|| fixture_stance.map(|point| point.xy()))
        {
            (steer - player.pos.xy())
                .try_normalized()
                .map(|direction| gamer::Command {
                    size: size_of::<gamer::Command>() as u32,
                    kind: 1,
                    direction: [direction.x.into(), direction.y.into(), 0.0],
                    ..Default::default()
                })
        } else if backtrack {
            None
        } else if climb {
            let active = if overland_climb { uphill_climb.as_ref() } else { cultist_approach.wall_climb.as_ref() };
            active.and_then(|climb| climb.command(&game.client, player))
        } else if local_source == Some(LocalGoalSource::DungeonExploration)
            && let Some(recovery) = exploration.floor_recovery
        {
            (recovery.point.xy() - player.pos.xy()).try_normalized().map(|direction| gamer::Command {
                size: size_of::<gamer::Command>() as u32,
                kind: 1,
                direction: [direction.x.into(), direction.y.into(), 0.0],
                argument: u64::from(recovery.jump && player.grounded && sample.tick <= recovery.started_at + 6),
                ..Default::default()
            })
        } else {
            let chaser = if surface {
                &mut cultist_approach.chaser
            } else if center {
                &mut observed_center.chaser
            } else {
                &mut gamer.chaser
            };
            let require_native_route =
                surface || center || local_source == Some(LocalGoalSource::DungeonDescent)
                || (uphill && local_source.is_none() && overland.is_some() && !uphill_landing)
                || uphill_detour_step
                || (same_floor && local_source == Some(LocalGoalSource::DungeonExploration))
                || matches!(local_source, Some(LocalGoalSource::RepairBench(_)))
                || matches!(local_source, Some(LocalGoalSource::Chest(_)))
                || matches!(local_source, Some(LocalGoalSource::Hunter(_)))
                || (cultist_withdrawal && local_source == Some(LocalGoalSource::Escape));
            target.and_then(|target| {
                if local_source == Some(LocalGoalSource::DungeonPortal)
                    && let Some(input) = portal_approach_input(&game.client, player, target)
                {
                    return Some(input);
                }
                Gamer::terrain_move(chaser, &game.client, player, target, require_native_route, uphill_movement)
            })
        };
        let command = command.filter(|command| {
            if !cultist_withdrawal || local_source != Some(LocalGoalSource::Escape) || retreat_continuation.is_some() {
                return true;
            }
            let movement = Vec2::new(command.direction[0] as f32, command.direction[1] as f32);
            escape_route.disengaging
                .and_then(|uid| visible_navigation_actor(&game.client, player, uid, Some(24.0)))
                .is_some_and(|attacker| {
                    outward_bow_lane(player, attacker, movement)
                        && foothold(&game.client, player.pos.z, player.pos.xy() + movement * 2.4)
                            .is_some_and(|point| supported_cultist_withdrawal(&game.client, player.pos, point))
                })
        });
        let grounded_surface = surface && !climb && player.grounded && !player.attacking
            && player.vel.xy().magnitude_squared() <= 100.0
            && sample.player.is_some_and(|actual| {
                actual.uid == player.uid && actual.alive && actual.grounded
                    && actual.pos.distance_squared(player.pos) <= 1.0
            });
        let unhelpful_surface_target = target.filter(|point| {
            point.z >= player.pos.z - 1.0 && command.is_none_or(|command| {
                let offset = point.xy() - player.pos.xy();
                let direction = Vec2::new(command.direction[0] as f32, command.direction[1] as f32);
                offset.try_normalized().is_some_and(|heading| direction.dot(heading) < 0.25)
            })
        });
        let surface_step = if verified_ascent_step && grounded_surface {
            target.and_then(|point| verified_ascent_neighbor(&game.client, player, point))
        } else if observed_surface_step && grounded_surface {
            unhelpful_surface_target.filter(|point| point.distance_squared(player.pos) <= 10.0_f32.powi(2))
                .and_then(|point| recorded_footing_step(&game.client, player, point))
        } else {
            None
        };
        let observed_input = if grounded_surface && surface_step.is_none()
            && player.vel.xy().magnitude_squared() <= 16.0
        {
            target.and_then(|point| {
                opts.observed_ascent_inputs(&goal).iter().copied().enumerate()
                    .filter(|(index, input)| !attempted_observed_inputs.contains(index)
                        && (unhelpful_surface_target.is_some() || (observed_surface_step && !input.jump))
                        && input.from.distance_squared(player.pos) <= 6.0
                        && input.to.distance_squared(point) + 1.0 < player.pos.distance_squared(point)
                        && current_terrain_matches_input(&game.client, player, *input))
                    .min_by(|(_, left), (_, right)| {
                        left.from.distance_squared(player.pos).total_cmp(&right.from.distance_squared(player.pos))
                    })
            })
        } else {
            None
        };
        let dungeon_step = if connected_floor && player.grounded && !player.attacking
            && sample.player.is_some_and(|actual| {
                actual.uid == player.uid && actual.alive && actual.grounded
                    && actual.pos.distance_squared(player.pos) <= 1.0
            })
        {
            target.and_then(|point| verified_ascent_neighbor(&game.client, player, point))
        } else {
            None
        };
        let detour_step = if uphill_detour_step && player.grounded
            && player.vel.xy().magnitude_squared() <= 4.0
            && observed_input.is_none() && surface_step.is_none()
            && sample.player.is_some_and(|actual| {
                actual.uid == player.uid && actual.alive && actual.grounded
                    && actual.pos.distance_squared(player.pos) <= 1.0
            })
        {
            uphill_detour.as_ref().and_then(|detour| detour.first_step)
                .and_then(|step| verified_ascent_neighbor(&game.client, player, step))
        } else {
            None
        };
        let supported_step = if dungeon_step.is_some() {
            dungeon_step
        } else if uphill_detour_step && (command.is_none() || detour_step.is_some()) && player.grounded
            && player.vel.xy().magnitude_squared() <= 4.0
        {
            detour_step.or_else(|| target.and_then(|point| recorded_footing_step(&game.client, player, point)))
        } else if let Some((_, input)) = observed_input {
            input.direction.try_normalized().map(|direction| (direction, input.jump))
        } else if surface_step.is_some() {
            surface_step
        } else if backtrack && player.grounded && player.vel.xy().magnitude_squared() <= 4.0 {
            target.and_then(|point| verified_uphill_step(&game.client, player, point))
                .filter(|(_, jump)| !jump)
        } else if command.is_none() && uphill_movement && player.vel.xy().magnitude_squared() <= 4.0 {
            gamer.waypoint.and_then(|waypoint| waypoint.first_step)
                .and_then(|point| verified_ascent_neighbor(&game.client, player, point))
                .or_else(|| target.and_then(|point| (point.xy() - player.pos.xy()).try_normalized())
                .filter(|direction| {
                    let terrain = game.client.state().terrain();
                    let end = (player.pos.xy() + *direction * 2.8).with_z(player.pos.z.floor());
                    BodyClearance::own(&game.client).is_some_and(|body| {
                        cultist_drop_approach(&terrain, player.pos, end, body)
                    })
                }).map(|direction| (direction, false)))
        } else {
            None
        };
        let native_command = if surface_step.is_some() || observed_input.is_some()
            || dungeon_step.is_some() || detour_step.is_some()
        {
            None
        } else {
            command
        };
        let command = native_command.or_else(|| supported_step.map(|(direction, jump)| gamer::Command {
            size: size_of::<gamer::Command>() as u32,
            kind: 1,
            direction: [direction.x.into(), direction.y.into(), 0.0],
            argument: u64::from(jump),
            ..Default::default()
        }));
        let sprint_runway = if entrance_tier_locked && local_source == Some(LocalGoalSource::DungeonExploration)
            && dungeon_step.is_some_and(|(_, jump)| !jump) && !bypass_sneak.engaged()
            && game.recent_threat.is_some_and(|threat| sample.tick.saturating_sub(threat.tick) <= 90)
        {
            command.filter(|command| command.kind == 1 && command.argument == 0)
                .zip(sample.player).zip(portal_route)
                .and_then(|((command, actual), route)| {
                    let heading = Vec2::new(command.direction[0] as f32, command.direction[1] as f32);
                    entrance_sprint_runway(&game.client, player, actual, heading, &exploration.floor_steps,
                        route.entrance.position)
                })
        } else { None };
        let command = command.filter(|command| {
            let Some(tier) = committed_entrance_tier else {
                return true;
            };
            let heading = Vec2::new(command.direction[0] as f32, command.direction[1] as f32);
            let speed_limit = if command.argument == 1 { 1.2_f32 }
                else if sprint_runway.is_some() { 10.5 } else { 4.0 };
            let stable = |actor: Actor| {
                actor.grounded && (actor.pos.z - tier).abs() <= 8.0
                    && actor.vel.xy().magnitude_squared() <= speed_limit.powi(2)
                    && actor.vel.xy().dot(heading) >= -1.0
            };
            if !in_dungeon || sample.site != Some(cultist_site) || !stable(player)
                || !sample.player.is_some_and(|actual| {
                    actual.uid == player.uid && actual.alive && stable(actual)
                        && actual.pos.distance_squared(player.pos) <= 1.0
                })
            {
                return false;
            }
            match local_source {
                Some(LocalGoalSource::DungeonExploration) => {
                    dungeon_step.is_some() || exploration.floor_recovery.is_some()
                }
                Some(LocalGoalSource::DungeonPortal) => direct_portal_step == Some(*command),
                Some(LocalGoalSource::Escape) if command.argument == 0 => {
                    retreat_continuation.is_some() || supported_flat_withdrawal(
                        &game.client,
                        player.pos,
                        (player.pos.xy() + heading * 1.5).with_z(player.pos.z.floor()),
                    )
                }
                _ => false,
            }
        });
        let Some(command) = command else {
            if let Some(progress) = &mut uphill_progress
                && sample.tick.saturating_sub(progress.last_retry) >= 120
            {
                    trace.add(json!({"type":"native_uphill_route_rejected","server_tick":sample.tick,
                        "candidate_id":gamer.candidate_id,"destination":[destination.x,destination.y],
                        "position":xyz(player.pos),"target":target.map(xyz),"reason":"no_native_move_command"}))?;
                    gamer.reroute();
                    progress.last_retry = sample.tick;
                    if let Some(module) = &mut module {
                        module.clear()?;
                        trace.add(json!({"type":"strategy_module_cleared","tag":TAG,
                            "server_tick":sample.tick,"reason":"no_native_uphill_move_command"}))?;
                    }
            }
            let pause = (if entrance_tier_locked { 1 } else { 4 }).min(opts.ticks - elapsed);
            for _ in 0..pause {
                glide.update(game, trace)?;
                game.tick(comp::ControllerInputs::default())?;
            }
            elapsed += pause;
            continue;
        };
        if let Some((direction, jump)) = supported_step {
            let kind = if let Some((index, observed)) = observed_input {
                attempted_observed_inputs.insert(index);
                let event = if observed.jump { "native_observed_ascent_jump" } else { "native_observed_ascent_input" };
                trace.add(json!({"type":event,"server_tick":sample.tick,"action_id":action_id,
                    "position":xyz(player.pos),"observed_from":xyz(observed.from),
                    "observed_to":xyz(observed.to),"observed_ticks":observed.ticks}))?;
                if observed.jump { "native_uphill_supported_jump" } else { "native_observed_surface_short_step" }
            } else if dungeon_step.is_some() { "native_dungeon_floor_supported_step" }
            else if detour_step.is_some() { "native_uphill_detour_first_step" }
            else if surface_step.is_some() && observed_surface_step { "native_observed_surface_short_step" } else if backtrack {
                "native_uphill_backtrack_step"
            } else if jump {
                "native_uphill_supported_jump"
            } else { "native_uphill_level_step" };
            trace.add(json!({"type":kind,"server_tick":sample.tick,"action_id":action_id,
                "position":xyz(player.pos),"direction":[direction.x,direction.y]}))?;
        }
        if uphill_landing && ground_recovery.is_none() {
            trace.add(json!({"type":"native_uphill_landing_input","server_tick":sample.tick,"action_id":action_id,
                "position":xyz(player.pos),"target":target.map(xyz)}))?;
        }
        if let Some(point) = ground_recovery {
            trace.add(json!({"type":"native_ground_recovery_step","server_tick":sample.tick,"action_id":action_id,
                "position":xyz(player.pos),"target":xyz(point)}))?;
        }
        if let Some(point) = retreat_continuation {
            trace.add(json!({"type":"native_cultist_retreat_continued","server_tick":sample.tick,"action_id":action_id,
                "position":xyz(player.pos),"point":xyz(point),"attacker_uid":escape_route.disengaging,
                "covered_crossbow_step":covered_retreat}))?;
        }
        if let Some(point) = fixture_stance {
            trace.add(json!({"type":"native_fixture_stance_input","server_tick":sample.tick,"action_id":action_id,
                "position":xyz(player.pos),"point":xyz(point),"source":local_source.map(LocalGoalSource::name)}))?;
        }
        if let Some(runway) = sprint_runway {
            trace.add(json!({"type":"native_entrance_sprint_runway","server_tick":sample.tick,"action_id":action_id,
                "uid":player.uid,"position":xyz(player.pos),"runway":xyz(runway),
                "recent_attacker_uid":game.recent_threat.map(|threat| threat.attacker)}))?;
        }
        if local_source == Some(LocalGoalSource::DungeonExploration)
            && let Some(recovery) = exploration.floor_recovery
        {
            trace.add(json!({"type":"native_dungeon_floor_recovery_input","server_tick":sample.tick,"action_id":action_id,
                "position":xyz(player.pos),"target":xyz(recovery.point),"jump":command.argument == 1}))?;
        }
        core.frame(sample.tick, sample.simulation_ns)?;
        let mut view = observed(destination, player);
        view.home = xyz(home);
        core.observe(&mut view, sample.tick, sample.simulation_ns)?;
        let escape_enemy = escape.and(escape_route.disengaging)
            .filter(|_| !covered_retreat && !entrance_tier_locked).filter(|_| {
            let direction = Vec2::new(command.direction[0] as f32, command.direction[1] as f32);
            let landing = (player.pos.xy() + direction * 4.0).with_z(player.pos.z.floor());
            (!cultist_withdrawal && retreat_continuation.is_none())
                || supported_flat_withdrawal(&game.client, player.pos, landing)
        });
        let native_move_strength = if sprint_runway.is_some() {
            1.0
        } else if entrance_tier_locked {
            if command.argument == 1 { 0.28 } else { 0.48 }
        } else {
            1.0
        };
        let used = move_action(
            game,
            core,
            command,
            action_id,
            view.sequence,
            sample,
            (opts.ticks - elapsed).min(if entrance_tier_locked {
                if command.argument == 1 { 2 } else if sprint_runway.is_some() { 4 } else { 3 }
            } else if let Some((_, input)) = observed_input {
                input.ticks.min(if input.jump { 12 } else { 4 })
            } else { match supported_step {
                Some((_, false)) => 4,
                Some((_, true)) => 6,
                None if ground_recovery.is_some() => 4,
                None if covered_retreat => 4,
                None if retreat_continuation.is_some() => 6,
                None if fixture_stance.is_some() => 2,
                None if local_source == Some(LocalGoalSource::DungeonPortal) => 6,
                None if verified_ascent_step || connected_floor => 4,
                None if climb || uphill_landing || uphill_detour_step
                    || (same_floor && local_source == Some(LocalGoalSource::DungeonExploration)) => 6,
                None if observed_surface_step => target.map_or(8, |point| {
                    let remaining = point.distance_squared(player.pos);
                    if remaining <= 5.0_f32.powi(2) { 4 } else if remaining <= 12.0_f32.powi(2) { 6 } else { 10 }
                }),
                None => 12,
            }}),
            native_move_strength,
            None,
            &mut glide,
            sneak_enemy.filter(|_| bypass_sneak.engaged()),
            escape_enemy,
            &mut escape_roll,
            &mut moving_potion,
            trace,
        )?;
        if supported_step.is_some() {
            gamer.waypoint = None;
            gamer.chaser = Chaser::default();
        }
        if surface_step.is_some() || observed_input.is_some() {
            cultist_approach.chaser = Chaser::default();
        }
        if climb {
            let active = if overland_climb { &mut uphill_climb } else { &mut cultist_approach.wall_climb };
            if let Some(wall) = active {
                wall.jumped = true;
            }
        }
        gamer.next_action += 1;
        receipts += 1;
        elapsed += used;
        previous_host_tick = game.authority()?.tick;
    }
    if let Some(module) = module {
        module.close()?;
        trace.add(json!({"type":"strategy_module_closed","tag":TAG}))?;
    }
    Ok(
        json!({"stage":stage,"passed":stage == "returned_alive" && supplies > 0 && route_calls > 0,"elapsed_client_ticks":elapsed,"route_recovery_calls":route_calls,
        "movement_receipts":receipts,"supplies_acquired":supplies,"native_respawns":respawns,"native_goal_marker":format!("{:?}",MarkerKind::Cultist)}),
    )
}

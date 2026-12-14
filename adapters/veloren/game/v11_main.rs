//! Native singleplayer playthrough host for the four-layer Veloren trial.
use common::{
    character::CharacterId, clock::Clock, comp, map::MarkerKind, outcome::Outcome, uid::Uid,
};
use common::{
    comp::slot::{ArmorSlot, EquipSlot}, resources::Time,
    terrain::{SiteKindMeta, site::DungeonKindMeta}, vol::ReadVol,
};
use serde_json::{Value, json};
use server::{
    Input, Server,
    persistence::{
        DatabaseSettings, SqlLogMode, character_loader::CharacterUpdaterMessage,
        character_updater::CharacterUpdater,
    },
    state_ext::StateExt,
};
use specs::{Join, WorldExt};
use std::{
    env,
    fs::{self, File},
    io::{BufWriter, Read, Write},
    path::{Path, PathBuf},
    sync::{Arc, Mutex, mpsc},
    thread,
    time::{Duration, Instant, SystemTime, UNIX_EPOCH},
};
use vek::{Vec2, Vec3};
use veloren_client::{
    Client, ClientType, Credentials, StaticCredentialProvider, addr::ConnectionArgs,
};
use veloren_native_agent::{gamer, semantic};

#[path = "playthrough/equipment.rs"]
mod equipment;
#[path = "../../../sdk/strategy-modules/policies/game_behaviors.rs"]
mod game_behaviors;
#[path = "../../../sdk/strategy-modules/recorded-route/recorded_route.rs"]
mod recorded_route;
#[path = "../../../sdk/strategy-modules/barter-payment/barter_payment.rs"]
mod barter_payment;
#[cfg(test)]
#[path = "playthrough/policy_vectors_test.rs"]
mod policy_vectors_test;
#[path = "playthrough/overland.rs"]
mod overland;
#[path = "playthrough/progression.rs"]
mod progression;
#[path = "../../../sdk/teammate/src/support_tree.rs"]
mod teammate_support;
#[path = "playthrough/trade.rs"]
mod trade;

type Result<T> = std::result::Result<T, Box<dyn std::error::Error>>;
const DT: Duration = Duration::from_nanos(33_333_333);
const CHARACTER: &str = "Aster";
const ALTERNATE_CHARACTER: &str = "Linden";
const BOSS_TEST_TEAMMATE_CHARACTER: &str = "Rowan";
const BOSS_TEST_TEAMMATE_STOP_HP: f32 = 250.0;
const BOSS_TEST_BOW: &str = "common.items.weapons.bow.sagitta";
const BOSS_TEST_STAFF: &str = "common.items.weapons.staff.laevateinn";
const BOSS_STANDOFF_DISTANCE: f32 = 26.5;
const BOSS_STANDOFF_PAIR_DISTANCE: f32 = 40.0;
const STARTER: &str = "common.items.weapons.bow.starter";
const BOSS_TEST_SEED: u32 = 3_106_712_650;
const BOSS_TEST_SITE: [f32; 2] = [22_688.0, 23_392.0];
const BOSS_TEST_POSITION: [f32; 3] = [22_694.0, 23_398.0, 1_870.0];
const BOSS_TEST_DUNGEON: SiteKindMeta = SiteKindMeta::Dungeon(DungeonKindMeta::Cultist);
const BOSS_TEST_POTION: &str = "common.items.consumable.potion_big";
const BOSS_TEST_POTION_COUNT: u32 = 96;
const BOSS_TEST_CURRY: &str = "common.items.food.apple_mushroom_curry";
// The isolated combat candidate uses the original Sea Chapel Cardinal NPC armor.
const BOSS_TEST_EQUIPMENT: [(EquipSlot, &str); 13] = [
    (EquipSlot::ActiveMainhand, BOSS_TEST_BOW),
    (EquipSlot::Armor(ArmorSlot::Head), "common.items.armor.cardinal.mitre"),
    (EquipSlot::Armor(ArmorSlot::Shoulders), "common.items.armor.cardinal.shoulder"),
    (EquipSlot::Armor(ArmorSlot::Chest), "common.items.armor.cardinal.chest"),
    (EquipSlot::Armor(ArmorSlot::Hands), "common.items.armor.cardinal.hand"),
    (EquipSlot::Armor(ArmorSlot::Back), "common.items.armor.mail.orichalcum.back"),
    (EquipSlot::Armor(ArmorSlot::Belt), "common.items.armor.cardinal.belt"),
    (EquipSlot::Armor(ArmorSlot::Legs), "common.items.armor.cardinal.pants"),
    (EquipSlot::Armor(ArmorSlot::Feet), "common.items.armor.cardinal.foot"),
    (EquipSlot::Armor(ArmorSlot::Neck), "common.items.armor.misc.neck.abyssal_gorget"),
    (EquipSlot::Armor(ArmorSlot::Ring1), "common.items.armor.misc.ring.abyssal_ring"),
    (EquipSlot::Armor(ArmorSlot::Ring2), "common.items.armor.misc.ring.abyssal_ring"),
    (EquipSlot::Glider, "common.items.glider.basic_white"),
];

#[derive(Clone, Copy)]
struct ObservedAscentInput {
    from: Vec3<f32>,
    direction: Vec2<f32>,
    to: Vec3<f32>,
    ticks: u64,
    jump: bool,
}

struct Options {
    output: PathBuf,
    core: PathBuf,
    world: PathBuf,
    seed: u32,
    ticks: u64,
    pace: u32,
    hazards: Vec<Vec2<f32>>,
    target_progress: Vec<(Vec2<f32>, f32)>,
    observed_paths: Vec<ObservedPath>,
    observed_surfaces: Vec<(Vec2<f32>, Vec3<f32>)>,
    observed_descent_approaches: Vec<(Vec2<f32>, Vec3<f32>)>,
    observed_approaches: Vec<(Vec2<f32>, Vec<Vec3<f32>>)>,
    observed_alternative_approaches: Vec<(Vec2<f32>, Vec<Vec3<f32>>)>,
    observed_waypoints: Vec<(Vec2<f32>, Vec<Vec3<f32>>)>,
    observed_ascent_glides: Vec<(Vec2<f32>, Vec3<f32>, Vec3<f32>)>,
    observed_ascent_jumps: Vec<(Vec2<f32>, Vec<ObservedAscentInput>)>,
    observed_ascent_moves: Vec<(Vec2<f32>, Vec<ObservedAscentInput>)>,
    preparation_camps: Vec<Vec3<f32>>,
    preparation_completed: bool,
    resume: bool,
    boss_test_start: bool,
    boss_test_teammate: bool,
    fresh_character_near: Option<Vec2<f32>>,
    prepare_bow: bool,
    prepare_bow_town: Option<Vec2<f32>>,
    skip_town_restock: bool,
    replay_observed_path: bool,
    route: Option<progression::RouteOptions>,
}

struct ObservedPath {
    goal: Vec2<f32>,
    points: Vec<Vec2<f32>>,
    chunks: Vec<Vec2<i32>>,
}

impl Options {
    fn observed_chunks(&self, goal: &Vec2<f32>) -> &[Vec2<i32>] {
        self.observed_paths
            .iter()
            .find(|path| &path.goal == goal)
            .or_else(|| self.prepare_bow_town.and_then(|town| {
                self.observed_paths.iter().find(|path| path.goal == town)
            }))
            .map(|path| path.chunks.as_slice())
            .unwrap_or_default()
    }

    fn recorded_path(&self, goal: Vec2<f32>) -> &[Vec2<f32>] {
        self.observed_paths.iter()
            .find(|path| path.goal == goal)
            .map(|path| path.points.as_slice())
            .unwrap_or_default()
    }

    fn observed_surface(&self, goal: &Vec2<f32>) -> Option<Vec3<f32>> {
        self.observed_surfaces
            .iter()
            .find_map(|(target, point)| (target == goal).then_some(*point))
    }

    fn observed_descent_approach(&self, goal: &Vec2<f32>) -> Option<Vec3<f32>> {
        self.observed_descent_approaches.iter()
            .find_map(|(target, point)| (target == goal).then_some(*point))
    }

    fn observed_approach(&self, goal: &Vec2<f32>) -> &[Vec3<f32>] {
        self.observed_approaches
            .iter()
            .find_map(|(target, path)| (target == goal).then_some(path.as_slice()))
            .unwrap_or_default()
    }

    fn observed_surface_routes<'a>(&'a self, goal: &'a Vec2<f32>) -> impl Iterator<Item = &'a [Vec3<f32>]> {
        std::iter::once(self.observed_approach(goal)).chain(
            self.observed_alternative_approaches.iter()
                .filter_map(move |(target, path)| (target == goal).then_some(path.as_slice())),
        )
    }

    fn observed_waypoints(&self, goal: &Vec2<f32>) -> &[Vec3<f32>] {
        self.observed_waypoints.iter()
            .find_map(|(target, points)| (target == goal).then_some(points.as_slice()))
            .unwrap_or_default()
    }

    fn observed_ascent_glide(&self, goal: &Vec2<f32>) -> Option<(Vec3<f32>, Vec3<f32>)> {
        self.observed_ascent_glides.iter()
            .find_map(|(target, from, to)| (target == goal).then_some((*from, *to)))
    }

    fn observed_ascent_inputs(&self, goal: &Vec2<f32>) -> &[ObservedAscentInput] {
        self.observed_ascent_moves.iter().chain(&self.observed_ascent_jumps)
            .find_map(|(target, jumps)| (target == goal).then_some(jumps.as_slice()))
            .unwrap_or_default()
    }
}

fn options() -> Result<Options> {
    let mut args = env::args_os().skip(1);
    let mut options = Options {
        output: args.next().ok_or("session directory is required")?.into(),
        core: args.next().ok_or("core DLL is required")?.into(),
        world: args.next().ok_or("world directory is required")?.into(),
        seed: args
            .next()
            .ok_or("world seed is required")?
            .to_str()
            .ok_or("invalid seed")?
            .parse()?,
        ticks: args
            .next()
            .ok_or("tick limit is required")?
            .to_str()
            .ok_or("invalid tick limit")?
            .parse()?,
        pace: 1,
        hazards: Vec::new(),
        target_progress: Vec::new(),
        observed_paths: Vec::new(),
        observed_surfaces: Vec::new(),
        observed_descent_approaches: Vec::new(),
        observed_approaches: Vec::new(),
        observed_alternative_approaches: Vec::new(),
        observed_waypoints: Vec::new(),
        observed_ascent_glides: Vec::new(),
        observed_ascent_jumps: Vec::new(),
        observed_ascent_moves: Vec::new(),
        preparation_camps: Vec::new(),
        preparation_completed: false,
        resume: false,
        boss_test_start: false,
        boss_test_teammate: false,
        fresh_character_near: None,
        prepare_bow: false,
        prepare_bow_town: None,
        skip_town_restock: false,
        replay_observed_path: false,
        route: None,
    };
    while let Some(flag) = args.next() {
        match flag.to_str() {
            Some("--resume") if !options.resume => options.resume = true,
            Some("--boss-test-start") if !options.boss_test_start => options.boss_test_start = true,
            Some("--boss-test-teammate") if !options.boss_test_teammate => options.boss_test_teammate = true,
            Some("--prepare-bow") if !options.prepare_bow => options.prepare_bow = true,
            Some("--prepare-bow-at") if options.prepare_bow_town.is_none() => {
                let mut read_coordinate = || -> Result<f32> {
                    Ok(args.next().ok_or("--prepare-bow-at requires two map coordinates")?
                        .to_str().ok_or("invalid town coordinate")?.parse()?)
                };
                let town = Vec2::new(read_coordinate()?, read_coordinate()?);
                if !town.x.is_finite() || !town.y.is_finite() {
                    return Err("invalid town coordinates".into());
                }
                options.prepare_bow = true;
                options.prepare_bow_town = Some(town);
            }
            Some("--fresh-character-near") if options.fresh_character_near.is_none() => {
                let mut read_coordinate = || -> Result<f32> {
                    Ok(args.next().ok_or("--fresh-character-near requires two map coordinates")?
                        .to_str().ok_or("invalid Cultist Dungeon coordinate")?.parse()?)
                };
                let target = Vec2::new(read_coordinate()?, read_coordinate()?);
                if !target.x.is_finite() || !target.y.is_finite() {
                    return Err("invalid Cultist Dungeon coordinates".into());
                }
                options.fresh_character_near = Some(target);
            }
            Some("--skip-town-restock") if !options.skip_town_restock => options.skip_town_restock = true,
            Some("--replay-observed-path") if !options.replay_observed_path => options.replay_observed_path = true,
            Some("--pace") => {
                options.pace = args
                    .next()
                    .ok_or("--pace requires a wall-clock rate")?
                    .to_str()
                    .ok_or("invalid wall-clock rate")?
                    .parse()?;
            }
            Some("--hazards") => {
                let path = args.next().ok_or("--hazards requires a history file")?;
                let history: Value = serde_json::from_reader(File::open(path)?)?;
                if history["run_id"].as_str()
                    != env::var("VELOREN_PLAYTHROUGH_RUN_ID").ok().as_deref()
                {
                    return Err("native hazard history belongs to a different run".into());
                }
                let positions: Vec<[f32; 2]> =
                    serde_json::from_value(history["positions"].clone())?;
                if positions.len() > 64
                    || positions.iter().flatten().any(|value| !value.is_finite())
                {
                    return Err("invalid native hazard history".into());
                }
                options.hazards = positions.into_iter().map(Vec2::from).collect();
                if let Some(camps) = history.get("preparation_camps") {
                    let camps: Vec<[f32; 3]> = serde_json::from_value(camps.clone())?;
                    if camps.len() > 64 || camps.iter().flatten().any(|coordinate| !coordinate.is_finite()) {
                        return Err("invalid native preparation camp history".into());
                    }
                    options.preparation_camps = camps.into_iter().map(Vec3::from).collect();
                }
                if let Some(completed) = history.get("preparation_completed") {
                    options.preparation_completed = completed.as_bool().ok_or("invalid native preparation history")?;
                }
                if let Some(progress) = history.get("target_progress") {
                    let entries: Vec<([f32; 2], f32)> = serde_json::from_value(progress.clone())?;
                    if entries.len() > 16
                        || entries.iter().any(|(point, remaining)| {
                            point.iter().any(|coordinate| !coordinate.is_finite())
                                || !remaining.is_finite()
                                || *remaining < 0.0
                        })
                    {
                        return Err("invalid native target progress history".into());
                    }
                    options.target_progress = entries
                        .into_iter()
                        .map(|(point, remaining)| (Vec2::from(point), remaining))
                        .collect();
                }
                if let Some(paths) = history.get("observed_paths") {
                    let entries: Vec<([f32; 2], Vec<[f32; 2]>)> =
                        serde_json::from_value(paths.clone())?;
                    if entries.len() > 32
                        || entries.iter().any(|(target, path)| {
                            path.len() > 1024
                                || target
                                    .iter()
                                    .chain(path.iter().flatten())
                                    .any(|coordinate| !coordinate.is_finite())
                        })
                    {
                        return Err("invalid native observed path history".into());
                    }
                    options.observed_paths = entries
                        .into_iter()
                        .map(|(target, path)| {
                            let points: Vec<_> = path.into_iter().map(Vec2::from).collect();
                            let chunks = points.iter().copied().map(overland::chunk).collect();
                            ObservedPath { goal: Vec2::from(target), points, chunks }
                        })
                        .collect();
                }
                for (name, points) in [
                    ("observed_surfaces", &mut options.observed_surfaces),
                    ("observed_descent_approaches", &mut options.observed_descent_approaches),
                ] {
                    let Some(surfaces) = history.get(name) else { continue; };
                    let entries: Vec<([f32; 2], [f32; 3])> =
                        serde_json::from_value(surfaces.clone())?;
                    if entries.len() > 16
                        || entries.iter().any(|(target, point)| {
                            target
                                .iter()
                                .chain(point)
                                .any(|coordinate| !coordinate.is_finite())
                                || Vec2::<f32>::from(*target)
                                    .distance_squared(Vec3::<f32>::from(*point).xy())
                                    > 64.0_f32.powi(2)
                        })
                    {
                        return Err(format!("invalid native observation history: {name}").into());
                    }
                    *points = entries
                        .into_iter()
                        .map(|(target, point)| (Vec2::from(target), Vec3::from(point)))
                        .collect();
                }
                for (name, limit, radius, observation) in [
                    ("observed_approaches", 128, 320.0_f32, &mut options.observed_approaches),
                    ("observed_alternative_approaches", 128, 900.0_f32, &mut options.observed_alternative_approaches),
                    ("observed_waypoints", 16, 1_200.0_f32, &mut options.observed_waypoints),
                ] {
                    let Some(paths) = history.get(name) else { continue; };
                    let entries: Vec<([f32; 2], Vec<[f32; 3]>)> = serde_json::from_value(paths.clone())?;
                    if entries.len() > 16 || entries.iter().any(|(target, path)| {
                        path.len() > limit
                            || target.iter().chain(path.iter().flatten()).any(|value| !value.is_finite())
                            || path.iter().any(|point| {
                                Vec3::<f32>::from(*point).xy().distance_squared(Vec2::from(*target))
                                    > radius.powi(2)
                            })
                    }) {
                        return Err(format!("invalid native route history: {name}").into());
                    }
                    *observation = entries.into_iter().map(|(target, path)| {
                        (Vec2::from(target), path.into_iter().map(Vec3::from).collect())
                    }).collect();
                }
                if let Some(glides) = history.get("observed_ascent_glides") {
                    let entries: Vec<([f32; 2], [f32; 3], [f32; 3])> = serde_json::from_value(glides.clone())?;
                    if entries.len() > 16 || entries.iter().any(|(target, from, to)| {
                        let origin = Vec3::<f32>::from(*from);
                        let landing = Vec3::<f32>::from(*to);
                        target.iter().chain(from).chain(to).any(|value| !value.is_finite())
                            || !(12.0..=80.0).contains(&(origin.z - landing.z))
                            || !(8.0..=85.0).contains(&origin.xy().distance(landing.xy()))
                            || origin.xy().distance_squared(Vec2::from(*target)) > 320.0_f32.powi(2)
                    }) {
                        return Err("invalid native observed glide history".into());
                    }
                    options.observed_ascent_glides = entries.into_iter().map(|(target, from, to)| {
                        (Vec2::from(target), Vec3::from(from), Vec3::from(to))
                    }).collect();
                }
                if let Some(jumps) = history.get("observed_ascent_jumps") {
                    type JumpRecord = ([f32; 3], [f32; 2], [f32; 3], u64);
                    let entries: Vec<([f32; 2], Vec<JumpRecord>)> = serde_json::from_value(jumps.clone())?;
                    if entries.len() > 16 || entries.iter().any(|(target, jumps)| {
                        let goal = Vec2::from(*target);
                        target.iter().any(|coordinate| !coordinate.is_finite()) || jumps.len() > 512
                            || jumps.iter().any(|(from, direction, to, ticks)| {
                                let start = Vec3::<f32>::from(*from);
                                let delta = Vec3::<f32>::from(*to) - start;
                                let direction_vec = Vec2::<f32>::from(*direction);
                                from.iter().chain(direction).chain(to).any(|value| !value.is_finite())
                                    || !(6..=14).contains(ticks)
                                    || !(0.98..=1.02).contains(&direction_vec.magnitude())
                                    || !(0.5..=8.0).contains(&delta.z)
                                    || delta.xy().dot(direction_vec) < 0.15
                                    || !(0.2..=8.0).contains(&delta.xy().magnitude())
                                    || start.xy().distance_squared(goal) > 900.0_f32.powi(2)
                                    || (start + delta).xy().distance_squared(goal) > 900.0_f32.powi(2)
                            })
                    }) {
                        return Err("invalid native observed jump history".into());
                    }
                    options.observed_ascent_jumps = entries.into_iter().map(|(target, jumps)| {
                        (Vec2::from(target), jumps.into_iter().map(|(from, direction, to, ticks)| ObservedAscentInput {
                            from: Vec3::from(from), direction: Vec2::from(direction), to: Vec3::from(to), ticks,
                            jump: true,
                        }).collect())
                    }).collect();
                }
                if let Some(moves) = history.get("observed_ascent_moves") {
                    type MoveRecord = ([f32; 3], [f32; 2], [f32; 3], u64, bool);
                    let entries: Vec<([f32; 2], Vec<MoveRecord>)> = serde_json::from_value(moves.clone())?;
                    if entries.len() > 16 || entries.iter().any(|(target, moves)| {
                        let goal = Vec2::from(*target);
                        target.iter().any(|coordinate| !coordinate.is_finite()) || moves.len() > 800
                            || moves.iter().any(|(from, direction, to, ticks, _)| {
                                let start = Vec3::<f32>::from(*from);
                                let finish = Vec3::<f32>::from(*to);
                                let delta = finish - start;
                                let direction_vec = Vec2::<f32>::from(*direction);
                                from.iter().chain(direction).chain(to).any(|value| !value.is_finite())
                                    || !(4..=14).contains(ticks)
                                    || !(0.98..=1.02).contains(&direction_vec.magnitude())
                                    || delta.xy().dot(direction_vec) < 0.08
                                    || delta.xy().magnitude() > 8.0 || delta.z.abs() > 8.0
                                    || start.xy().distance_squared(goal) > 900.0_f32.powi(2)
                                    || finish.xy().distance_squared(goal) > 900.0_f32.powi(2)
                            })
                    }) {
                        return Err("invalid native observed movement history".into());
                    }
                    options.observed_ascent_moves = entries.into_iter().map(|(target, moves)| {
                        (Vec2::from(target), moves.into_iter().map(|(from, direction, to, ticks, jump)| ObservedAscentInput {
                            from: Vec3::from(from), direction: Vec2::from(direction), to: Vec3::from(to), ticks, jump,
                        }).collect())
                    }).collect();
                }
            }
            Some("--route") if options.route.is_none() => {
                options.route = Some(progression::RouteOptions {
                    java: args
                        .next()
                        .ok_or("--route requires the Java executable")?
                        .into(),
                    classes: args
                        .next()
                        .ok_or("--route requires the class directory")?
                        .into(),
                    taskpack: args.next().ok_or("--route requires the taskpack")?.into(),
                });
            }
            _ => return Err(format!("unexpected option: {}", flag.to_string_lossy()).into()),
        }
    }
    if options.ticks > 324_000 {
        return Err("one session can run for at most 324000 client ticks".into());
    }
    if !(1..=5).contains(&options.pace) {
        return Err("wall-clock rate must be between 1 and 5".into());
    }
    if options.fresh_character_near.is_some() && !options.resume {
        return Err("--fresh-character-near requires a resumed checkpoint copy".into());
    }
    if options.boss_test_start {
        if !options.resume || options.seed != BOSS_TEST_SEED || options.fresh_character_near.is_some() {
            return Err("--boss-test-start requires a dedicated fork of the original Trey Pit save".into());
        }
        options.prepare_bow = false;
        options.prepare_bow_town = None;
        options.skip_town_restock = true;
    }
    if options.boss_test_teammate && !options.boss_test_start {
        return Err("--boss-test-teammate requires the dedicated combat fixture".into());
    }
    Ok(options)
}

struct Trace(BufWriter<File>);

impl Trace {
    fn add(&mut self, record: Value) -> Result<()> {
        serde_json::to_writer(&mut self.0, &record)?;
        writeln!(self.0)?;
        self.0.flush()?;
        Ok(())
    }
}

fn write_json(path: &Path, record: &Value) -> Result<()> {
    let pending = path.with_extension("pending");
    let mut file = File::create_new(&pending)?;
    serde_json::to_writer_pretty(&mut file, record)?;
    writeln!(file)?;
    file.sync_all()?;
    drop(file);
    fs::rename(pending, path)?;
    Ok(())
}

struct WorldLease(PathBuf);

impl WorldLease {
    fn take(world: &Path) -> Result<Self> {
        let lock = world.join("playthrough-active.lock");
        let mut file = File::create_new(&lock)?;
        writeln!(file, "{}", std::process::id())?;
        Ok(Self(lock))
    }
}

impl Drop for WorldLease {
    fn drop(&mut self) {
        let _ = fs::remove_file(&self.0);
    }
}

fn fingerprint(path: &Path) -> Result<String> {
    let mut file = File::open(path)?;
    let mut buffer = [0u8; 65_536];
    let mut digest = 0xcbf29ce484222325_u64;
    loop {
        let read = file.read(&mut buffer)?;
        if read == 0 {
            return Ok(format!("{digest:016x}"));
        }
        for byte in &buffer[..read] {
            digest = (digest ^ u64::from(*byte)).wrapping_mul(0x100000001b3);
        }
    }
}

fn wal_fingerprint(path: &Path) -> Result<Option<String>> {
    match fs::metadata(path) {
        Ok(metadata) if metadata.len() == 0 => Ok(None),
        Ok(_) => fingerprint(path).map(Some),
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => Ok(None),
        Err(error) => Err(error.into()),
    }
}

#[derive(Clone, Copy, Debug)]
struct Actor {
    uid: u64,
    pos: Vec3<f32>,
    vel: Vec3<f32>,
    health: f32,
    alive: bool,
    grounded: bool,
    attacking: bool,
    wielding: bool,
}

#[derive(Clone, Copy)]
struct NativeThreat {
    attacker: u64,
    tick: u64,
    amount: f32,
    cause: Option<common::DamageSource>,
}

fn xyz(v: Vec3<f32>) -> [f64; 3] {
    [v.x.into(), v.y.into(), v.z.into()]
}

fn actor(ecs: &specs::World, entity: specs::Entity) -> Option<Actor> {
    let healths = ecs.read_storage::<comp::Health>();
    let states = ecs.read_storage::<comp::CharacterState>();
    let health = healths.get(entity)?;
    let state = states.get(entity)?;
    Some(Actor {
        uid: ecs.read_storage::<Uid>().get(entity)?.0.get(),
        pos: ecs.read_storage::<comp::Pos>().get(entity)?.0,
        vel: ecs.read_storage::<comp::Vel>().get(entity)?.0,
        health: health.current(),
        alive: !health.is_dead,
        grounded: ecs
            .read_storage::<comp::PhysicsState>()
            .get(entity)
            .is_some_and(|state| state.on_ground.is_some()),
        attacking: state.is_attack(),
        wielding: state.is_wield(),
    })
}

#[derive(Clone, Copy, Default)]
struct Authority {
    tick: u64,
    simulation_ns: u64,
    players: i64,
    player: Option<Actor>,
    waypoint: Option<Vec3<f32>>,
    bow: Option<equipment::BowProfile>,
    supplies: [u32; progression::SUPPLIES.len()],
    site: Option<common::terrain::SiteKindMeta>,
    mindflayer: Option<Actor>,
    portal: progression::PortalAuthority,
    teammate: Option<Actor>,
    teammate_site: Option<SiteKindMeta>,
    teammate_bow: Option<equipment::BowProfile>,
    lead_weapon: Option<&'static str>,
    lead_reserve_weapon: Option<&'static str>,
    teammate_weapon: Option<&'static str>,
    teammate_reserve_weapon: Option<&'static str>,
    lead_large_potions: Option<u32>,
    teammate_large_potions: Option<u32>,
    teammate_grouped: bool,
}

enum ServerControl {
    Select(u64),
    SelectTeammate(u64),
    StockBossTest(mpsc::SyncSender<std::result::Result<(), String>>),
    PlaceBossTest(mpsc::SyncSender<std::result::Result<(), String>>),
    PlaceBossTeammate(mpsc::SyncSender<std::result::Result<TeamPlacement, String>>),
    Stop(CharacterId, Option<CharacterId>),
}

struct TeamPlacement {
    teammate: Vec3<f32>,
    leader: Option<Vec3<f32>>,
    boss_uid: u64,
}

fn boss_test_player(server: &Server, selected: Option<u64>) -> Result<specs::Entity> {
    let uid = selected.ok_or("the combat fixture has no selected native player")?;
    let ecs = server.state().ecs();
    let entity = (&ecs.entities(), &ecs.read_storage::<Uid>(), &ecs.read_storage::<comp::Player>())
        .join().find(|(_, current, _)| current.0.get() == uid)
        .map(|(entity, _, _)| entity).ok_or("missing native player for combat fixture")?;
    if !actor(ecs, entity).is_some_and(|player| player.alive)
        || ecs.read_storage::<comp::InventoryUpdateBuffer>().get(entity).is_none()
    {
        return Err("combat fixture requires a living synchronized native player".into());
    }
    Ok(entity)
}

fn stock_fixture_weapon(ecs: &specs::World, entity: specs::Entity, slot: EquipSlot) -> Option<&'static str> {
    let inventories = ecs.read_storage::<comp::Inventory>();
    let item = inventories.get(entity)?.equipped(slot)?;
    match item.item_definition_id().itemdef_id()? {
        BOSS_TEST_BOW => Some(BOSS_TEST_BOW),
        BOSS_TEST_STAFF => Some(BOSS_TEST_STAFF),
        _ => None,
    }
}

fn stock_potion_count(inventory: &comp::Inventory) -> u32 {
    inventory.slots().filter_map(Option::as_ref)
        .filter(|item| item.item_definition_id().itemdef_id() == Some(BOSS_TEST_POTION))
        .map(|item| item.amount()).sum()
}

fn stock_boss_test_player(server: &Server, selected: Option<u64>, reserve_staff: bool) -> Result<()> {
    let entity = boss_test_player(server, selected)?;
    let ecs = server.state().ecs();
    let mut inventory = ecs.read_storage::<comp::Inventory>().get(entity).cloned()
        .ok_or("combat fixture has no native inventory")?;
    let time = Time(server.state().get_time());
    for (slot, definition) in BOSS_TEST_EQUIPMENT {
        let item = comp::Item::new_from_asset(definition)?;
        if !slot.can_hold(&item.kind()) {
            return Err(format!("stock item {definition} does not fit {slot:?}").into());
        }
        if let Some(old) = inventory.replace_loadout_item(slot, Some(item), time) {
            inventory.push(old).map_err(|_| "could not retain the displaced native equipment")?;
        }
    }
    let mut potion = comp::Item::new_from_asset(BOSS_TEST_POTION)?;
    potion.set_amount(BOSS_TEST_POTION_COUNT).map_err(|_| "invalid stock potion count")?;
    inventory.push(potion).map_err(|_| "could not fit the stock potions")?;
    if let Ok(curry) = comp::Item::new_from_asset(BOSS_TEST_CURRY) {
        let _ = inventory.push(curry);
    }
    if reserve_staff && let Ok(staff) = comp::Item::new_from_asset(BOSS_TEST_STAFF) {
        let slot = EquipSlot::InactiveMainhand;
        if slot.can_hold(&staff.kind()) {
            let mut with_reserve = inventory.clone();
            let displaced = with_reserve.replace_loadout_item(slot, Some(staff), time);
            if displaced.is_none_or(|item| with_reserve.push(item).is_ok()) {
                inventory = with_reserve;
            }
        }
    }
    *ecs.write_storage::<comp::Inventory>().get_mut(entity)
        .ok_or("native combat fixture inventory disappeared")? = inventory;
    ecs.write_storage::<comp::InventoryUpdateBuffer>().get_mut(entity)
        .ok_or("native combat fixture inventory sync disappeared")?
        .push(comp::InventoryUpdateEvent::Given);
    Ok(())
}

fn place_boss_test_player(server: &mut Server, selected: Option<u64>) -> Result<()> {
    let entity = boss_test_player(server, selected)?;
    server.state_mut().position_mut(entity, true, |position| {
        position.0 = Vec3::from(BOSS_TEST_POSITION);
    }).map_err(|error| format!("native combat fixture goto: {error:?}").into())
}

fn place_boss_test_teammate(
    server: &mut Server,
    selected: Option<u64>,
    selected_teammate: Option<u64>,
) -> Result<TeamPlacement> {
    let lead_entity = boss_test_player(server, selected)?;
    let mate = boss_test_player(server, selected_teammate)?;
    let state = server.state();
    let ecs = state.ecs();
    let lead = actor(ecs, lead_entity).filter(|lead| lead.grounded)
        .ok_or("the lead has no grounded arena placement")?;
    let boss = progression::nearby_mindflayer(ecs, lead.pos, 40.0)
        .filter(|boss| boss.alive && boss.health > BOSS_TEST_TEAMMATE_STOP_HP)
        .ok_or("the arena has no living native Mindflayer for teammate placement")?;
    let side = (boss.pos.xy() - lead.pos.xy()).try_normalized()
        .ok_or("cannot establish opposite arena sides")?;
    let across = Vec2::new(-side.y, side.x);
    let footprint = |entity| {
        let body = *ecs.read_storage::<comp::Body>().get(entity)?;
        let scale = ecs.read_storage::<comp::Scale>().get(entity).map_or(1.0, |scale| scale.0);
        Some((body.max_radius() * scale, (body.height() * scale).ceil() as i32))
    };
    let lead_body = footprint(lead_entity).ok_or("missing stock lead body")?;
    let mate_body = footprint(mate).ok_or("missing stock teammate body")?;
    let terrain = state.terrain();
    let foot_at = |point: Vec2<f32>, floor: i32, (radius, height): (f32, i32)| {
        let point = point.map(|axis| axis.floor() + 0.5);
        let base = point.map(|axis| (axis - radius).floor() as i32);
        let end = point.map(|axis| (axis + radius).floor() as i32);
        if !terrain.get_key(terrain.pos_key(point.map(|axis| axis.floor() as i32).with_z(floor)))
            .is_some_and(|chunk| chunk.meta().site() == Some(BOSS_TEST_DUNGEON))
        {
            return None;
        }
        let clear = (base.x..=end.x).all(|x| (base.y..=end.y).all(|y| {
            terrain.get(Vec3::new(x, y, floor - 1)).is_ok_and(|block| block.is_solid() && !block.is_liquid())
                && (floor..floor + height).all(|z| {
                    terrain.get(Vec3::new(x, y, z)).is_ok_and(|block| !block.is_solid() && !block.is_liquid())
                })
        }));
        clear.then_some(point.with_z(floor as f32 + 0.15))
    };
    let floor = boss.pos.z.floor() as i32;
    let standoff_feet = |heading: Vec2<f32>, body| {
        [33.0, 32.0, 31.0, 30.0, 29.0, 28.0, 27.0].into_iter().filter_map(|distance| {
            let point = boss.pos.xy() + heading * distance;
            [floor, floor + 1, floor - 1].into_iter().find_map(|floor| {
                let foot = foot_at(point, floor, body)?;
                if foot.xy().distance(boss.pos.xy()) < BOSS_STANDOFF_DISTANCE { return None; }
                let eye = foot + Vec3::unit_z() * 1.45;
                let target = boss.pos + Vec3::unit_z() * 1.45;
                let (distance, hit) = terrain.ray(eye, target).until(|block| block.is_solid())
                    .max_iter(160).cast();
                let visible = matches!(hit, Ok(None)) && distance >= eye.distance(target) - 0.02;
                Some((foot, visible))
            })
        }).collect::<Vec<_>>()
    };
    let pair_clearance = |leader: Vec3<f32>, teammate: Vec3<f32>| {
        leader.xy().distance_squared(boss.pos.xy()).min(teammate.xy().distance_squared(boss.pos.xy()))
    };
    let compare_pair = |(lead_a, mate_a, visible_a): &(Vec3<f32>, Vec3<f32>, u8),
                        (lead_b, mate_b, visible_b): &(Vec3<f32>, Vec3<f32>, u8)| {
            pair_clearance(*lead_a, *mate_a).total_cmp(&pair_clearance(*lead_b, *mate_b))
                .then_with(|| visible_a.cmp(visible_b))
                .then_with(|| lead_a.xy().distance_squared(mate_a.xy()).total_cmp(&lead_b.xy().distance_squared(mate_b.xy())))
    };
    let mut pair = None;
    for sample in -15..=15 {
        let (sin, cos) = (sample as f32 * 6.0).to_radians().sin_cos();
        let heading = side * cos + across * sin;
        let teammates = standoff_feet(heading, mate_body);
        for (leader, sees_boss) in standoff_feet(-heading, lead_body) {
            for &(teammate, mate_sees_boss) in &teammates {
                let candidate = (leader, teammate, u8::from(sees_boss) + u8::from(mate_sees_boss));
                if leader.xy().distance(teammate.xy()) >= BOSS_STANDOFF_PAIR_DISTANCE
                    && pair.as_ref().is_none_or(|current| compare_pair(&candidate, current).is_gt())
                {
                    pair = Some(candidate);
                }
            }
        }
    }
    let fallback = || [12.0, 14.0, 10.0].into_iter().find_map(|distance| {
        [0.0, 3.0, -3.0, 5.0, -5.0].into_iter().find_map(|lateral| {
            let point = boss.pos.xy() + side * distance + across * lateral;
            [floor, floor + 1, floor - 1].into_iter().find_map(|floor| foot_at(point, floor, mate_body))
        })
    });
    let placement = if let Some((leader, teammate, _)) = pair {
        TeamPlacement { teammate, leader: Some(leader), boss_uid: boss.uid }
    } else {
        TeamPlacement {
            teammate: fallback().ok_or("no stock teammate footprint found on the opposite loaded arena side")?,
            leader: None, boss_uid: boss.uid,
        }
    };
    drop(terrain);
    if let Some(point) = placement.leader {
        server.state_mut().position_mut(lead_entity, true, |position| { position.0 = point; })
            .map_err(|error| format!("native leader standoff fixture goto: {error:?}"))?;
    }
    server.state_mut().position_mut(mate, true, |position| { position.0 = placement.teammate; })
        .map_err(|error| format!("native teammate fixture goto: {error:?}"))?;
    Ok(placement)
}

fn flush_native_save(server: &Server, character: CharacterId, teammate: Option<CharacterId>) -> Result<()> {
    if server.number_of_players() != 0 {
        return Err("cannot close persistence before the native player logs out".into());
    }
    let mut updater = server.state().ecs().write_resource::<CharacterUpdater>();
    // ExitInGame queues a native save. The regular persistence scheduler can
    // otherwise leave the last logout in its queue until a later server tick.
    updater.batch_update(std::iter::empty());
    let deadline = Instant::now() + Duration::from_secs(20);
    loop {
        let replies = updater.messages().collect::<Vec<_>>();
        if updater.disconnect_all_clients_requested() {
            return Err("native database rejected the final save batch".into());
        }
        for reply in replies {
            if let CharacterUpdaterMessage::DatabaseBatchCompletion(id) = reply {
                updater.process_batch_completion(id);
            }
        }
        if !updater.has_pending_database_action(character)
            && teammate.is_none_or(|id| !updater.has_pending_database_action(id))
        {
            return Ok(());
        }
        if Instant::now() >= deadline {
            return Err("native database did not acknowledge the final save".into());
        }
        thread::sleep(DT);
    }
}

fn serve(
    world: PathBuf,
    seed: u32,
    resume: bool,
    with_teammate: bool,
    wall_interval: Duration,
    runtime: Arc<tokio::runtime::Runtime>,
    ready: mpsc::SyncSender<()>,
    control: mpsc::Receiver<ServerControl>,
    authority: Arc<Mutex<Authority>>,
    deaths_for_client: Arc<Mutex<Vec<Value>>>,
) -> Result<()> {
    let mut settings = server::Settings::singleplayer(&world);
    let map = world.join("map.bin");
    settings.map_file = Some(if resume {
        server::FileOpts::Load(map)
    } else {
        server::FileOpts::Save(map, server::GenOpts::default())
    });
    settings.world_seed = seed;
    settings.query_address = None;
    settings.max_players = if with_teammate { 2 } else { 1 };
    // Use the native single-player channel scoped to this process.
    settings.gameserver_protocols.clear();
    let mut server = Server::new(
        settings,
        server::EditableSettings::load(&world),
        DatabaseSettings {
            db_dir: world.join("saves"),
            sql_log_mode: SqlLogMode::Disabled,
        },
        &world,
        &|stage| println!("Veloren server: {stage:?}"),
        runtime,
    )
    .map_err(|e| format!("server init: {e:?}"))?;
    if !world.join("map.bin").is_file() {
        return Err("native world generation did not persist map.bin".into());
    }
    ready.send(())?;
    let mut clock = Clock::new(wall_interval);
    let mut tick = 0;
    let mut selected = None;
    let mut selected_teammate = None;
    let mut boss_test_stocked = false;
    let mut boss_test_placed = false;
    let mut boss_teammate_placed = false;
    loop {
        match control.try_recv() {
            Ok(ServerControl::Stop(character, teammate)) => {
                flush_native_save(&server, character, teammate)?;
                break;
            }
            Err(mpsc::TryRecvError::Disconnected) => break,
            Ok(ServerControl::Select(uid)) => selected = Some(uid),
            Ok(ServerControl::SelectTeammate(uid)) if with_teammate && Some(uid) != selected => {
                selected_teammate = Some(uid);
            }
            Ok(ServerControl::SelectTeammate(_)) => return Err("invalid stock teammate selection".into()),
            Ok(ServerControl::StockBossTest(reply)) => {
                let result = if boss_test_stocked {
                    Err("the native combat fixture was already stocked".to_owned())
                } else {
                    stock_boss_test_player(&server, selected, with_teammate).and_then(|()| {
                        if with_teammate { stock_boss_test_player(&server, selected_teammate, true) } else { Ok(()) }
                    }).map_err(|error| error.to_string())
                };
                boss_test_stocked |= result.is_ok();
                reply.send(result)?;
            }
            Ok(ServerControl::PlaceBossTeammate(reply)) => {
                let result = if !with_teammate || !boss_test_placed || boss_teammate_placed {
                    Err("teammate placement requires the grounded main fixture".to_owned())
                } else {
                    place_boss_test_teammate(&mut server, selected, selected_teammate)
                        .map_err(|error| error.to_string())
                };
                boss_teammate_placed |= result.is_ok();
                reply.send(result)?;
            }
            Ok(ServerControl::PlaceBossTest(reply)) => {
                let result = if !boss_test_stocked || boss_test_placed {
                    Err("the native combat fixture requires one placement after stocking".to_owned())
                } else {
                    place_boss_test_player(&mut server, selected).map_err(|error| error.to_string())
                };
                boss_test_placed |= result.is_ok();
                reply.send(result)?;
            }
            Err(mpsc::TryRecvError::Empty) => {}
        }
        clock.tick();
        let simulation_step = if wall_interval == DT {
            clock.game_dt()
        } else {
            DT
        };
        server
            .tick(Input::default(), simulation_step)
            .map_err(|e| format!("server tick: {e:?}"))?;
        tick += 1;
        let ecs = server.state().ecs();
        let find_player = |uid| {
            (&ecs.entities(), &ecs.read_storage::<Uid>())
                .join()
                .find(|(_, current)| current.0.get() == uid)
                .map(|(entity, _)| entity)
        };
        let player_entity = selected.and_then(find_player);
        let teammate_entity = selected_teammate.and_then(find_player);
        let player = player_entity.and_then(|entity| actor(ecs, entity));
        let teammate = teammate_entity.and_then(|entity| actor(ecs, entity));
        let waypoint = player_entity.and_then(|entity| {
            ecs.read_storage::<comp::Waypoint>()
                .get(entity)
                .map(comp::Waypoint::get_pos)
        });
        let bow = player_entity.and_then(|entity| equipment::equipped_bow(ecs, entity));
        let supplies = player_entity
            .map(|entity| progression::supply_counts(ecs, entity))
            .unwrap_or_default();
        let site_at = |player: Actor| {
            let terrain = server.state().terrain();
            let position = player.pos.map(|value| value.floor() as i32);
            terrain
                .get_key(terrain.pos_key(position))
                .and_then(|chunk| chunk.meta().site())
        };
        let teammate_grouped = player_entity.zip(teammate_entity).is_some_and(|(lead, mate)| {
            let groups = ecs.read_storage::<comp::Group>();
            groups.get(lead).zip(groups.get(mate)).is_some_and(|(a, b)| a == b)
        });
        let large_potions = |entity| with_teammate.then(|| {
            ecs.read_storage::<comp::Inventory>().get(entity).map(stock_potion_count)
        }).flatten();
        let mindflayer =
            player.and_then(|player| progression::nearby_mindflayer(ecs, player.pos, 40.0));
        let deaths = server::native_agent_playthrough::drain_deaths();
        for death in deaths {
            if Some(death.uid) == selected
                || Some(death.uid) == selected_teammate
                || death.mindflayer
                || selected.is_some_and(|uid| death.attacker == Some(uid))
                || selected_teammate.is_some_and(|uid| death.attacker == Some(uid))
            {
                let mut events = deaths_for_client
                    .lock()
                    .map_err(|_| "server death lock poisoned")?;
                events.push(
                    json!({"type":"server_death","server_tick":tick,"uid":death.uid,
                    "attacker":death.attacker,"mindflayer":death.mindflayer,"health":death.health,
                    "position":death.position}),
                );
            }
        }
        *authority
            .lock()
            .map_err(|_| "server authority lock poisoned")? = Authority {
            tick,
            simulation_ns: (server.state().get_time() * 1e9) as u64,
            players: server.number_of_players(),
            player,
            waypoint,
            bow,
            supplies,
            site: player.and_then(site_at),
            mindflayer,
            portal: player_entity.map(|entity| progression::observe_native_portal(ecs, entity)).unwrap_or_default(),
            teammate,
            teammate_site: teammate.and_then(site_at),
            teammate_bow: teammate_entity.and_then(|entity| equipment::equipped_bow(ecs, entity)),
            lead_weapon: player_entity.filter(|_| with_teammate)
                .and_then(|entity| stock_fixture_weapon(ecs, entity, EquipSlot::ActiveMainhand)),
            lead_reserve_weapon: player_entity.filter(|_| with_teammate)
                .and_then(|entity| stock_fixture_weapon(ecs, entity, EquipSlot::InactiveMainhand)),
            teammate_weapon: teammate_entity.and_then(|entity| stock_fixture_weapon(ecs, entity, EquipSlot::ActiveMainhand)),
            teammate_reserve_weapon: teammate_entity.and_then(|entity| stock_fixture_weapon(ecs, entity, EquipSlot::InactiveMainhand)),
            lead_large_potions: player_entity.and_then(large_potions),
            teammate_large_potions: teammate_entity.and_then(large_potions),
            teammate_grouped,
        };
        server.cleanup();
    }
    Ok(())
}

struct TeammateLease {
    id: u64,
    request: u64,
    tick: u64,
    target: Option<u64>,
    weapon: Option<&'static str>,
    direction: Vec2<f32>,
    origin: Vec3<f32>,
    health_before: f32,
    move_ticks: u8,
    firebomb_continued_ticks: u8,
    attacking: bool,
    released: bool,
}

struct StockWeaponSwap {
    tick: u64,
    from: &'static str,
    to: &'static str,
}

#[derive(Default)]
struct LeadStockWeapons {
    reserve_verified: bool,
    pending: Option<StockWeaponSwap>,
    next_swap_tick: u64,
    staff_hold_until_ns: u64,
}

fn teammate_move_finished(move_ticks: u8, alignment: f32, attack_ready: bool) -> bool {
    alignment < 0.5 || (move_ticks >= 4 && attack_ready) || move_ticks >= 6
}

#[test]
fn a_teammate_move_holds_its_supported_lane_before_switching_to_attack() {
    assert!(!teammate_move_finished(2, 1.0, true));
    assert!(!teammate_move_finished(4, 1.0, false));
    assert!(teammate_move_finished(4, 1.0, true));
    assert!(teammate_move_finished(6, 1.0, false));
    assert!(teammate_move_finished(1, 0.4, false));
}

struct BossTeammate {
    client: Client,
    character: Option<CharacterId>,
    core: Option<gamer::Host>,
    lease: Option<TeammateLease>,
    action: u64,
    last_tick: u64,
    fire_pressed: bool,
    dodge: Option<StockTeammateDodge>,
    next_dodge_tick: u64,
    heal_until: u64,
    next_heal_ns: u64,
    next_urgent_heal_ns: u64,
    focused_husk: Option<(u64, u64)>,
    reserve_verified: bool,
    weapon_swap: Option<StockWeaponSwap>,
    next_swap_tick: u64,
    staff_hold_until_ns: u64,
    events: Vec<Value>,
}

struct StockTeammateDodge {
    heading: Vec2<f32>,
    tick: u64,
    observed: bool,
}

impl BossTeammate {
    fn own(&self) -> Option<Actor> { actor(self.client.state().ecs(), self.client.entity()) }

    fn group_with(&self, leader: Uid) -> bool { self.client.group_members().contains_key(&leader) }

    fn stock_weapon(&self, slot: EquipSlot) -> Option<&'static str> {
        stock_fixture_weapon(self.client.state().ecs(), self.client.entity(), slot)
    }

    fn observe_weapon_swap(&mut self, sample: Authority, weapon: Option<&'static str>) {
        let Some(pending) = &self.weapon_swap else { return };
        if sample.tick <= pending.tick { return }
        let confirmed = weapon == Some(pending.to) && sample.teammate_reserve_weapon == Some(pending.from)
            && self.stock_weapon(EquipSlot::InactiveMainhand) == Some(pending.from);
        if confirmed || sample.tick.saturating_sub(pending.tick) >= 60 {
            if confirmed {
                self.staff_hold_until_ns = if pending.to == BOSS_TEST_STAFF {
                    sample.simulation_ns.saturating_add(5_500_000_000)
                } else { 0 };
            }
            self.events.push(json!({"type":"native_boss_teammate_weapon_swap_receipt","server_tick":sample.tick,
                "request_tick":pending.tick,"uid":sample.teammate.map(|own|own.uid),
                "from":pending.from,"to":pending.to,"confirmed":confirmed,"native_active_weapon":weapon,
                "staff_hold_until_simulation_ns":self.staff_hold_until_ns}));
            self.weapon_swap = None;
        }
    }

    fn start_lease(
        &mut self, sample: Authority, own: Actor, target: Option<u64>, inputs: &comp::ControllerInputs,
    ) -> Result<()> {
        let Some(core) = self.core.as_mut() else { return Ok(()) };
        let direction = inputs.move_dir.try_normalized().unwrap_or_else(Vec2::zero);
        let attack = target.and_then(|uid| {
            let ecs = self.client.state().ecs();
            let uid = Uid(std::num::NonZeroU64::new(uid)?);
            let entity = ecs.read_resource::<common::uid::IdMaps>().uid_entity(uid)?;
            actor(ecs, entity).filter(|target| target.alive)
        });
        if attack.is_none() && direction == Vec2::zero() { return Ok(()) }
        let mut view = gamer::View {
            size: size_of::<gamer::View>() as u32, version: 1, uid: own.uid,
            family: if attack.is_some() { 2 } else { 0 }, flags: if attack.is_some() { 9 } else { 1 },
            sequence: 0, target_uid: attack.map_or(0, |actor| actor.uid), slot: -1,
            item_count: 0, reserved: 0, position: xyz(own.pos), home: xyz(own.pos),
            goal: xyz(own.pos + direction.with_z(0.0)), target: attack.map_or([0.0; 3], |actor| xyz(actor.pos)),
            health: own.health.into(), target_health: attack.map_or(0.0, |actor| actor.health.into()),
        };
        let command = gamer::Command {
            size: size_of::<gamer::Command>() as u32, kind: if attack.is_some() { 2 } else { 1 },
            argument: attack.map_or(0, |actor| actor.uid),
            direction: if attack.is_some() { xyz(*inputs.look_dir) } else { xyz(direction.with_z(0.0)) },
            ..Default::default()
        };
        core.frame(sample.tick, sample.simulation_ns)?;
        if attack.is_some() {
            core.observe_playthrough_target(&mut view, sample.tick, sample.simulation_ns)?;
        } else {
            core.observe(&mut view, sample.tick, sample.simulation_ns)?;
        }
        self.action += 1;
        let packet = core.start(self.action, command)?;
        if !core.deliver(&packet)? { return Err("native teammate action wasn't admitted".into()) }
        self.last_tick = sample.tick;
        let weapon = attack.and(sample.teammate_weapon);
        self.lease = Some(TeammateLease {
            id: self.action, request: packet.packet.request_id, tick: sample.tick,
            target: attack.map(|actor| actor.uid), weapon, direction, origin: own.pos,
            health_before: own.health, move_ticks: 0, firebomb_continued_ticks: 0,
            attacking: false, released: false,
        });
        self.events.push(json!({"type":"native_boss_teammate_action_started","server_tick":sample.tick,
            "uid":own.uid,"action_id":self.action,"core_request_id":packet.packet.request_id,
            "target_uid":attack.map(|actor|actor.uid),"action":if attack.is_some(){"primary"}else{"move"},
            "boss_health":sample.mindflayer.map(|actor|actor.health),"position":xyz(own.pos),"weapon":weapon,
            "health_before":own.health}));
        Ok(())
    }

    fn finish_lease(&mut self, sample: Authority) -> Result<()> {
        let Some(lease) = self.lease.take() else { return Ok(()) };
        let core = self.core.as_mut().ok_or("native teammate action lost its core")?;
        let displacement = sample.teammate.map_or(0.0, |own| (own.pos - lease.origin).xy().dot(lease.direction));
        let confirmed = if lease.target.is_some() { lease.attacking } else { displacement >= 0.08 };
        core.frame(sample.tick, sample.simulation_ns)?;
        core.complete(sample.tick, sample.simulation_ns, confirmed)?;
        self.last_tick = sample.tick;
        self.events.push(json!({"type":"native_boss_teammate_action_receipt","server_tick":sample.tick,
            "uid":sample.teammate.map(|actor|actor.uid),"action_id":lease.id,"core_request_id":lease.request,
            "target_uid":lease.target,"weapon":lease.weapon,"confirmed":confirmed,"ranged_release_observed":lease.released,
            "forward_distance":displacement,"move_client_ticks":lease.move_ticks,
            "firebomb_continued_client_ticks":lease.firebomb_continued_ticks,
            "health_before":lease.health_before,"health_after":sample.teammate.map(|actor|actor.health),
            "alive":sample.teammate.map(|actor|actor.alive),"position":sample.teammate.map(|actor|xyz(actor.pos))}));
        Ok(())
    }

    fn step(&mut self, sample: Authority) -> Result<()> {
        let boss = sample.mindflayer.filter(|actor| actor.alive && actor.health > 0.0);
        let phase = sample.player.filter(|actor| actor.alive).zip(boss)
            .filter(|_| self.core.is_some() && sample.teammate_grouped && sample.teammate_site == Some(BOSS_TEST_DUNGEON));
        let weapon = self.stock_weapon(EquipSlot::ActiveMainhand).filter(|asset| Some(*asset) == sample.teammate_weapon);
        self.observe_weapon_swap(sample, weapon);
        let (mut inputs, mut blocked_target, prefer_staff) = phase.map_or_else(|| (Default::default(), None, false), |(lead, boss)| {
            progression::stock_teammate_decision(&self.client, boss, lead, sample.tick, self.focused_husk,
                weapon == Some(BOSS_TEST_STAFF), self.reserve_verified)
        });
        if let Some(dodge) = &mut self.dodge {
            let rolling = matches!(self.client.current::<comp::CharacterState>(), Some(comp::CharacterState::Roll(_)));
            if rolling && !dodge.observed {
                dodge.observed = true;
                self.events.push(json!({"type":"native_boss_teammate_dodge_observed","server_tick":sample.tick,
                    "request_tick":dodge.tick,"uid":sample.teammate.map(|own|own.uid),
                    "position":sample.teammate.map(|own|xyz(own.pos)),"health":sample.teammate.map(|own|own.health)}));
            }
            if !rolling && (dodge.observed || sample.tick >= dodge.tick + 5) {
                self.dodge = None;
            }
        }
        let roll_lane = if self.dodge.is_none() && sample.tick >= self.next_dodge_tick
            && sample.tick >= self.heal_until && self.weapon_swap.is_none()
        {
            phase.zip(sample.teammate.filter(|own| own.alive)).and_then(|((lead, boss), own)| {
                progression::stock_teammate_roll_lane(&self.client, own, lead, boss, inputs.move_dir)
            })
        } else { None };
        if let Some(heading) = self.dodge.as_ref().map(|dodge| dodge.heading).or(roll_lane) {
            inputs.move_dir = heading;
            blocked_target = None;
        }
        let dodging = self.dodge.is_some() || roll_lane.is_some();
        let can_attack = boss.is_some_and(|boss| boss.health > BOSS_TEST_TEAMMATE_STOP_HP);
        let heal_slot = phase.filter(|_| !dodging).and_then(|(_, boss)| {
            let own = sample.teammate.filter(|own| own.alive && own.grounded && own.health <= 74.0)?;
            let wait_until = if own.health <= 32.0 { self.next_urgent_heal_ns } else { self.next_heal_ns };
            if sample.tick < self.heal_until || sample.simulation_ns < wait_until { return None; }
            let (slot, quantity) = progression::large_potion_stock(&self.client)?;
            let room_to_heal = self.client.current::<comp::Health>().map_or(0.0, |native| native.maximum() - own.health);
            let stocked = quantity >= 12 && room_to_heal >= 20.0;
            slot.filter(|_| (own.health <= 64.0 || stocked)
                && progression::stock_teammate_heal_safe(&self.client, boss, &inputs))
        });
        let continuation = phase.filter(|_| !dodging && self.reserve_verified && can_attack && self.weapon_swap.is_none()
            && weapon == Some(BOSS_TEST_STAFF) && heal_slot.is_none() && sample.tick >= self.heal_until)
            .and_then(|(lead, boss)| {
                let local = self.own()?;
                let actual = sample.teammate.filter(|actor| {
                    actor.uid == local.uid && actor.alive && actor.grounded
                        && actor.pos.distance_squared(local.pos) <= 2.25
                })?;
                if !local.alive || !local.grounded { return None; }
                let lease = self.lease.as_ref().filter(|lease| {
                    lease.weapon == Some(BOSS_TEST_STAFF) && !lease.released
                        && sample.tick.saturating_sub(lease.tick) < 54
                })?;
                let target = lease.target.filter(|target| Some(*target) != blocked_target)?;
                let aim = progression::stock_firebomb_windup_aim(
                    &self.client, boss, Some(lead), target, sample.tick.saturating_sub(lease.tick),
                )?;
                Some((target, aim, actual.uid))
            });
        if let Some((target, aim, _)) = continuation {
            blocked_target = Some(target);
            inputs.look_dir = aim;
        }
        let staff_held = weapon == Some(BOSS_TEST_STAFF) && sample.simulation_ns < self.staff_hold_until_ns;
        let desired_weapon = if self.reserve_verified && can_attack && (prefer_staff || staff_held || continuation.is_some()) {
            BOSS_TEST_STAFF
        } else { BOSS_TEST_BOW };
        let target = blocked_target.filter(|_| heal_slot.is_none() && sample.tick >= self.heal_until
            && self.weapon_swap.is_none() && weapon == Some(desired_weapon) && can_attack);
        let ready = matches!(self.client.current::<comp::CharacterState>(),
            Some(comp::CharacterState::Idle(_) | comp::CharacterState::Wielding(_)));
        if let Some(lease) = &mut self.lease {
            if lease.target.is_some()
                && let Some(comp::CharacterState::BasicRanged(attack)) = self.client.current::<comp::CharacterState>()
            {
                lease.attacking = true;
                lease.released |= attack.exhausted;
            }
            let done = if lease.target.is_some() {
                lease.released || lease.target != target || sample.tick.saturating_sub(lease.tick) >= 54
            } else {
                teammate_move_finished(lease.move_ticks, inputs.move_dir.dot(lease.direction), ready && target.is_some())
            };
            if done && sample.tick > lease.tick { self.finish_lease(sample)?; }
        }
        if self.lease.is_none() && sample.tick > self.last_tick
            && let Some(own) = sample.teammate.filter(|own| own.alive)
            && self.own().is_some_and(|local| local.uid == own.uid && local.alive)
        {
            self.start_lease(sample, own, target.filter(|_| ready), &inputs)?;
        }
        let fire = self.lease.as_ref().is_some_and(|lease| {
            lease.target.is_some() && lease.target == target && lease.weapon == weapon && !lease.released
        });
        if fire && let Some((target, _, uid)) = continuation
            && let Some(lease) = self.lease.as_mut().filter(|lease| lease.target == Some(target))
        {
            if lease.firebomb_continued_ticks == 0 {
                let phase = match self.client.current::<comp::CharacterState>() {
                    Some(comp::CharacterState::BasicRanged(state)) => format!("{:?}", state.stage_section),
                    _ => "startup".into(),
                };
                self.events.push(json!({"type":"native_boss_teammate_firebomb_continued","server_tick":sample.tick,
                    "uid":uid,"action_id":lease.id,"core_request_id":lease.request,"target_uid":target,
                    "reason":"same_certified_native_firebomb","native_phase":phase}));
            }
            lease.firebomb_continued_ticks = lease.firebomb_continued_ticks.saturating_add(1);
        }
        let moving = self.lease.as_ref().is_some_and(|lease| {
            lease.target.is_none() && inputs.move_dir.dot(lease.direction) >= 0.5
        });
        if !fire && !moving {
            inputs.move_dir = Vec2::zero();
        }
        if moving && let Some(lease) = &mut self.lease {
            lease.move_ticks = lease.move_ticks.saturating_add(1);
        }
        let request_roll = moving && roll_lane.is_some();
        if let Some(heading) = roll_lane.filter(|_| request_roll) {
            self.client.handle_input(comp::InputKind::Roll, true, None, None);
            self.dodge = Some(StockTeammateDodge { heading, tick: sample.tick, observed: false });
            self.next_dodge_tick = sample.tick + 24;
            self.events.push(json!({"type":"native_boss_teammate_dodge_requested","server_tick":sample.tick,
                "uid":sample.teammate.map(|own|own.uid),"action_id":self.lease.as_ref().map(|lease|lease.id),
                "direction":[heading.x,heading.y]}));
        }
        if self.fire_pressed != fire {
            self.client.handle_input(comp::InputKind::Primary, fire, None, None);
            self.fire_pressed = fire;
        }
        if self.reserve_verified && !fire && !dodging && ready && heal_slot.is_none() && phase.is_some()
            && self.weapon_swap.is_none() && sample.tick >= self.next_swap_tick && sample.tick >= self.heal_until
            && self.lease.as_ref().is_none_or(|lease| lease.target.is_none())
            && let Some(from) = weapon.filter(|weapon| *weapon != desired_weapon)
            && sample.teammate_reserve_weapon == Some(desired_weapon)
            && self.stock_weapon(EquipSlot::InactiveMainhand) == Some(desired_weapon)
        {
            self.client.swap_loadout();
            self.weapon_swap = Some(StockWeaponSwap { tick: sample.tick, from, to: desired_weapon });
            self.next_swap_tick = sample.tick + 90;
            let summon_stage = boss.and_then(|boss| {
                let ecs = self.client.state().ecs();
                let uid = Uid(std::num::NonZeroU64::new(boss.uid)?);
                let entity = ecs.read_resource::<common::uid::IdMaps>().uid_entity(uid)?;
                let states = ecs.read_storage::<comp::CharacterState>();
                match states.get(entity) {
                    Some(comp::CharacterState::BasicSummon(summon)) => Some(format!("{:?}", summon.stage_section)),
                    _ => None,
                }
            });
            self.events.push(json!({"type":"native_boss_teammate_weapon_swap_requested","server_tick":sample.tick,
                "uid":sample.teammate.map(|own|own.uid),"from":from,"to":desired_weapon,"native_summon_stage":summon_stage}));
        }
        if !fire && moving && ready && let Some(slot) = heal_slot {
            self.client.use_slot(comp::slot::Slot::Inventory(slot));
            self.heal_until = sample.tick + 48;
            self.next_heal_ns = sample.simulation_ns.saturating_add(5_000_000_000);
            self.next_urgent_heal_ns = sample.simulation_ns.saturating_add(3_000_000_000);
            self.events.push(json!({"type":"native_boss_teammate_potion_requested","server_tick":sample.tick,
                "uid":sample.teammate.map(|mate|mate.uid),"definition":BOSS_TEST_POTION,
                "health":sample.teammate.map(|mate|mate.health)}));
        }
        let events = self.client.tick(inputs, DT);
        if request_roll {
            self.client.handle_input(comp::InputKind::Roll, false, None, None);
        }
        let events = events.map_err(|e| format!("native teammate tick: {e:?}"))?;
        self.client.cleanup();
        use common::comp::inventory::item::item_key::ItemKey;
        for event in events {
            match event {
                veloren_client::Event::Disconnect => return Err("native teammate disconnected".into()),
                veloren_client::Event::CharacterError(error) => return Err(format!("teammate: {error}").into()),
                veloren_client::Event::InventoryUpdated(updates) if updates.iter().any(|update| {
                    matches!(update, comp::InventoryUpdateEvent::Consumed(ItemKey::Simple(asset)) if asset == BOSS_TEST_POTION)
                }) => {
                    let stocked = progression::large_potion_stock(&self.client).is_some_and(|(_, quantity)| quantity >= 12);
                    let normal_delay = if stocked { 18_000_000_000 } else { 25_000_000_000 };
                    let urgent_delay = if stocked { 6_000_000_000 } else { 8_000_000_000 };
                    self.next_heal_ns = sample.simulation_ns.saturating_add(normal_delay);
                    self.next_urgent_heal_ns = sample.simulation_ns.saturating_add(urgent_delay);
                    self.events.push(json!({"type":"native_boss_teammate_potion_consumed","server_tick":sample.tick,
                        "uid":sample.teammate.map(|mate|mate.uid),"definition":BOSS_TEST_POTION}));
                }
                veloren_client::Event::Outcome(Outcome::HealthChange { info, .. })
                    if info.amount < 0.0 && self.client.uid() == Some(info.target) =>
                {
                    self.events.push(json!({"type":"native_boss_teammate_incoming_damage","server_tick":sample.tick,
                        "uid":info.target.0.get(),"attacker_uid":info.by.map(|source|source.uid().0.get()),
                        "amount":info.amount,"instance":info.instance,
                        "cause":info.cause.map(|cause|format!("{cause:?}"))}));
                }
                veloren_client::Event::Outcome(Outcome::HealthChange { info, .. })
                    if info.amount < 0.0 && self.client.uid().is_some_and(|own| info.by.map(|source| source.uid()) == Some(own))
                        && matches!(info.cause, Some(common::DamageSource::Attack(
                            common::combat::AttackSource::Projectile | common::combat::AttackSource::Explosion))) =>
                {
                    let event_type = if matches!(info.cause,
                        Some(common::DamageSource::Attack(common::combat::AttackSource::Explosion))) {
                        "native_boss_teammate_firebomb_damage"
                    } else { "native_boss_teammate_projectile_damage" };
                    self.events.push(json!({"type":event_type,"server_tick":sample.tick,
                        "uid":sample.teammate.map(|mate|mate.uid),"target_uid":info.target.0.get(),
                        "amount":info.amount,"instance":info.instance,"precise":info.precise,
                        "cause":info.cause.map(|cause|format!("{cause:?}"))}));
                }
                _ => {}
            }
        }
        Ok(())
    }
}

struct NativeGame {
    client: Client,
    teammate: Option<BossTeammate>,
    lead_weapons: LeadStockWeapons,
    clock: Clock,
    authority: Arc<Mutex<Authority>>,
    deaths: Arc<Mutex<Vec<Value>>>,
    recent_threat: Option<NativeThreat>,
    recent_projectile_hit: Option<NativeThreat>,
    recent_melee_hit: Option<NativeThreat>,
    observed_damage: Vec<Value>,
    last_death_position: Option<Vec2<f32>>,
    control: mpsc::SyncSender<ServerControl>,
    server: Option<thread::JoinHandle<std::result::Result<(), String>>>,
}

impl NativeGame {
    fn authority_after(&self, tick: u64) -> Result<Authority> {
        let deadline = Instant::now() + Duration::from_secs(3);
        loop {
            let sample = self.authority()?;
            if sample.tick > tick {
                return Ok(sample);
            }
            if self.server.as_ref().is_none_or(thread::JoinHandle::is_finished) {
                return Err("native server stopped before acknowledging input".into());
            }
            if Instant::now() >= deadline {
                return Err("no fresh authoritative tick after native input".into());
            }
            // The local server can lag briefly when multiple worlds share the CPU.
            thread::sleep(Duration::from_millis(2));
        }
    }

    fn connect(opts: &Options, alternate_profile: bool) -> Result<Self> {
        let runtime = Arc::new(
            tokio::runtime::Builder::new_multi_thread()
                .enable_all()
                .worker_threads(4)
                .build()?,
        );
        let (ready, started) = mpsc::sync_channel(1);
        let (control, receiver) = mpsc::sync_channel(2);
        let authority = Arc::new(Mutex::new(Authority::default()));
        let server_authority = authority.clone();
        let deaths = Arc::new(Mutex::new(Vec::new()));
        let server_deaths = deaths.clone();
        let server_runtime = runtime.clone();
        let world = opts.world.clone();
        let (seed, resume, with_teammate) = (opts.seed, opts.resume, opts.boss_test_teammate);
        let wall_interval = DT / opts.pace;
        let server = thread::Builder::new()
            .name("playthrough-server".into())
            .stack_size(8 * 1024 * 1024)
            .spawn(move || {
                serve(
                    world,
                    seed,
                    resume,
                    with_teammate,
                    wall_interval,
                    server_runtime,
                    ready,
                    receiver,
                    server_authority,
                    server_deaths,
                )
                .map_err(|e| {
                    eprintln!("Veloren server: {e}");
                    e.to_string()
                })
            })?;
        started.recv_timeout(Duration::from_secs(1800))?;
        let open_client = |profile: &str, directory: &str| {
            let provider = StaticCredentialProvider {
                credentials_by_auth: [(None, Credentials::Username(profile.into()))].into(),
            };
            runtime.block_on(Client::new(
                ConnectionArgs::Mpsc(14004),
                runtime.clone(),
                None,
                &provider,
                &|_| {},
                |_| {},
                opts.output.join(directory),
                ClientType::Game,
            )).map_err(|e| format!("local client connect: {e:?}"))
        };
        let local_profile = if alternate_profile { "playthrough-alt-local" } else { "playthrough-local" };
        let client = open_client(local_profile, "client")?;
        let teammate = with_teammate.then(|| {
            open_client("playthrough-mate-local", "teammate-client").map(|client| BossTeammate {
                client, character: None, core: None, lease: None, action: 0, last_tick: 0,
                fire_pressed: false, dodge: None, next_dodge_tick: 0,
                heal_until: 0, next_heal_ns: 0, next_urgent_heal_ns: 0,
                focused_husk: None, reserve_verified: false, weapon_swap: None, next_swap_tick: 0,
                staff_hold_until_ns: 0,
                events: Vec::new(),
            })
        }).transpose()?;
        Ok(Self {
            client,
            teammate,
            lead_weapons: LeadStockWeapons::default(),
            clock: Clock::new(wall_interval),
            authority,
            deaths,
            recent_threat: None,
            recent_projectile_hit: None,
            recent_melee_hit: None,
            observed_damage: Vec::new(),
            last_death_position: None,
            control,
            server: Some(server),
        })
    }

    fn set_boss_teammate_husk_focus(&mut self, focus: Option<(u64, u64)>) {
        if let Some(teammate) = &mut self.teammate { teammate.focused_husk = focus; }
    }

    fn boss_lead_staff_available(&self) -> bool {
        self.lead_weapons.reserve_verified
    }

    fn boss_lead_weapon(&self, sample: Authority) -> Option<&'static str> {
        stock_fixture_weapon(self.client.state().ecs(), self.client.entity(), EquipSlot::ActiveMainhand)
            .filter(|asset| Some(*asset) == sample.lead_weapon)
    }

    fn update_boss_lead_weapon(&mut self, sample: Authority, prefer_staff: bool, trace: &mut Trace) -> Result<bool> {
        if !self.boss_lead_staff_available() { return Ok(!prefer_staff); }
        let active = self.boss_lead_weapon(sample);
        let reserve = stock_fixture_weapon(self.client.state().ecs(), self.client.entity(), EquipSlot::InactiveMainhand)
            .filter(|asset| Some(*asset) == sample.lead_reserve_weapon);
        let player = self.player();
        let weapons = &mut self.lead_weapons;
        if let Some(pending) = &weapons.pending {
            let confirmed = sample.tick > pending.tick && active == Some(pending.to) && reserve == Some(pending.from);
            if !confirmed && sample.tick.saturating_sub(pending.tick) < 60 { return Ok(false); }
            if confirmed {
                weapons.staff_hold_until_ns = if pending.to == BOSS_TEST_STAFF {
                    sample.simulation_ns.saturating_add(5_500_000_000)
                } else { 0 };
            }
            trace.add(json!({"type":"native_boss_lead_weapon_swap_receipt","server_tick":sample.tick,
                "request_tick":pending.tick,"uid":sample.player.map(|own|own.uid),"from":pending.from,"to":pending.to,
                "confirmed":confirmed,"native_active_weapon":active,"staff_hold_until_simulation_ns":weapons.staff_hold_until_ns}))?;
            weapons.pending = None;
        }
        let requested = if prefer_staff { BOSS_TEST_STAFF } else { BOSS_TEST_BOW };
        if active == Some(requested) { return Ok(true); }
        if prefer_staff && !sample.mindflayer.is_some_and(|boss| boss.alive) { return Ok(false); }
        if !prefer_staff && active == Some(BOSS_TEST_STAFF) && sample.simulation_ns < weapons.staff_hold_until_ns {
            return Ok(false);
        }
        if sample.tick >= weapons.next_swap_tick && reserve == Some(requested)
            && let Some(from) = active
            && let Some((local, actual)) = player.zip(sample.player).filter(|(local, actual)| {
                local.uid == actual.uid && local.alive && actual.alive && local.grounded && actual.grounded
                    && local.pos.distance_squared(actual.pos) <= 2.25
            })
        {
            if matches!(self.client.current::<comp::CharacterState>(),
                Some(comp::CharacterState::Idle(_) | comp::CharacterState::Wielding(_)))
            {
                self.client.handle_input(comp::InputKind::Primary, false, None, None);
                self.client.swap_loadout();
                weapons.pending = Some(StockWeaponSwap { tick: sample.tick, from, to: requested });
                weapons.next_swap_tick = sample.tick + 90;
                trace.add(json!({"type":"native_boss_lead_weapon_swap_requested","server_tick":sample.tick,
                    "uid":local.uid,"from":from,"to":requested,"position":xyz(actual.pos)}))?;
            }
        }
        Ok(false)
    }

    fn tick(&mut self, inputs: comp::ControllerInputs) -> Result<Vec<veloren_client::Event>> {
        if self
            .server
            .as_ref()
            .is_none_or(thread::JoinHandle::is_finished)
        {
            return Err("native server stopped unexpectedly".into());
        }
        self.clock.tick();
        let events = self
            .client
            .tick(inputs, DT)
            .map_err(|e| format!("client tick: {e:?}"))?;
        self.client.cleanup();
        if self.teammate.is_some() {
            let sample = self.authority()?;
            self.teammate.as_mut().ok_or("native teammate disappeared")?.step(sample)?;
        }
        for event in &events {
            match event {
                veloren_client::Event::Disconnect => {
                    return Err("native client disconnected".into());
                }
                veloren_client::Event::CharacterError(e) => {
                    return Err(format!("character: {e}").into());
                }
                veloren_client::Event::Outcome(Outcome::HealthChange { info, .. })
                    if Some(info.target) == self.client.uid() && info.amount < 0.0 =>
                {
                    let observed_tick = self.authority()?.tick;
                    let attacker = info.by.map(|source| source.uid());
                    let attacker_body = attacker.and_then(|attacker| {
                        let ecs = self.client.state().ecs();
                        let ids = ecs.read_storage::<Uid>();
                        let bodies = ecs.read_storage::<comp::Body>();
                        (&ids, &bodies)
                            .join()
                            .find(|(uid, _)| **uid == attacker)
                            .map(|(_, body)| format!("{body:?}"))
                    });
                    self.observed_damage.push(json!({"type":"native_own_damage",
                        "observed_server_tick":observed_tick,"uid":info.target.0.get(),
                        "attacker_uid":attacker.map(|uid|uid.0.get()),"visible_attacker_body":attacker_body,
                        "cause":info.cause.map(|cause|format!("{cause:?}")),"amount":info.amount}));
                    if let Some(attacker) = attacker.filter(|uid| *uid != info.target) {
                        let threat = NativeThreat {
                            attacker: attacker.0.get(),
                            tick: observed_tick,
                            amount: info.amount,
                            cause: info.cause,
                        };
                        self.recent_threat = Some(threat);
                        match info.cause {
                            Some(common::DamageSource::Attack(common::combat::AttackSource::Projectile)) => {
                                self.recent_projectile_hit = Some(threat);
                            }
                            Some(common::DamageSource::Attack(common::combat::AttackSource::Melee)) => {
                                self.recent_melee_hit = Some(threat);
                            }
                            _ => {}
                        }
                    }
                }
                veloren_client::Event::Outcome(Outcome::HealthChange { info, .. }) if self.teammate.is_some() => {
                    let sample = self.authority()?;
                    let source = info.by.map(|source| source.uid());
                    if let Some(boss) = sample.mindflayer
                        && source.is_some_and(|uid| uid.0.get() == boss.uid)
                    {
                        if info.amount > 0.0 && info.target.0.get() == boss.uid {
                            self.observed_damage.push(json!({"type":"native_boss_self_heal_observed",
                                "observed_server_tick":sample.tick,"boss_uid":boss.uid,"amount":info.amount,
                                "instance":info.instance}));
                        } else if info.amount < 0.0 {
                            let ecs = self.client.state().ecs();
                            let entity = ecs.read_resource::<common::uid::IdMaps>().uid_entity(info.target);
                            let is_husk = entity.is_some_and(|entity| {
                                matches!(ecs.read_storage::<comp::Alignment>().get(entity),
                                    Some(comp::Alignment::Owned(owner)) if owner.0.get() == boss.uid)
                                    && matches!(ecs.read_storage::<comp::Body>().get(entity),
                                        Some(comp::Body::BipedSmall(body))
                                            if body.species == comp::body::biped_small::Species::Husk)
                            });
                            if is_husk {
                                self.observed_damage.push(json!({"type":"native_boss_owned_husk_damage_observed",
                                    "observed_server_tick":sample.tick,"boss_uid":boss.uid,
                                    "husk_uid":info.target.0.get(),"amount":info.amount,
                                    "cause":info.cause.map(|cause| format!("{cause:?}")),"instance":info.instance}));
                            }
                        }
                    }
                }
                _ => {}
            }
        }
        Ok(events)
    }

    fn until(&mut self, description: &str, predicate: impl Fn(&Self) -> bool) -> Result<()> {
        let deadline = Instant::now() + Duration::from_secs(120);
        while !predicate(self) {
            if Instant::now() >= deadline {
                return Err(format!("timed out waiting for {description}").into());
            }
            self.tick(comp::ControllerInputs::default())?;
        }
        Ok(())
    }

    fn spawn(
        &mut self,
        expected: Option<i64>,
        fresh_near: Option<Vec2<f32>>,
        trace: &mut Trace,
    ) -> Result<i64> {
        self.client.load_character_list();
        self.until("native character list", |game| {
            !game.client.character_list().loading
        })?;
        let count = self.client.character_list().characters.len();
        trace.add(
            json!({"type":"native_character_list","count":count,"expected_character_id":expected}),
        )?;
        if let Some(expected_id) = expected {
            if count != 1
                || self.client.character_list().characters[0]
                    .character
                    .id
                    .map(|id| id.0)
                    != Some(expected_id)
            {
                return Err("existing native character does not match the recorded save".into());
            }
        } else {
            if count != 0 {
                return Err("local profile already contains a character".into());
            }
            let body = comp::body::humanoid::Body::iter()
                .find(|body| body.species == comp::body::humanoid::Species::Human)
                .ok_or("missing native Human body")?;
            let available_sites = self.client.possible_starting_sites();
            let (alias, site, selection) = if let Some(target) = fresh_near {
                let site = available_sites.iter().copied()
                    .filter_map(|id| self.client.sites().get(&id).map(|site| (id, site.marker.wpos)))
                    .min_by(|(_, left), (_, right)| {
                        left.distance_squared(target).total_cmp(&right.distance_squared(target))
                    })
                    .map(|(id, _)| id)
                    .ok_or("the native character menu has no known starting site")?;
                (ALTERNATE_CHARACTER, Some(site), "closest native menu option")
            } else {
                (CHARACTER, available_sites.first().copied(), "first native menu option")
            };
            let start_marker = site.and_then(|id| self.client.sites().get(&id)).map(|site| &site.marker);
            trace.add(json!({"type":"create_native_character","starter":STARTER,"starting_site":start_marker,
                "site_selection":selection,"target":fresh_near.map(|goal| [goal.x, goal.y])}))?;
            self.client.create_character(
                alias.into(),
                Some(STARTER.into()),
                None,
                comp::Body::Humanoid(body),
                false,
                site,
            );
            self.until("native character creation", |game| {
                !game.client.character_list().loading
            })?;
        }
        let id = self
            .client
            .character_list()
            .characters
            .first()
            .and_then(|record| record.character.id)
            .ok_or("missing native CharacterId")?;
        self.client.request_character(
            id,
            common::ViewDistances {
                terrain: 6,
                entity: 6,
            },
        );
        self.until("native character spawn", |game| {
            game.client.presence().is_some()
                && game.player().is_some()
                && game.client.current_chunk().is_some()
        })?;
        let uid = self.player().ok_or("spawned client actor missing")?.uid;
        self.control.send(ServerControl::Select(uid))?;
        self.until("authoritative player registration", |game| {
            game.authority
                .lock()
                .ok()
                .and_then(|state| state.player)
                .is_some_and(|actor| actor.uid == uid)
        })?;
        Ok(id.0)
    }

    fn spawn_boss_teammate(&mut self, trace: &mut Trace) -> Result<()> {
        let Some(mate) = self.teammate.as_mut() else { return Ok(()) };
        mate.client.load_character_list();
        self.until("native teammate character list", |game| game.teammate.as_ref()
            .is_some_and(|mate| !mate.client.character_list().loading))?;
        let mate = self.teammate.as_mut().ok_or("native teammate disappeared")?;
        if !mate.client.character_list().characters.is_empty() {
            return Err("the dedicated teammate profile must start empty".into());
        }
        let body = comp::body::humanoid::Body::iter()
            .find(|body| body.species == comp::body::humanoid::Species::Human)
            .ok_or("missing stock teammate Human body")?;
        let site = mate.client.possible_starting_sites().first().copied();
        mate.client.create_character(BOSS_TEST_TEAMMATE_CHARACTER.into(), Some(STARTER.into()),
            None, comp::Body::Humanoid(body), false, site);
        self.until("native teammate creation", |game| game.teammate.as_ref().is_some_and(|mate| {
            !mate.client.character_list().loading && mate.client.character_list().characters.len() == 1
        }))?;
        let mate = self.teammate.as_mut().ok_or("native teammate disappeared")?;
        let id = mate.client.character_list().characters.first().and_then(|record| record.character.id)
            .ok_or("missing native teammate CharacterId")?;
        mate.character = Some(id);
        mate.client.request_character(id, common::ViewDistances { terrain: 6, entity: 6 });
        self.until("native teammate spawn", |game| game.teammate.as_ref().is_some_and(|mate| {
            mate.own().is_some() && mate.client.presence().is_some() && mate.client.current_chunk().is_some()
        }))?;
        let leader = self.client.uid().ok_or("missing native lead UID")?;
        let uid = self.teammate.as_ref().and_then(|mate| mate.client.uid()).ok_or("missing native teammate UID")?;
        if uid == leader { return Err("native team UIDs must be distinct".into()) }
        self.control.send(ServerControl::SelectTeammate(uid.0.get()))?;
        self.client.send_invite(uid, comp::invite::InviteKind::Group);
        self.until("native teammate group invite", |game| game.teammate.as_ref()
            .and_then(|mate| mate.client.invite()).is_some_and(|(inviter, _, _, kind)| {
                inviter == leader && matches!(kind, comp::invite::InviteKind::Group)
            }))?;
        self.teammate.as_mut().ok_or("native teammate disappeared")?.client.accept_invite();
        self.until("two native grouped players", |game| game.client.group_members().contains_key(&uid)
            && game.teammate.as_ref().is_some_and(|mate| mate.group_with(leader))
            && game.authority().is_ok_and(|sample| sample.players == 2 && sample.teammate_grouped))?;
        trace.add(json!({"type":"native_boss_teammate_joined","server_tick":self.authority()?.tick,
            "uid":uid.0.get(),"character_id":id.0,"leader_uid":leader.0.get(),"group_verified":true}))
    }

    fn boss_test_potions(client: &Client) -> Option<u32> {
        let inventories = client.state().ecs().read_storage::<comp::Inventory>();
        let inventory = inventories.get(client.entity())?;
        if !BOSS_TEST_EQUIPMENT.iter().all(|(slot, definition)| {
            inventory.equipped(*slot).is_some_and(|item| {
                item.item_definition_id().itemdef_id() == Some(*definition)
            })
        }) {
            return None;
        }
        Some(stock_potion_count(inventory))
    }

    fn trace_team_preparation(
        &self, state: &str, placement: Option<&TeamPlacement>, error: Option<&str>, trace: &mut Trace,
    ) -> Result<()> {
        let Some(mate) = &self.teammate else { return Ok(()) };
        let sample = self.authority()?;
        let pose = |actor: Option<Actor>, site: Option<SiteKindMeta>| actor.map(|actor| {
            json!({"uid":actor.uid,"position":xyz(actor.pos),"alive":actor.alive,"grounded":actor.grounded,
                "site":site.map(|site|format!("{site:?}"))})
        });
        let client_potions = |client: &Client| {
            client.state().ecs().read_storage::<comp::Inventory>().get(client.entity()).map(stock_potion_count)
        };
        let client_grouped = self.client.uid().zip(mate.client.uid()).is_some_and(|(lead, other)| {
            self.client.group_members().contains_key(&other) && mate.group_with(lead)
        });
        trace.add(json!({"type":"native_boss_teammate_preparation_sample","server_tick":sample.tick,
            "state":state,"error":error,"players":sample.players,"native_group":sample.teammate_grouped,
            "client_group":client_grouped,
            "lead":{
                "authority":pose(sample.player,sample.site),"client":pose(self.player(),Some(self.client.current_site())),
                "preset":placement.and_then(|placement|placement.leader).map(xyz),
                "native_bow":sample.bow.map(equipment::BowProfile::record),
                "native_potions":sample.lead_large_potions,"client_potions":client_potions(&self.client)
            },
            "teammate":{
                "authority":pose(sample.teammate,sample.teammate_site),
                "client":pose(mate.own(),Some(mate.client.current_site())),
                "preset":placement.map(|placement|xyz(placement.teammate)),
                "native_bow":sample.teammate_bow.map(equipment::BowProfile::record),
                "native_active":sample.teammate_weapon,"client_active":mate.stock_weapon(EquipSlot::ActiveMainhand),
                "native_reserve":sample.teammate_reserve_weapon,"client_reserve":mate.stock_weapon(EquipSlot::InactiveMainhand),
                "native_potions":sample.teammate_large_potions,"client_potions":client_potions(&mate.client),
                "client_stock_kit_confirmed":Self::boss_test_potions(&mate.client).is_some()
            }}))
    }

    fn boss_test_curry_stock(&self) -> Option<(Option<comp::slot::InvSlotId>, u32)> {
        let inventories = self.client.state().ecs().read_storage::<comp::Inventory>();
        let inventory = inventories.get(self.client.entity())?;
        let mut stock = (None, 0);
        for (slot, item) in inventory.slots_with_id() {
            if let Some(item) = item.as_ref().filter(|item| {
                item.item_definition_id().itemdef_id() == Some(BOSS_TEST_CURRY)
            }) {
                stock.0.get_or_insert(slot);
                stock.1 += item.amount();
            }
        }
        Some(stock)
    }

    fn safe_boss_test_camp(&self, sample: Authority) -> Option<Actor> {
        let player = self.player().filter(|player| player.alive && player.grounded)?;
        let actual = sample.player.filter(|actual| {
            actual.uid == player.uid && actual.alive && actual.grounded
                && actual.pos.distance_squared(player.pos) <= 4.0
        })?;
        if !sample.waypoint.is_some_and(|waypoint| actual.pos.distance_squared(waypoint) <= 64.0)
            || sample.site == Some(BOSS_TEST_DUNGEON)
            || self.recent_threat.is_some_and(|threat| sample.tick.saturating_sub(threat.tick) <= 90)
        {
            return None;
        }
        let ecs = self.client.state().ecs();
        let nearby_hostile = (&ecs.read_storage::<comp::Alignment>(), &ecs.read_storage::<comp::Pos>(),
            &ecs.read_storage::<comp::Health>()).join().any(|(alignment, position, health)| {
                *alignment == comp::Alignment::Enemy && !health.is_dead
                    && position.0.distance_squared(player.pos) <= 18.0_f32.powi(2)
            });
        (!nearby_hostile).then_some(actual)
    }

    fn eat_boss_test_curry(&mut self, character_id: i64, trace: &mut Trace) -> Result<()> {
        use common::comp::inventory::item::item_key::ItemKey;

        let mut meal = None;
        for _ in 0..45 {
            let sample = self.authority()?;
            if let Some(player) = self.safe_boss_test_camp(sample)
                && let Some((Some(slot), quantity)) = self.boss_test_curry_stock()
                && matches!(self.client.current::<comp::CharacterState>(),
                    Some(comp::CharacterState::Idle(_) | comp::CharacterState::Wielding(_)))
            {
                meal = Some((sample, player, slot, quantity));
                break;
            }
            self.tick(comp::ControllerInputs::default())?;
        }
        let Some((start, player, slot, quantity_before)) = meal else {
            return trace.add(json!({"type":"native_boss_curry_receipt","server_tick":self.authority()?.tick,
                "character_id":character_id,
                "definition":BOSS_TEST_CURRY,"consumed":false,"reason":"no_safe_camp_with_stock_ready"}));
        };
        trace.add(json!({"type":"native_boss_curry_requested","server_tick":start.tick,
            "character_id":character_id,"uid":player.uid,"definition":BOSS_TEST_CURRY,
            "position":xyz(player.pos),"grounded":player.grounded,"quantity_before":quantity_before}))?;
        self.client.use_slot(comp::slot::Slot::Inventory(slot));
        let mut native_consumed = false;
        let mut reason = "meal_budget_elapsed";
        for _ in 0..240 {
            let events = self.tick(comp::ControllerInputs::default())?;
            native_consumed |= events.iter().any(|event| {
                matches!(event, veloren_client::Event::InventoryUpdated(updates) if updates.iter().any(|update| {
                    matches!(update, comp::InventoryUpdateEvent::Consumed(ItemKey::Simple(definition))
                        if definition == BOSS_TEST_CURRY)
                }))
            });
            if self.safe_boss_test_camp(self.authority()?).is_none() {
                reason = "camp_no_longer_safe";
                break;
            }
            if native_consumed && !matches!(self.client.current::<comp::CharacterState>(),
                Some(comp::CharacterState::UseItem(_)))
            {
                reason = "native_consumption_finished";
                break;
            }
        }
        let quantity_after = self.boss_test_curry_stock().map(|(_, quantity)| quantity);
        let consumed = native_consumed && quantity_after.is_some_and(|quantity| {
            quantity.checked_add(1) == Some(quantity_before)
        });
        let regeneration = self.client.current::<comp::Buffs>()
            .is_some_and(|buffs| buffs.contains(comp::BuffKind::Regeneration));
        trace.add(json!({"type":"native_boss_curry_receipt","server_tick":self.authority()?.tick,
            "character_id":character_id,"uid":player.uid,"definition":BOSS_TEST_CURRY,
            "native_consumption_event":native_consumed,"quantity_before":quantity_before,
            "quantity_after":quantity_after,"consumed":consumed,"regeneration_observed":regeneration,
            "reason":reason}))
    }

    fn prepare_boss_test(&mut self, character_id: i64, trace: &mut Trace) -> Result<()> {
        let uid = self.player().ok_or("combat fixture needs a native player")?.uid;
        let (reply, stocked) = mpsc::sync_channel(1);
        self.control.send(ServerControl::StockBossTest(reply))?;
        stocked.recv_timeout(Duration::from_secs(30))??;
        self.eat_boss_test_curry(character_id, trace)?;
        self.trace_team_preparation("camp_stock", None, None, trace)?;
        let (reply, placed) = mpsc::sync_channel(1);
        self.control.send(ServerControl::PlaceBossTest(reply))?;
        placed.recv_timeout(Duration::from_secs(30))??;
        let target = Vec3::from(BOSS_TEST_POSITION);
        let landed = |actor: Actor| {
            actor.uid == uid && actor.alive && actor.grounded && actor.pos.distance_squared(target) <= 16.0
        };
        self.until("stock combat fixture at the native boss gate arrival", |game| {
            game.client.current_site() == BOSS_TEST_DUNGEON
                && game.player().is_some_and(landed)
                && game.authority().is_ok_and(|sample| {
                    sample.site == Some(BOSS_TEST_DUNGEON) && sample.player.is_some_and(landed)
                        && sample.bow.is_some()
                })
                && Self::boss_test_potions(&game.client).is_some_and(|amount| amount >= BOSS_TEST_POTION_COUNT)
        })?;
        let sample = self.authority()?;
        let player = sample.player.filter(|player| landed(*player))
            .ok_or("combat fixture was lost before its native receipt")?;
        let bow = sample.bow.ok_or("stock combat fixture bow missing from authority")?;
        let potions = Self::boss_test_potions(&self.client).ok_or("stock combat fixture equipment missing from client")?;
        self.lead_weapons.reserve_verified = self.teammate.is_some()
            && sample.lead_weapon == Some(BOSS_TEST_BOW) && sample.lead_reserve_weapon == Some(BOSS_TEST_STAFF)
            && stock_fixture_weapon(self.client.state().ecs(), self.client.entity(), EquipSlot::InactiveMainhand) == Some(BOSS_TEST_STAFF);
        let mut prepared = json!({"type":"native_boss_test_prepared","server_tick":sample.tick,"uid":uid,
            "character_id":character_id,"preset_position":BOSS_TEST_POSITION,"position":xyz(player.pos),
            "alive":player.alive,"grounded":player.grounded,"kind":"Cultist",
            "equipped":BOSS_TEST_EQUIPMENT.map(|(_, definition)| definition),
            "potion":{"definition":BOSS_TEST_POTION,"amount":potions},"native_active_bow":bow.record(),
            "native_mindflayer":sample.mindflayer.map(|boss| json!({"uid":boss.uid,"health":boss.health,
                "alive":boss.alive,"position":xyz(boss.pos)}))});
        if self.lead_weapons.reserve_verified {
            prepared["reserve_staff"] = json!(BOSS_TEST_STAFF);
            prepared["reserve_staff_slot"] = json!("InactiveMainhand");
        }
        trace.add(prepared)
    }

    fn prepare_boss_teammate(
        &mut self, lead_character: i64, core_dll: &Path, instance: u64, generation: u64, trace: &mut Trace,
    ) -> Result<Option<CharacterId>> {
        let Some(mate) = self.teammate.as_ref() else { return Ok(None) };
        let id = mate.character.ok_or("native teammate has no saved CharacterId")?;
        let uid = mate.client.uid().ok_or("native teammate is missing its UID")?;
        let leader = self.client.uid().ok_or("native lead UID missing")?;
        if id.0 == lead_character { return Err("native team CharacterIds must be distinct".into()) }
        let (reply, placed) = mpsc::sync_channel(1);
        self.control.send(ServerControl::PlaceBossTeammate(reply))?;
        let placement = placed.recv_timeout(Duration::from_secs(30))??;
        let preset = placement.teammate;
        let landed = |actor: Actor| actor.uid == uid.0.get() && actor.alive && actor.grounded
            && actor.pos.distance_squared(preset) <= 16.0;
        let lead_landed = |actor: Actor| actor.uid == leader.0.get() && actor.alive && actor.grounded
            && placement.leader.is_some_and(|preset| actor.pos.distance_squared(preset) <= 16.0);
        let ready = self.until("native teammate grounded with stock gear on opposite arena side", |game| {
            game.teammate.as_ref().is_some_and(|mate| {
                mate.own().is_some_and(landed) && mate.group_with(leader)
                    && mate.client.current_site() == BOSS_TEST_DUNGEON
                    && Self::boss_test_potions(&mate.client).is_some_and(|stock| stock >= BOSS_TEST_POTION_COUNT)
            }) && game.authority().is_ok_and(|sample| {
                sample.teammate.is_some_and(landed) && sample.teammate_grouped
                    && sample.teammate_site == Some(BOSS_TEST_DUNGEON) && sample.teammate_bow.is_some()
                    && sample.teammate_weapon == Some(BOSS_TEST_BOW)
                    && (placement.leader.is_none() || (sample.player.is_some_and(lead_landed)
                        && sample.site == Some(BOSS_TEST_DUNGEON) && game.player().is_some_and(lead_landed)))
            })
        });
        if let Err(error) = ready {
            self.trace_team_preparation("arena_readiness_failed", Some(&placement), Some(&error.to_string()), trace)?;
            return Err(error);
        }
        let sample = self.authority()?;
        let actual = sample.teammate.filter(|mate| landed(*mate)).ok_or("native teammate lost its stance")?;
        let bow = sample.teammate_bow.ok_or("native teammate bow missing from authority")?;
        let reserve_verified = sample.teammate_reserve_weapon == Some(BOSS_TEST_STAFF)
            && self.teammate.as_ref().is_some_and(|mate| {
                mate.stock_weapon(EquipSlot::InactiveMainhand) == Some(BOSS_TEST_STAFF)
            });
        let mate_client = &self.teammate.as_ref().ok_or("native teammate disappeared")?.client;
        let mate_inventory = inventory(mate_client.state().ecs(), mate_client.entity())?;
        let mut prepared = json!({"type":"native_boss_teammate_prepared","server_tick":sample.tick,
            "uid":actual.uid,"character_id":id.0,"leader_uid":leader.0.get(),"leader_character_id":lead_character,
            "position":xyz(actual.pos),"preset_position":xyz(preset),"kind":"Cultist","alive":actual.alive,
            "grounded":actual.grounded,"group_verified":sample.teammate_grouped,
            "group_member_uids":[leader.0.get(),actual.uid],"equipped":BOSS_TEST_EQUIPMENT.map(|(_, asset)| asset),
            "native_equipped":mate_inventory["equipped"],
            "native_active_bow":bow.record(),"boss_damage_stop_health":BOSS_TEST_TEAMMATE_STOP_HP});
        if reserve_verified {
            prepared["reserve_staff"] = json!(BOSS_TEST_STAFF);
            prepared["reserve_staff_slot"] = json!("InactiveMainhand");
        }
        trace.add(prepared)?;
        if let Some(leader_preset) = placement.leader {
            let live_boss = sample.mindflayer.filter(|boss| boss.alive && boss.uid == placement.boss_uid);
            let standoff = sample.player.filter(|lead| lead_landed(*lead)).zip(live_boss)
                .filter(|(lead, boss)| {
                    lead.pos.xy().distance(boss.pos.xy()) >= BOSS_STANDOFF_DISTANCE
                        && actual.pos.xy().distance(boss.pos.xy()) >= BOSS_STANDOFF_DISTANCE
                        && lead.pos.xy().distance(actual.pos.xy()) >= BOSS_STANDOFF_PAIR_DISTANCE
                });
            if let Some((lead, boss)) = standoff {
                trace.add(json!({"type":"native_boss_standoff_prepared","server_tick":sample.tick,
                    "leader_uid":lead.uid,"leader_character_id":lead_character,"teammate_uid":actual.uid,
                    "teammate_character_id":id.0,"boss_uid":boss.uid,"boss_position":xyz(boss.pos),
                    "leader_position":xyz(lead.pos),"leader_preset_position":xyz(leader_preset),
                    "teammate_position":xyz(actual.pos),"teammate_preset_position":xyz(preset),
                    "leader_grounded":lead.grounded,"teammate_grounded":actual.grounded,
                    "leader_alive":lead.alive,"teammate_alive":actual.alive,"group_verified":sample.teammate_grouped,
                    "kind":"Cultist"}))?;
            } else {
                trace.add(json!({"type":"native_boss_standoff_unverified","server_tick":sample.tick,
                    "reason":"boss_shifted_before_position_confirmation","boss_uid":placement.boss_uid,
                    "leader_position":sample.player.map(|lead| xyz(lead.pos)),"teammate_position":xyz(actual.pos),
                    "boss_position":live_boss.map(|boss| xyz(boss.pos))}))?;
            }
        }
        let mate = self.teammate.as_mut().ok_or("native teammate disappeared")?;
        mate.reserve_verified = reserve_verified;
        mate.core = Some(gamer::Host::open_playthrough(core_dll, instance.wrapping_add(1), generation, actual.uid)?);
        Ok(Some(id))
    }

    fn player(&self) -> Option<Actor> {
        actor(self.client.state().ecs(), self.client.entity())
    }

    fn authority(&self) -> Result<Authority> {
        Ok(*self
            .authority
            .lock()
            .map_err(|_| "server authority lock poisoned")?)
    }

    fn record_deaths(
        &mut self,
        trace: &mut Trace,
        mut core: Option<&mut gamer::Host>,
    ) -> Result<bool> {
        if let Some(teammate) = &mut self.teammate {
            for event in teammate.events.drain(..) { trace.add(event)?; }
        }
        let receipt_tick = self.authority()?.tick;
        for mut damage in self.observed_damage.drain(..) {
            damage["server_tick"] = json!(receipt_tick);
            trace.add(damage)?;
        }
        let mut deaths = self
            .deaths
            .lock()
            .map_err(|_| "server death lock poisoned")?;
        let uid = self.client.uid().map(|player| player.0.get());
        let mut defeated = false;
        for event in deaths.drain(..) {
            if uid.is_some()
                && event["uid"].as_u64() == uid
                && event["attacker"].as_u64().is_some()
                && let (Some(x), Some(y)) =
                    (event["position"][0].as_f64(), event["position"][1].as_f64())
            {
                self.last_death_position = Some(Vec2::new(x as f32, y as f32));
            }
            if let Some(target) = event["uid"].as_u64().filter(|target| Some(*target) != uid)
                && let Some(host) = core.as_deref_mut()
            {
                host.retire_playthrough_target(target)?;
            }
            defeated |=
                event["mindflayer"] == true && uid.is_some() && event["attacker"].as_u64() == uid;
            trace.add(event)?;
        }
        Ok(defeated)
    }

    fn finish(mut self, character: CharacterId, trace: &mut Trace) -> Result<()> {
        let teammate_character = self.teammate.as_ref().and_then(|mate| mate.character);
        if let Some(tick) = self.teammate.as_ref().and_then(|mate| mate.lease.as_ref().map(|lease| lease.tick)) {
            let sample = self.authority_after(tick)?;
            self.teammate.as_mut().ok_or("native teammate disappeared")?.finish_lease(sample)?;
        }
        if let Some(mate) = &mut self.teammate {
            mate.core = None;
            mate.client.handle_input(comp::InputKind::Primary, false, None, None);
            mate.client.request_remove_character();
        }
        for key in [
            comp::InputKind::Jump,
            comp::InputKind::Primary,
            comp::InputKind::Secondary,
            comp::InputKind::Roll,
        ] {
            self.client.handle_input(key, false, None, None);
        }
        self.client.request_remove_character();
        self.until("native character save and removal", |game| {
            game.client.presence().is_none() && game.teammate.as_ref().is_none_or(|mate| mate.client.presence().is_none())
        })?;
        if let Some(mate) = &mut self.teammate { mate.client.logout(); }
        self.client.logout();
        let deadline = Instant::now() + Duration::from_secs(20);
        while self.authority()?.players != 0 {
            if Instant::now() >= deadline {
                return Err("native player logout timed out".into());
            }
            thread::sleep(DT);
        }
        self.control.send(ServerControl::Stop(character, teammate_character))?;
        self.server
            .take()
            .ok_or("missing server thread")?
            .join()
            .map_err(|_| "server panicked")??;
        self.record_deaths(trace, None)?;
        trace.add(json!({"type":"native_server_closed","players":0,
            "character_id":character.0,"teammate_character_id":teammate_character.map(|id| id.0),"save_flushed":true}))?;
        Ok(())
    }
}

fn inventory(ecs: &specs::World, entity: specs::Entity) -> Result<Value> {
    let storage = ecs.read_storage::<comp::Inventory>();
    let inv = storage.get(entity).ok_or("missing native inventory")?;
    let carried = inv.slots().filter_map(|slot| slot.as_ref()).map(|item| {
        json!({"definition":format!("{:?}",item.item_definition_id()),"amount":item.amount()})
    }).collect::<Vec<_>>();
    let equipped = inv.equipped_items_with_slot().map(|(slot, item)| {
        json!({"slot":format!("{slot:?}"),"definition":format!("{:?}",item.item_definition_id()),"amount":item.amount()})
    }).collect::<Vec<_>>();
    Ok(json!({"carried":carried,"equipped":equipped}))
}

fn run() -> Result<()> {
    let opts = options()?;
    fs::create_dir(&opts.output)?;
    if !opts.resume {
        fs::create_dir(&opts.world)?;
    }
    let _lease = WorldLease::take(&opts.world)?;
    let (identity_path, map, database) = (
        opts.world.join("playthrough-identity.json"),
        opts.world.join("map.bin"),
        opts.world.join("saves/db.sqlite"),
    );
    let wal = opts.world.join("saves/db.sqlite-wal");
    let prior: Option<Value> = if opts.resume {
        if !map.is_file() || !database.is_file() {
            return Err("native map and saved character database are required to resume".into());
        }
        let prior: Value = serde_json::from_reader(File::open(&identity_path)?)?;
        if prior["schema"] != 1
            || prior["seed"] != opts.seed
            || prior["upstream"] != semantic::BUILD
            || prior["map_fingerprint"] != fingerprint(&map)?
            || prior["save_fingerprint"] != fingerprint(&database)?
        {
            return Err("native world identity does not match this playthrough".into());
        }
        if let Some(saved_wal) = prior.get("wal_fingerprint")
            && *saved_wal != json!(wal_fingerprint(&wal)?)
        {
            return Err("native SQLite journal does not match this playthrough".into());
        }
        Some(prior)
    } else {
        None
    };
    let mut trace = Trace(BufWriter::new(File::create_new(
        opts.output.join("native-events.jsonl"),
    )?));
    let instance = SystemTime::now().duration_since(UNIX_EPOCH)?.as_nanos() as u64;
    let world_id = prior
        .as_ref()
        .and_then(|p| p["world_id"].as_u64())
        .unwrap_or(instance);
    let generation = prior
        .as_ref()
        .and_then(|p| p["generation"].as_u64())
        .unwrap_or(0)
        + 1;
    let expected = prior
        .as_ref()
        .map(|p| {
            p["character_id"]
                .as_i64()
                .ok_or("saved identity has no CharacterId")
        })
        .transpose()?;
    let saved_home = prior.as_ref().map(|p| progression::saved_home(&p["home"])).transpose()?;
    let saved_alternate_profile = prior.as_ref().and_then(|p| p.get("alternate_profile"))
        .map(|flag| flag.as_bool().ok_or("saved alternate profile flag is invalid"))
        .transpose()?.unwrap_or(false);
    let saved_boss_test = prior.as_ref().and_then(|p| p.get("boss_test"))
        .map(|flag| flag.as_bool().ok_or("saved combat fixture flag is invalid"))
        .transpose()?.unwrap_or(false);
    let saved_teammate = prior.as_ref().and_then(|p| p.get("teammate_character_id"))
        .map(|character| character.as_i64().ok_or("saved teammate CharacterId is invalid"))
        .transpose()?;
    if opts.boss_test_teammate && (saved_alternate_profile || saved_teammate.is_some()) {
        return Err("the prepared teammate requires a fork of the original solo profile".into());
    }
    if opts.boss_test_start {
        if saved_boss_test {
            return Err("the checkpoint already has a prepared combat fixture".into());
        }
        let fork = File::open(opts.world.join(".boss-test-fork.json"))
            .map_err(|_| "the combat fixture requires a new checkpoint fork")?;
        let fork_identity: Value = serde_json::from_reader(fork)?;
        if prior.as_ref() != Some(&fork_identity) {
            return Err("combat fixture fork does not match the saved identity".into());
        }
    }
    let fresh_character_requested = opts.fresh_character_near.is_some();
    if saved_alternate_profile && fresh_character_requested {
        return Err("the checkpoint already uses the alternate local profile".into());
    }
    if fresh_character_requested {
        let fork = File::open(opts.world.join(".alternate-character-fork.json"))
            .map_err(|_| "fresh local character creation requires a new checkpoint fork")?;
        let fork_identity: Value = serde_json::from_reader(fork)?;
        if prior.as_ref() != Some(&fork_identity) {
            return Err("fresh local character fork does not match the saved identity".into());
        }
    }
    let alternate_target = if saved_alternate_profile {
        let coordinates: [f32; 2] = serde_json::from_value(prior.as_ref()
            .and_then(|p| p.get("alternate_target"))
            .ok_or("saved alternate profile has no target")?.clone())?;
        if coordinates.iter().any(|coordinate| !coordinate.is_finite()) {
            return Err("saved alternate target coordinates are invalid".into());
        }
        Some(Vec2::from(coordinates))
    } else {
        opts.fresh_character_near
    };
    let alternate_profile = alternate_target.is_some();
    let requested_goal = if opts.boss_test_start { Some(Vec2::from(BOSS_TEST_SITE)) } else { alternate_target };
    trace.add(json!({"type":"session_started","schema":1,"upstream":semantic::BUILD,"seed":opts.seed,"world_id":world_id,
        "run_id":env::var("VELOREN_PLAYTHROUGH_RUN_ID").ok(),
        "generation":generation,"native_world_created":!opts.resume,"target":"Cultist Dungeon Mindflayer",
        "alternate_profile":alternate_profile,"fresh_character_requested":fresh_character_requested,
        "boss_test_start":opts.boss_test_start,"boss_test_teammate":opts.boss_test_teammate,
        "tick_limit":opts.ticks,"wall_clock_rate":opts.pace}))?;
    let mut game = NativeGame::connect(&opts, alternate_profile)?;
    if let Some(target) = requested_goal
        && !game.client.sites().values().any(|site| {
            site.marker.kind == MarkerKind::Cultist && site.marker.wpos == target
        })
    {
        return Err("the requested target must match a native Cultist Dungeon map marker".into());
    }
    let character_id = game.spawn(
        if fresh_character_requested { None } else { expected },
        opts.fresh_character_near,
        &mut trace,
    )?;
    game.spawn_boss_teammate(&mut trace)?;
    if opts.boss_test_start {
        game.prepare_boss_test(character_id, &mut trace)?;
    }
    let teammate_character = game.prepare_boss_teammate(character_id, &opts.core, instance, generation, &mut trace)?;
    let player = game.player().ok_or("missing player after native spawn")?;
    let authority = game.authority()?;
    let mut core = gamer::Host::open_playthrough(&opts.core, instance, generation, player.uid)?;
    let ecs = game.client.state().ecs();
    let native_markers = game
        .client
        .sites()
        .values()
        .filter(|site| site.marker.kind == MarkerKind::Cultist)
        .map(|site| &site.marker)
        .collect::<Vec<_>>();
    let start = player.pos.xy();
    let mut goal = requested_goal.or_else(|| native_markers.iter()
        .min_by(|a, b| a.wpos.distance_squared(start).total_cmp(&b.wpos.distance_squared(start)))
        .map(|site| site.wpos));
    let mut selected_for_checkpoint = false;
    let mut selected_from_progress = false;
    if let Some(nearest) = goal
        && requested_goal.is_none()
        && opts.hazards.len() >= 12
    {
        let maximum_distance = 1.4 * start.distance(nearest);
        let previous_progress = opts
            .target_progress
            .iter()
            .filter(|(candidate, remaining)| {
                *remaining <= start.distance(nearest) * 0.6
                    && start.distance(*candidate) <= maximum_distance
                    && native_markers.iter().any(|site| site.wpos == *candidate)
            })
            .min_by(|left, right| left.1.total_cmp(&right.1));
        if let Some((candidate, _)) = previous_progress {
            goal = Some(*candidate);
            selected_from_progress = true;
        } else if overland::settlement_checkpoint(&game.client, start, nearest).is_none()
            && let Some(alternative) = native_markers
                .iter()
                .map(|site| site.wpos)
                .filter(|candidate| {
                    start.distance(*candidate) <= maximum_distance
                        && overland::settlement_checkpoint(&game.client, start, *candidate)
                            .is_some()
                })
                .min_by(|left, right| start.distance(*left).total_cmp(&start.distance(*right)))
        {
            goal = Some(alternative);
            selected_for_checkpoint = true;
        }
    }
    let home = if fresh_character_requested { player.pos } else { saved_home.unwrap_or(player.pos) };
    let mut towns = game.client.sites().values()
        .filter(|site| site.marker.kind == common::map::MarkerKind::Town)
        .map(|site| site.marker.wpos)
        .collect::<Vec<_>>();
    towns.sort_by(|left, right| left.distance_squared(start).total_cmp(&right.distance_squared(start)));
    let town_markers = towns.iter().take(3).map(|town| {
        json!({"point":[town.x,town.y],"distance":town.distance(start)})
    }).collect::<Vec<_>>();
    trace.add(json!({"type":"native_start","character_id":character_id,"client_uid":player.uid,
        "authority_uid":authority.player.map(|player|player.uid),"character_position":xyz(player.pos),"home":xyz(home),
        "alternate_profile":alternate_profile,"boss_test_start":opts.boss_test_start,
        "boss_test_teammate":opts.boss_test_teammate,
        "health":player.health,"alive":player.alive,"current_site":format!("{:?}",game.client.current_site()),
        "inventory":inventory(ecs,game.client.entity())?,"cultist_markers":native_markers,
        "nearest_town_markers":town_markers,
        "native_active_bow":authority.bow.map(|bow|json!({"power":bow.power,"speed":bow.speed,
            "range":bow.range,"durability_multiplier":bow.durability_multiplier})),
        "selected_goal":goal.map(|g|[g.x,g.y]),"selected_for_checkpoint":selected_for_checkpoint,
        "selected_from_observed_progress":selected_from_progress,
        "core_abi":"1.15","core_version":"0.17.0"}))?;
    let progress = progression::play(&mut game, &mut core, &opts, home, goal, &mut trace);
    let state = game.player();
    game.finish(CharacterId(character_id), &mut trace)?;
    let mut identity = json!({"schema":1,"upstream":semantic::BUILD,"seed":opts.seed,"world_id":world_id,"generation":generation,
        "character_id":character_id,"home":xyz(home),"map_fingerprint":fingerprint(&map)?,
        "save_fingerprint":fingerprint(&database)?,"wal_fingerprint":wal_fingerprint(&wal)?});
    if let Some(target) = alternate_target {
        identity["alternate_profile"] = json!(true);
        identity["alternate_target"] = json!([target.x, target.y]);
    }
    if opts.boss_test_start || saved_boss_test {
        identity["boss_test"] = json!(true);
    }
    if let Some(teammate) = teammate_character.map(|id| id.0).or(saved_teammate) {
        identity["boss_test_teammate"] = json!(true);
        identity["teammate_character_id"] = json!(teammate);
    }
    write_json(&identity_path, &identity)?;
    let recorded_progress = match &progress {
        Ok(report) => report.clone(),
        Err(error) => json!({"passed":false,"error":error.to_string()}),
    };
    write_json(
        &opts.output.join("session.json"),
        &json!({"identity":identity,"closed":true,
        "last_position":state.map(|p|xyz(p.pos)),"last_alive":state.map(|p|p.alive),"progress":recorded_progress}),
    )?;
    progress.map(|_| ())
}

fn main() {
    if let Err(error) = run() {
        eprintln!("Veloren playthrough: {error}");
        std::process::exit(2);
    }
}

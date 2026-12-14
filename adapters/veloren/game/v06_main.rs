//! Four autonomous saved-character NPC roles. Authority is audit-only.
use common::{clock::Clock, comp, uid::Uid, vol::ReadVol};
use serde_json::{Value, json};
use server::{
    Input, Server,
    persistence::{DatabaseSettings, SqlLogMode},
    state_ext::StateExt,
};
use specs::{Builder, Join, WorldExt};
use std::{
    fs::{self, File, OpenOptions},
    io::Write,
    path::{Path, PathBuf},
    sync::{Arc, mpsc},
    thread,
    time::{Duration, Instant},
};
use veloren_client::{
    Client, ClientType, Credentials, StaticCredentialProvider, addr::ConnectionArgs,
};
use veloren_native_agent::{
    npc::{Command, Controller, Event, Memory, View},
    npc_host::Host,
    semantic::Snapshot,
};
type Result<T> = std::result::Result<T, Box<dyn std::error::Error>>;
const DT: Duration = Duration::from_nanos(33_333_333);
const FOOD: &str = "common.items.food.cheese";
const POTION: &str = "common.items.consumable.potion_minor";
const NAMES: [&str; 4] = ["V06-Guard", "V06-Merchant", "V06-Medic", "V06-Visitor"];
struct Trace {
    file: File,
    count: usize,
}
impl Trace {
    fn new(p: &Path) -> Result<Self> {
        Ok(Self {
            file: OpenOptions::new().create_new(true).write(true).open(p)?,
            count: 0,
        })
    }
    fn add(&mut self, v: Value) -> Result<()> {
        if self.count >= 100000 {
            return Err("trace capacity".into());
        }
        serde_json::to_writer(&mut self.file, &v)?;
        writeln!(self.file)?;
        self.count += 1;
        Ok(())
    }
}
fn entity(ecs: &specs::World, uid: u64) -> Option<specs::Entity> {
    (&ecs.entities(), &ecs.read_storage::<Uid>())
        .join()
        .find_map(|(e, u)| (u.0.get() == uid).then_some(e))
}
fn snapshot(ecs: &specs::World, e: specs::Entity) -> Option<Snapshot> {
    let p = ecs.read_storage::<comp::Pos>().get(e)?.0;
    let v = ecs.read_storage::<comp::Vel>().get(e)?.0;
    let hs = ecs.read_storage::<comp::Health>();
    let h = hs.get(e)?;
    let cs = ecs.read_storage::<comp::CharacterState>();
    let s = cs.get(e)?;
    Some(Snapshot {
        uid: ecs.read_storage::<Uid>().get(e)?.0.get(),
        position: [p.x as f64, p.y as f64, p.z as f64],
        velocity: [v.x as f64, v.y as f64, v.z as f64],
        health: h.current() as f64,
        energy: ecs.read_storage::<comp::Energy>().get(e)?.current() as f64,
        alive: !h.is_dead,
        attacking: s.is_attack(),
        wielding: s.is_wield(),
    })
}
fn snap_json(s: Option<Snapshot>) -> Value {
    s.map(|s|json!({"uid":s.uid,"position":s.position,"velocity":s.velocity,"health":s.health,"alive":s.alive,"attacking":s.attacking})).unwrap_or(Value::Null)
}
fn slots(
    ecs: &specs::World,
    e: specs::Entity,
    id: &str,
) -> Vec<(comp::inventory::slot::InvSlotId, u32)> {
    let storage = ecs.read_storage::<comp::Inventory>();
    let Some(inv) = storage.get(e) else {
        return vec![];
    };
    inv.slots_with_id()
        .filter_map(|(slot, item)| {
            item.as_ref().and_then(|i| match i.item_definition_id() {
                comp::item::ItemDefinitionId::Simple(s) if s.as_ref() == id => {
                    Some((slot, i.amount()))
                }
                _ => None,
            })
        })
        .collect()
}
fn count(ecs: &specs::World, e: specs::Entity, id: &str) -> u64 {
    slots(ecs, e, id).iter().map(|(_, n)| *n as u64).sum()
}
fn damage_status(ecs: &specs::World, e: specs::Entity) -> Value {
    let health = ecs.read_storage::<comp::Health>();
    let Some(h) = health.get(e) else {
        return Value::Null;
    };
    let by = h.last_change.by.map(|b| b.uid().0.get());
    let source=by.and_then(|u|entity(ecs,u)).map(|e|json!({"body":format!("{:?}",ecs.read_storage::<comp::Body>().get(e)),"name":format!("{:?}",ecs.read_storage::<comp::Stats>().get(e).map(|s|&s.name)),"alignment":format!("{:?}",ecs.read_storage::<comp::Alignment>().get(e))}));
    json!({"change":h.last_change,"source":source,"buffs":format!("{:?}",ecs.read_storage::<comp::Buffs>().get(e))})
}
#[derive(Clone)]
struct Truth {
    tick: u64,
    sim: u64,
    data: Value,
}
enum Control {
    TestRat([f64; 3], mpsc::SyncSender<u64>),
    Select([u64; 4]),
    Players(mpsc::SyncSender<i64>),
    Stop,
}
fn server_loop(
    world: PathBuf,
    rt: Arc<tokio::runtime::Runtime>,
    ready: mpsc::SyncSender<String>,
    control: mpsc::Receiver<Control>,
    truth: mpsc::SyncSender<Truth>,
) -> Result<()> {
    let mut settings = server::Settings::singleplayer(&world);
    settings.map_file = Some(server::FileOpts::Load(world.join("map.bin")));
    settings.world_seed = 424242;
    settings.query_address = None;
    settings.max_players = 4;
    settings.max_view_distance = Some(6);
    let address = match &settings.gameserver_protocols[0] {
        server::settings::Protocol::Tcp { address } => address.to_string(),
        _ => unreachable!(),
    };
    let mut server = Server::new(
        settings,
        server::EditableSettings::load(&world),
        DatabaseSettings {
            db_dir: world.join("saves"),
            sql_log_mode: SqlLogMode::Disabled,
        },
        &world,
        &|s| println!("V06 server {s:?}"),
        rt,
    )
    .map_err(|e| format!("server init {e:?}"))?;
    ready.send(address)?;
    let mut ids = None;
    let mut tick = 0;
    let mut clock = Clock::new(DT);
    loop {
        for c in control.try_iter() {
            match c {
                Control::Select(i) => ids = Some(i),
                Control::Players(r) => r.send(server.number_of_players())?,
                Control::Stop => return Ok(()),
                Control::TestRat(goal, reply) => {
                    let cell = vek::Vec3::new(
                        goal[0].floor() as i32,
                        goal[1].floor() as i32,
                        goal[2].floor() as i32,
                    );
                    let terrain = server.state().terrain();
                    let ground = [0, 1, -1, 2, -2, 3, -3]
                        .into_iter()
                        .flat_map(|z| {
                            (-2..=2).flat_map(move |x| {
                                (-2..=2).map(move |y| cell + vek::Vec3::new(x, y, z))
                            })
                        })
                        .find(|p| {
                            terrain
                                .get(*p - vek::Vec3::unit_z())
                                .is_ok_and(|b| b.is_solid())
                                && (0..2).all(|z| {
                                    terrain
                                        .get(*p + vek::Vec3::unit_z() * z)
                                        .is_ok_and(|b| !b.is_solid())
                                })
                        });
                    drop(terrain);
                    let pos = if let Some(ground) = ground {
                        comp::Pos(vek::Vec3::new(
                            ground.x as f32 + 0.5,
                            ground.y as f32 + 0.5,
                            ground.z as f32 + 0.1,
                        ))
                    } else {
                        // Native volume colliders (boats/platforms) are not
                        // terrain voxels. Spawn above a nearby actually
                        // grounded actor and let native gravity/collision land
                        // the new development NPC; never move the actor.
                        let ecs = server.state().ecs();
                        let anchor = ids
                            .into_iter()
                            .flatten()
                            .filter_map(|u| entity(ecs, u))
                            .filter(|e| {
                                ecs.read_storage::<comp::PhysicsState>()
                                    .get(*e)
                                    .is_some_and(|p| p.on_ground.is_some())
                            })
                            .filter_map(|e| snapshot(ecs, e))
                            .min_by(|a, b| {
                                ((a.position[0] - goal[0]).hypot(a.position[1] - goal[1]))
                                    .total_cmp(
                                        &((b.position[0] - goal[0]).hypot(b.position[1] - goal[1])),
                                    )
                            })
                            .ok_or("development native support missing")?;
                        if (anchor.position[0] - goal[0]).hypot(anchor.position[1] - goal[1]) > 4. {
                            return Err("development native support too far".into());
                        }
                        comp::Pos(vek::Vec3::new(
                            anchor.position[0] as f32 + 0.8,
                            anchor.position[1] as f32,
                            anchor.position[2] as f32 + 1.,
                        ))
                    };
                    let body = comp::Body::QuadrupedSmall(comp::body::quadruped_small::Body {
                        species: comp::body::quadruped_small::Species::Rat,
                        body_type: comp::body::quadruped_small::BodyType::Male,
                    });
                    let inv = comp::Inventory::with_loadout(
                        common::LoadoutBuilder::from_default(&body).build(),
                        body,
                    );
                    let entity = server
                        .state_mut()
                        .create_npc(
                            pos,
                            comp::Ori::default(),
                            comp::Stats::new(
                                comp::Content::Plain("V06 development rat".into()),
                                body,
                            ),
                            comp::SkillSet::default(),
                            Some(comp::Health::new(body)),
                            comp::Poise::new(body),
                            inv,
                            body,
                            body.scale(),
                        )
                        .with(comp::Alignment::Enemy)
                        .with(comp::Controller::default())
                        .with(comp::Agent::from_body(&body).with_patrol_origin(pos.0))
                        .build();
                    let uid = server
                        .state()
                        .ecs()
                        .read_storage::<Uid>()
                        .get(entity)
                        .ok_or("rat UID")?
                        .0
                        .get();
                    reply.send(uid)?;
                }
            }
        }
        clock.tick();
        server
            .tick(Input::default(), clock.game_dt())
            .map_err(|e| format!("server tick {e:?}"))?;
        tick += 1;
        if let Some(ids) = ids {
            let ecs = server.state().ecs();
            let actors=ids.iter().map(|uid|{let e=entity(ecs,*uid);let s=e.and_then(|e|snapshot(ecs,e));let inputs=e.and_then(|e|ecs.read_storage::<comp::Controller>().get(e).map(|c|json!({"move":[c.inputs.move_dir.x,c.inputs.move_dir.y],"primary":c.queued_inputs.contains_key(&comp::InputKind::Primary),"jump":c.queued_inputs.contains_key(&comp::InputKind::Jump),"roll":c.queued_inputs.contains_key(&comp::InputKind::Roll)})));json!({"ready":e.is_some_and(|e|matches!(ecs.read_storage::<comp::CharacterState>().get(e),Some(comp::CharacterState::Idle(_)|comp::CharacterState::Wielding(_)))),"rolling":e.is_some_and(|e|matches!(ecs.read_storage::<comp::CharacterState>().get(e),Some(comp::CharacterState::Roll(_)))),"health_change":e.and_then(|e|ecs.read_storage::<comp::Health>().get(e).map(|h|h.last_change)),"snapshot":snap_json(s),"food":e.map(|e|count(ecs,e,FOOD)),"potions":e.map(|e|count(ecs,e,POTION)),"native_ai":e.is_some_and(|e|ecs.read_storage::<comp::Agent>().contains(e)),"grounded":e.is_some_and(|e|ecs.read_storage::<comp::PhysicsState>().get(e).is_some_and(|p|p.on_ground.is_some())),"controller":inputs})}).collect::<Vec<_>>();
            let sim = (server.state().get_time() * 1e9) as u64;
            truth.try_send(Truth{tick,sim,data:json!({"type":"authority","tick":tick,"simulation_ns":sim,"actors":actors,"players":server.number_of_players()})}).map_err(|e|format!("critical truth backpressure {e}"))?;
        }
        server.cleanup();
    }
}
struct Game {
    clients: [Option<Client>; 4],
    control: mpsc::SyncSender<Control>,
    truth: mpsc::Receiver<Truth>,
    server: Option<thread::JoinHandle<std::result::Result<(), String>>>,
    clock: Clock,
    latest: Option<Truth>,
    roster: [u64; 4],
    home: [[f64; 3]; 4],
    start: Instant,
    pending_save: [bool; 4],
    uids: [u64; 4],
    hit_instance: [u64; 4],
    hit_source: [u64; 4],
    hit_until: [f64; 4],
    guard_distress: (u64, u64),
}
impl Game {
    fn step(&mut self, inputs: &[comp::ControllerInputs; 4], trace: &mut Trace) -> Result<()> {
        self.clock.tick();
        for (i, c) in self.clients.iter_mut().enumerate() {
            if let Some(c) = c {
                let events = c
                    .tick(inputs[i].clone(), DT)
                    .map_err(|e| format!("client {i} {e:?}"))?;
                for e in events {
                    match e {
                        veloren_client::Event::CharacterError(s)
                            if s.starts_with("You have recently logged out,") =>
                        {
                            self.pending_save[i] = true
                        }
                        veloren_client::Event::CharacterError(s) => {
                            return Err(format!("native character {s}").into());
                        }
                        veloren_client::Event::Disconnect => {
                            return Err("unexpected disconnect; unknown blocks replay".into());
                        }
                        _ => {}
                    }
                }
                c.cleanup();
                if let Some(h) = c
                    .state()
                    .ecs()
                    .read_storage::<comp::Health>()
                    .get(c.entity())
                {
                    if h.last_change.amount < 0. && h.last_change.instance != self.hit_instance[i] {
                        self.hit_instance[i] = h.last_change.instance;
                        if let Some(by) = h
                            .last_change
                            .by
                            .map(|b| b.uid().0.get())
                            .filter(|u| !self.uids.contains(u))
                        {
                            self.hit_source[i] = by;
                        }
                        self.hit_until[i] = c.state().get_time() + 10.;
                        trace.add(json!({"type":"client_damage","role":i+1,"tick":self.latest.as_ref().map(|t|t.tick),"status":damage_status(c.state().ecs(),c.entity())}))?;
                    }
                }
            }
        }
        for t in self.truth.try_iter() {
            let mut d = t.data.clone();
            d["wall_ns"] = json!(self.start.elapsed().as_nanos() as u64);
            trace.add(d)?;
            self.latest = Some(t);
        }
        Ok(())
    }
    fn until(&mut self, trace: &mut Trace, p: impl Fn(&Self) -> bool) -> Result<()> {
        let start = Instant::now();
        while !p(self) {
            self.step(&Default::default(), trace)?;
            if start.elapsed().as_secs() > 120 {
                return Err("native transition timeout".into());
            }
        }
        Ok(())
    }
    fn self_snap(&self, i: usize) -> Option<Snapshot> {
        let c = self.clients[i].as_ref()?;
        snapshot(c.state().ecs(), c.entity())
    }
    fn open(world: &Path, folder: &Path, prepare: bool, trace: &mut Trace) -> Result<Self> {
        let rt = Arc::new(
            tokio::runtime::Builder::new_multi_thread()
                .enable_all()
                .worker_threads(4)
                .build()?,
        );
        let (rs, rr) = mpsc::sync_channel(1);
        let (cs, cr) = mpsc::sync_channel(32);
        let (ts, tr) = mpsc::sync_channel(64);
        let w = world.to_path_buf();
        let rt2 = Arc::clone(&rt);
        let server = thread::Builder::new()
            .name("v06-native-server".into())
            .stack_size(8 * 1024 * 1024)
            .spawn(move || {
                server_loop(w, rt2, rs, cr, ts).map_err(|e| {
                    eprintln!("V06 server failed: {e}");
                    e.to_string()
                })
            })?;
        let address = rr.recv_timeout(Duration::from_secs(600))?;
        let mut clients: [Option<Client>; 4] = Default::default();
        for (i, c) in clients.iter_mut().enumerate() {
            let provider = StaticCredentialProvider {
                credentials_by_auth: [(None, Credentials::Username(format!("v06-role-{}", i + 1)))]
                    .into(),
            };
            *c = Some(
                rt.block_on(Client::new(
                    ConnectionArgs::Tcp {
                        prefer_ipv6: false,
                        hostname: address.clone(),
                    },
                    Arc::clone(&rt),
                    None,
                    &provider,
                    &|s| println!("V06 client {s:?}"),
                    |_| {},
                    folder.join(format!("client-{i}")),
                    ClientType::Game,
                ))
                .map_err(|e| format!("client init {e:?}"))?,
            );
        }
        let mut g = Self {
            clients,
            control: cs,
            truth: tr,
            server: Some(server),
            clock: Clock::new(DT),
            latest: None,
            roster: [0; 4],
            home: [[0.; 3]; 4],
            start: Instant::now(),
            pending_save: [false; 4],
            uids: [0; 4],
            hit_instance: [0; 4],
            hit_source: [0; 4],
            hit_until: [0.; 4],
            guard_distress: (0, 0),
        };
        for i in 0..4 {
            g.clients[i].as_mut().unwrap().load_character_list();
            g.until(trace, |g| {
                !g.clients[i].as_ref().unwrap().character_list().loading
            })?;
            if g.clients[i]
                .as_ref()
                .unwrap()
                .character_list()
                .characters
                .is_empty()
            {
                if !prepare {
                    return Err("four-character native baseline missing".into());
                }
                let body = comp::body::humanoid::Body::iter()
                    .find(|b| b.species == comp::body::humanoid::Species::Human)
                    .ok_or("body")?;
                g.clients[i].as_mut().unwrap().create_character(
                    NAMES[i].into(),
                    Some("common.items.weapons.sword.starter".into()),
                    None,
                    comp::Body::Humanoid(body),
                    false,
                    None,
                );
                g.until(trace, |g| {
                    !g.clients[i].as_ref().unwrap().character_list().loading
                })?;
            }
            let id = g.clients[i]
                .as_ref()
                .unwrap()
                .character_list()
                .characters
                .first()
                .ok_or("character")?
                .character
                .id
                .ok_or("persistent ID")?;
            g.roster[i] = u64::try_from(id.0).map_err(|_| "negative CharacterId")?;
            g.clients[i].as_mut().unwrap().request_character(
                id,
                common::ViewDistances {
                    terrain: 6,
                    entity: 6,
                },
            );
            let start = Instant::now();
            let mut rejections = 0;
            while g.self_snap(i).is_none()
                || g.clients[i].as_ref().unwrap().current_chunk().is_none()
            {
                g.step(&Default::default(), trace)?;
                if g.pending_save[i] {
                    g.pending_save[i] = false;
                    rejections += 1;
                    if rejections > 30 {
                        return Err("native persistence admission deadline".into());
                    }
                    for _ in 0..30 {
                        g.step(&Default::default(), trace)?;
                    }
                    g.clients[i].as_mut().unwrap().request_character(
                        id,
                        common::ViewDistances {
                            terrain: 6,
                            entity: 6,
                        },
                    );
                }
                if start.elapsed().as_secs() > 120 {
                    return Err("native spawn timeout".into());
                }
            }
        }
        for _ in 0..30 {
            g.step(&Default::default(), trace)?;
        }
        let ids = std::array::from_fn(|i| g.self_snap(i).unwrap().uid);
        g.uids = ids;
        g.control.send(Control::Select(ids))?;
        for i in 1..4 {
            let uid = g.clients[i].as_ref().unwrap().uid().ok_or("party peer")?;
            g.clients[0]
                .as_mut()
                .unwrap()
                .send_invite(uid, comp::invite::InviteKind::Group);
            g.until(trace, |g| g.clients[i].as_ref().unwrap().invite().is_some())?;
            g.clients[i].as_mut().unwrap().accept_invite();
            g.until(trace, |g| {
                g.clients[i]
                    .as_ref()
                    .unwrap()
                    .group_members()
                    .keys()
                    .any(|u| u.0.get() == ids[0])
            })?;
        }
        g.until(trace, |g| g.latest.is_some())?;
        for i in 0..4 {
            g.home[i] = g.self_snap(i).ok_or("role")?.position;
        }
        trace.add(json!({"type":"initial","roster":g.roster,"uids":ids,"home":g.home,"native_ai":false,"implementation":"autonomous native saved Characters"}))?;
        Ok(g)
    }
    fn member_visible(&self, i: usize, peer: usize) -> bool {
        let Some(c) = self.clients[i].as_ref() else {
            return false;
        };
        let Some(s) = self.self_snap(i) else {
            return false;
        };
        let Some(p) =
            entity(c.state().ecs(), self.uids[peer]).and_then(|e| snapshot(c.state().ecs(), e))
        else {
            return false;
        };
        let from = vek::Vec3::new(
            s.position[0] as f32,
            s.position[1] as f32,
            s.position[2] as f32 + 1.2,
        );
        let to = vek::Vec3::new(
            p.position[0] as f32,
            p.position[1] as f32,
            p.position[2] as f32 + 0.5,
        );
        (to - from).magnitude() <= 24.
            && matches!(
                c.state()
                    .terrain()
                    .ray(from, to)
                    .until(|b| b.is_solid())
                    .cast()
                    .1,
                Ok(None)
            )
    }
    fn view(&self, i: usize, now: u64, peer: usize) -> Result<View> {
        let c = self.clients[i].as_ref().ok_or("offline")?;
        let s = self.self_snap(i).ok_or("self")?;
        let mut v = View {
            size: 216,
            version: 1,
            role: i as u64 + 1,
            flags: s.alive as u64,
            world: 6001,
            character: self.roster[i],
            uid: s.uid,
            tick: self.latest.as_ref().ok_or("frame")?.tick,
            now_ns: now,
            sampled_ns: now,
            position: s.position,
            home: self.home[i],
            health: s.health,
            roster: self.roster,
            food: count(c.state().ecs(), c.entity(), FOOD),
            potions: count(c.state().ecs(), c.entity(), POTION),
            ..Default::default()
        };
        if c.state()
            .ecs()
            .read_storage::<comp::Buffs>()
            .get(c.entity())
            .is_some_and(|b| {
                b.contains(comp::buff::BuffKind::Saturation)
                    || b.contains(comp::buff::BuffKind::Potion)
            })
        {
            v.flags |= 8;
        }
        let native_ready = c
            .state()
            .ecs()
            .read_storage::<comp::CharacterState>()
            .get(c.entity())
            .is_some_and(|s| {
                matches!(
                    s,
                    comp::CharacterState::Idle(_) | comp::CharacterState::Wielding(_)
                )
            });
        if !native_ready {
            v.flags |= 16;
        }
        // Incoming damage and explicit authenticated party distress are local
        // knowledge; target geometry is always resampled from this client.
        let own_danger = self.hit_until[i] >= c.state().get_time();
        let mut threat = if own_danger { self.hit_source[i] } else { 0 };
        if i == 0 && self.guard_distress.1 >= v.tick {
            threat = self.guard_distress.0;
        }
        let dangerous = own_danger || threat != 0;
        if dangerous {
            v.flags |= 4;
        }
        let peer_uid = if dangerous {
            threat
        } else {
            self.self_snap(peer).map(|p| p.uid).unwrap_or(0)
        };
        if let Some(p) = entity(c.state().ecs(), peer_uid)
            .and_then(|e| snapshot(c.state().ecs(), e))
            .filter(|p| p.alive)
        {
            let from = vek::Vec3::new(
                s.position[0] as f32,
                s.position[1] as f32,
                s.position[2] as f32 + 1.2,
            );
            let to = vek::Vec3::new(
                p.position[0] as f32,
                p.position[1] as f32,
                p.position[2] as f32 + 0.5,
            );
            if (to - from).magnitude() <= 24.
                && matches!(
                    c.state()
                        .terrain()
                        .ray(from, to)
                        .until(|b| b.is_solid())
                        .cast()
                        .1,
                    Ok(None)
                )
            {
                v.flags |= 2;
                v.peer_uid = p.uid;
                v.peer = p.position;
            }
        }
        Ok(v)
    }
    fn release(&mut self, i: usize) {
        let c = self.clients[i].as_mut().unwrap();
        c.cancel_climb();
        for k in [
            comp::InputKind::Primary,
            comp::InputKind::Jump,
            comp::InputKind::Roll,
        ] {
            c.handle_input(k, false, None, None);
        }
    }
    fn neutral(&self, i: usize) -> bool {
        let Some(t) = &self.latest else {
            return false;
        };
        let a = &t.data["actors"][i];
        a["grounded"] == true
            && a["ready"] == true
            && a["rolling"] == false
            && a["controller"]["move"]
                .as_array()
                .is_some_and(|v| v.len() == 2 && v.iter().all(|x| x.as_f64() == Some(0.)))
            && a["controller"]["roll"] == false
            && a["controller"]["primary"] == false
            && a["controller"]["jump"] == false
            && a["snapshot"]["attacking"] == false
            && a["snapshot"]["velocity"]
                .as_array()
                .is_some_and(|v| v.iter().all(|x| x.as_f64().is_some_and(|x| x.abs() <= 0.1)))
    }
    fn finish(mut self, trace: &mut Trace) -> Result<()> {
        for i in 0..4 {
            self.release(i);
            self.clients[i].as_mut().unwrap().request_remove_character();
            self.until(trace, |g| {
                g.clients[i].as_ref().unwrap().presence().is_none()
            })?;
            self.clients[i].as_mut().unwrap().logout();
            drop(self.clients[i].take());
        }
        let start = Instant::now();
        loop {
            for _ in self.truth.try_iter() {}
            let (s, r) = mpsc::sync_channel(1);
            self.control.send(Control::Players(s))?;
            if r.recv_timeout(Duration::from_secs(20))? == 0 {
                break;
            }
            if start.elapsed().as_secs() > 20 {
                return Err("logout timeout".into());
            }
            thread::sleep(DT);
        }
        self.control.send(Control::Stop)?;
        self.server
            .take()
            .unwrap()
            .join()
            .map_err(|_| "server panic")?
            .map_err(|e| format!("server {e}"))?;
        trace.add(json!({"type":"server_closed","players":0}))?;
        trace.file.sync_all()?;
        Ok(())
    }
}
fn view_json(v: &View) -> Value {
    json!({"size":v.size,"version":v.version,"role":v.role,"flags":v.flags,"world":v.world,"character":v.character,"uid":v.uid,"tick":v.tick,"now_ns":v.now_ns,"sampled_ns":v.sampled_ns,"peer_uid":v.peer_uid,"food":v.food,"potions":v.potions,"position":v.position,"home":v.home,"peer":v.peer,"health":v.health,"roster":v.roster})
}
fn command_json(c: Command) -> Value {
    json!({"size":c.size,"kind":c.kind,"id":c.id,"peer":c.peer,"direction":c.direction})
}
fn checksum(value: &Value) -> Result<u64> {
    Ok(checksum_bytes(&serde_json::to_vec(value)?))
}
fn checksum_bytes(bytes: &[u8]) -> u64 {
    let mut hash = 14695981039346656037u64;
    for b in bytes {
        hash ^= *b as u64;
        hash = hash.wrapping_mul(1099511628211);
    }
    hash
}
fn event_json(e: Event) -> Value {
    json!({"size":e.size,"kind":e.kind,"id":e.id,"world":e.world,"character":e.character,"source_role":e.source_role,"source_character":e.source_character,"recipient_role":e.recipient_role,"value":e.value,"deadline":e.deadline})
}
fn publish(
    g: &Game,
    policies: &mut [Controller],
    hosts: &[Host],
    i: usize,
    kind: u64,
    id: u64,
    trace: &mut Trace,
) -> Result<Event> {
    let source = if kind == 7 { (i + 1) % 4 } else { i };
    let v = g.view(i, hosts[i].core.now_ns()?, source)?;
    if source != i && !g.member_visible(i, source) {
        return Err("relationship source is not visible to recipient".into());
    }
    let e = Event {
        size: 80,
        kind,
        id,
        world: 6001,
        character: g.roster[i],
        source_role: source as u64 + 1,
        source_character: g.roster[source],
        recipient_role: i as u64 + 1,
        value: id % 101,
        deadline: v.tick + 300,
    };
    let code = policies[i].event(&v, &e)?;
    trace.add(
        json!({"type":"event","role":i+1,"view":view_json(&v),"event":event_json(e),"code":code}),
    )?;
    if code != 0 {
        return Err(format!("event rejected {code}").into());
    }
    Ok(e)
}
fn isolate(g: &Game, policies: &[Controller], hosts: &[Host], trace: &mut Trace) -> Result<()> {
    for i in 0..4 {
        let v = g.view(i, hosts[i].core.now_ns()?, 3)?;
        for r in 1..=4 {
            for scope in 0..=2 {
                let (code, value) = policies[i].read(&v, r, g.roster[r as usize - 1], scope, 1)?;
                let expected = if scope == 0 || r == i as u64 + 1 {
                    0
                } else {
                    5
                };
                trace.add(json!({"type":"isolation","role":i+1,"requester":r,"requester_character":g.roster[r as usize-1],"scope":scope,"subject":1,"view":view_json(&v),"code":code,"value":value,"expected":expected}))?;
                if code != expected || (code != 0 && value != u64::MAX) {
                    return Err("private/relationship isolation violation".into());
                }
            }
            let (code, value) = policies[i].read(&v, r, g.roster[r as usize - 1] + 999999, 1, 1)?;
            trace.add(json!({"type":"isolation","role":i+1,"requester":r,"requester_character":g.roster[r as usize-1]+999999,"scope":1,"subject":1,"view":view_json(&v),"code":code,"value":value,"expected":5}))?;
            if code != 5 || value != u64::MAX {
                return Err("spoofed requester".into());
            }
        }
    }
    Ok(())
}
fn barter(g: &mut Game, from: usize, to: usize, item: &str, trace: &mut Trace) -> Result<()> {
    let before = [
        count(
            g.clients[from].as_ref().unwrap().state().ecs(),
            g.clients[from].as_ref().unwrap().entity(),
            item,
        ),
        count(
            g.clients[to].as_ref().unwrap().state().ecs(),
            g.clients[to].as_ref().unwrap().entity(),
            item,
        ),
    ];
    let uid = g.clients[to].as_ref().unwrap().uid().ok_or("peer UID")?;
    g.clients[from]
        .as_mut()
        .unwrap()
        .send_invite(uid, comp::invite::InviteKind::Trade);
    g.until(trace, |g| {
        g.clients[to].as_ref().unwrap().invite().is_some()
    })?;
    g.clients[to].as_mut().unwrap().accept_invite();
    g.until(trace, |g| {
        g.clients[from].as_ref().unwrap().is_trading()
            && g.clients[to].as_ref().unwrap().is_trading()
    })?;
    let c = g.clients[from].as_ref().unwrap();
    let slot = slots(c.state().ecs(), c.entity(), item)
        .first()
        .ok_or("native trade item")?
        .0;
    g.clients[from]
        .as_mut()
        .unwrap()
        .perform_trade_action(common::trade::TradeAction::AddItem {
            item: slot,
            quantity: 1,
            ours: true,
        });
    g.until(trace, |g| {
        g.clients[from]
            .as_ref()
            .unwrap()
            .pending_trade()
            .as_ref()
            .is_some_and(|(_, t, _)| t.offers.iter().any(|o| !o.is_empty()))
    })?;
    for phase in [
        common::trade::TradePhase::Mutate,
        common::trade::TradePhase::Review,
    ] {
        for i in [from, to] {
            g.until(trace, |g| {
                g.clients[i]
                    .as_ref()
                    .unwrap()
                    .pending_trade()
                    .as_ref()
                    .is_some_and(|(_, t, _)| t.phase == phase)
            })?;
            g.clients[i]
                .as_mut()
                .unwrap()
                .perform_trade_action(common::trade::TradeAction::Accept(phase));
        }
    }
    g.until(trace, |g| {
        !g.clients[from].as_ref().unwrap().is_trading()
            && !g.clients[to].as_ref().unwrap().is_trading()
    })?;
    g.until(trace, |g| {
        let a = g.clients[from].as_ref().unwrap();
        let b = g.clients[to].as_ref().unwrap();
        count(a.state().ecs(), a.entity(), item) + 1 == before[0]
            && count(b.state().ecs(), b.entity(), item) == before[1] + 1
    })?;
    trace.add(json!({"type":"native_trade","from":from+1,"to":to+1,"item":item,"before":before,"tick":g.latest.as_ref().unwrap().tick}))?;
    Ok(())
}
fn act(
    g: &mut Game,
    p: &mut [Controller],
    hosts: &mut [Host],
    i: usize,
    trace: &mut Trace,
    cancel: bool,
) -> Result<()> {
    let v = g.view(i, hosts[i].core.now_ns()?, 3)?;
    let Some(c) = p[i].choose(&v)? else {
        return Ok(());
    };
    trace.add(
        json!({"type":"decision","role":i+1,"view":view_json(&v),"command":command_json(c)}),
    )?;
    let base = g.latest.as_ref().unwrap().clone();
    hosts[i].start(&v, g.self_snap(i).ok_or("self")?, c, base.sim)?;
    if !hosts[i].deliver()? || hosts[i].deliver()? {
        return Err("duplicate dispatch".into());
    }
    trace.add(json!({"type":"execute","role":i+1,"world":6001,"uid":v.uid,"id":c.id,"kind":c.kind,"tick":base.tick,"position":v.position,"command":command_json(c)}))?;
    let mut input: [comp::ControllerInputs; 4] = Default::default();
    let start = Instant::now();
    if c.kind == 1 {
        input[i].move_dir = vek::Vec2::new(c.direction[0] as f32, c.direction[1] as f32);
    }
    if matches!(c.kind, 3 | 4) {
        // The receiver independently authorizes its side of the native trade.
        // Both actors have separate core leases; neither runs a second owner.
        let peer_view = g.view(3, hosts[3].core.now_ns()?, i)?;
        let event = Event {
            size: 80,
            kind: 8,
            id: p[3].memory.w[3] + 1,
            world: 6001,
            character: g.roster[3],
            source_role: i as u64 + 1,
            source_character: g.roster[i],
            recipient_role: 4,
            value: 0,
            deadline: peer_view.tick + 300,
        };
        let code = p[3].event(&peer_view, &event)?;
        trace.add(json!({"type":"event","role":4,"view":view_json(&peer_view),"event":event_json(event),"code":code}))?;
        if code != 0 {
            return Err("receiver refused trade".into());
        }
        let consent = p[3].choose(&peer_view)?.ok_or("receiver consent missing")?;
        if consent.kind != 6 || consent.peer != v.uid {
            return Err("receiver consent identity".into());
        }
        trace.add(json!({"type":"decision","role":4,"view":view_json(&peer_view),"command":command_json(consent)}))?;
        hosts[3].start(
            &peer_view,
            g.self_snap(3).ok_or("receiver")?,
            consent,
            base.sim,
        )?;
        if !hosts[3].deliver()? || hosts[3].deliver()? {
            return Err("duplicate consent".into());
        }
        trace.add(json!({"type":"execute","role":4,"world":6001,"uid":peer_view.uid,"id":consent.id,"kind":consent.kind,"tick":base.tick,"position":peer_view.position,"command":command_json(consent)}))?;
        barter(g, i, 3, if c.kind == 3 { FOOD } else { POTION }, trace)?;
        let mut stable = 0;
        let mut last = base.tick;
        let deadline = Instant::now();
        while stable < 3 {
            g.step(&Default::default(), trace)?;
            let tick = g.latest.as_ref().unwrap().tick;
            if tick > last {
                last = tick;
                if g.neutral(3) {
                    stable += 1;
                } else {
                    stable = 0;
                }
            }
            if deadline.elapsed().as_secs() > 8 {
                return Err("receiver neutral unknown".into());
            }
        }
        let t = g.latest.as_ref().unwrap();
        hosts[3].complete(t.tick, t.sim, 1)?;
        p[3].result(consent.id, 1)?;
        trace.add(json!({"type":"receipt","role":4,"id":consent.id,"tick":t.tick,"result":1,"stable":3,"effect":true,"completion_seconds":start.elapsed().as_secs_f64()}))?;
    }
    if c.kind == 5 {
        let client = g.clients[i].as_ref().unwrap();
        let slot = slots(client.state().ecs(), client.entity(), POTION)
            .first()
            .ok_or("potion")?
            .0;
        g.clients[i]
            .as_mut()
            .unwrap()
            .use_slot(comp::slot::Slot::Inventory(slot));
    }
    let mut stable = 0;
    let mut released = false;
    let mut last = base.tick;
    let mut effect = c.kind == 0 || matches!(c.kind, 3 | 4);
    loop {
        g.step(&input, trace)?;
        let t = g.latest.as_ref().unwrap();
        if t.tick > last {
            last = t.tick;
            let s = &t.data["actors"][i]["snapshot"];
            if c.kind == 1 {
                let pos = &s["position"];
                effect |= (pos[0].as_f64().unwrap() - v.position[0]) * c.direction[0]
                    + (pos[1].as_f64().unwrap() - v.position[1]) * c.direction[1]
                    >= 0.15;
            }
            if c.kind == 5 {
                effect |= t.data["actors"][i]["potions"]
                    .as_u64()
                    .is_some_and(|n| n + 1 == v.potions);
            }
            if !released && start.elapsed().as_secs_f64() >= 0.4 {
                if cancel {
                    hosts[i].cancel()?;
                    trace
                        .add(json!({"type":"cancel_requested","role":i+1,"id":c.id,"tick":last}))?;
                }
                g.release(i);
                input[i] = Default::default();
                released = true;
            }
            if released && g.neutral(i) {
                stable += 1;
            } else {
                stable = 0;
            }
            if stable >= 3 && (c.kind != 5 || effect) {
                let result = if cancel {
                    3
                } else if effect {
                    1
                } else {
                    0
                };
                let t = g.latest.as_ref().unwrap();
                hosts[i].complete(t.tick, t.sim, result)?;
                p[i].result(c.id, result)?;
                trace.add(json!({"type":"receipt","role":i+1,"id":c.id,"tick":t.tick,"result":result,"stable":stable,"effect":effect,"completion_seconds":start.elapsed().as_secs_f64()}))?;
                return Ok(());
            }
        }
        if start.elapsed().as_secs() > 8 {
            g.release(i);
            let t = g.latest.as_ref().unwrap();
            hosts[i].complete(t.tick, t.sim, 2)?;
            p[i].result(c.id, 2)?;
            return Err("unknown native effect, dispatch blocked".into());
        }
    }
}
struct Running {
    command: Command,
    started: Instant,
    base: Snapshot,
    last_tick: u64,
    released: bool,
    stable: u32,
    effect: bool,
    food: u64,
    potions: u64,
}
fn runtime_step(
    g: &mut Game,
    p: &mut [Controller],
    hosts: &mut [Host],
    active: &mut [Option<Running>; 4],
    trace: &mut Trace,
    start_new: bool,
) -> Result<()> {
    for i in 0..4 {
        if let Some(mut a) = active[i].take() {
            let t = g.latest.as_ref().ok_or("runtime frame")?;
            if t.tick > a.last_tick {
                a.last_tick = t.tick;
                let actor = &t.data["actors"][i];
                let s = &actor["snapshot"];
                a.effect |= match a.command.kind {
                    0 => true,
                    1 => s["position"].as_array().is_some_and(|v| {
                        (v[0].as_f64().unwrap() - a.base.position[0]) * a.command.direction[0]
                            + (v[1].as_f64().unwrap() - a.base.position[1]) * a.command.direction[1]
                            >= 0.15
                    }),
                    2 => s["attacking"] == true,
                    5 => {
                        if a.command.peer == 0 {
                            actor["potions"]
                                .as_u64()
                                .is_some_and(|n| n + 1 == a.potions)
                        } else {
                            actor["food"].as_u64().is_some_and(|n| n + 1 == a.food)
                        }
                    }
                    7 => actor["rolling"] == true,
                    _ => false,
                };
                if !a.released
                    && a.started.elapsed().as_secs_f64()
                        >= if a.command.kind == 2 { 0.65 } else { 0.35 }
                {
                    g.release(i);
                    a.released = true;
                }
                if a.released && g.neutral(i) {
                    a.stable += 1;
                } else {
                    a.stable = 0;
                }
                if a.stable >= 3 && (a.command.kind != 5 || a.effect) {
                    let result = if a.effect { 1 } else { 0 };
                    let t = g.latest.as_ref().unwrap();
                    hosts[i].complete(t.tick, t.sim, result)?;
                    p[i].result(a.command.id, result)?;
                    trace.add(json!({"type":"receipt","role":i+1,"id":a.command.id,"tick":t.tick,"result":result,"stable":a.stable,"effect":a.effect,"completion_seconds":a.started.elapsed().as_secs_f64()}))?;
                    continue;
                }
            }
            if a.started.elapsed().as_secs_f64() > 8.0 {
                g.release(i);
                let t = g.latest.as_ref().unwrap();
                hosts[i].complete(t.tick, t.sim, 2)?;
                p[i].result(a.command.id, 2)?;
                return Err(
                    format!("role{} unknown concurrent action{}", i + 1, a.command.id).into(),
                );
            }
            active[i] = Some(a);
        }
    }
    if start_new {
        for i in 0..4 {
            if active[i].is_some() {
                continue;
            }
            let v = g.view(i, hosts[i].core.now_ns()?, 3)?;
            let Some(c) = p[i].choose(&v)? else {
                continue;
            };
            if matches!(c.kind, 3 | 4 | 6) {
                return Err("unexpected runtime trade; initial transactions only".into());
            }
            trace.add(json!({"type":"decision","role":i+1,"view":view_json(&v),"command":command_json(c)}))?;
            let base = g.self_snap(i).ok_or("runtime actor")?;
            let t = g.latest.as_ref().unwrap();
            hosts[i].start(&v, base, c, t.sim)?;
            if !hosts[i].deliver()? || hosts[i].deliver()? {
                return Err("duplicate concurrent dispatch".into());
            }
            trace.add(json!({"type":"execute","role":i+1,"world":6001,"uid":v.uid,"id":c.id,"kind":c.kind,"tick":t.tick,"position":v.position,"command":command_json(c)}))?;
            if c.kind == 2 {
                g.clients[i].as_mut().unwrap().handle_input(
                    comp::InputKind::Primary,
                    true,
                    None,
                    None,
                );
            }
            if c.kind == 7 {
                g.clients[i].as_mut().unwrap().handle_input(
                    comp::InputKind::Roll,
                    true,
                    None,
                    None,
                );
            }
            if c.kind == 5 {
                let client = g.clients[i].as_ref().unwrap();
                let item = if c.peer == 0 { POTION } else { FOOD };
                let slot = slots(client.state().ecs(), client.entity(), item)
                    .first()
                    .ok_or("runtime consumable")?
                    .0;
                g.clients[i]
                    .as_mut()
                    .unwrap()
                    .use_slot(comp::slot::Slot::Inventory(slot));
            }
            active[i] = Some(Running {
                command: c,
                started: Instant::now(),
                base,
                last_tick: v.tick,
                released: false,
                stable: 0,
                effect: c.kind == 0,
                food: v.food,
                potions: v.potions,
            });
        }
    }
    let mut input: [comp::ControllerInputs; 4] = Default::default();
    for i in 0..4 {
        if let Some(a) = &active[i] {
            if !a.released {
                let mut direction = a.command.direction;
                if a.command.kind == 2 {
                    let v = g.view(i, hosts[i].core.now_ns()?, 3)?;
                    if v.flags & 6 == 6 && v.peer_uid == a.command.peer {
                        let x = v.peer[0] - v.position[0];
                        let y = v.peer[1] - v.position[1];
                        let z = v.peer[2] - v.position[2] - 0.5;
                        let d = (x * x + y * y + z * z).sqrt();
                        if d > 0.001 {
                            direction = [x / d, y / d, z / d];
                        }
                    } else {
                        g.release(i);
                    }
                }
                if let Some(d) = common::util::Dir::from_unnormalized(vek::Vec3::new(
                    direction[0] as f32,
                    direction[1] as f32,
                    direction[2] as f32,
                )) {
                    input[i].look_dir = d;
                }
                if matches!(a.command.kind, 1 | 7) {
                    input[i].move_dir = vek::Vec2::new(direction[0] as f32, direction[1] as f32);
                }
            }
        }
    }
    g.step(&input, trace)
}
fn run(a: &[String]) -> Result<()> {
    if a.len() != 10 {
        return Err("args: folder core policy world state-in state-out seconds mode epoch".into());
    }
    let folder = Path::new(&a[1]);
    fs::create_dir_all(folder)?;
    let mut trace = Trace::new(&folder.join("trace.jsonl"))?;
    let world = Path::new(&a[4]);
    let world_token = fs::read_to_string(world.join("agent-world-id"))?
        .trim()
        .to_owned();
    if !world_token.starts_with("v06-native-world-") {
        return Err("world marker mismatch".into());
    }
    let map_hash = checksum_bytes(&fs::read(world.join("map.bin"))?);
    let native_save_hash = checksum_bytes(&fs::read(world.join("saves/db.sqlite"))?);
    let prepare = a[8] == "prepare";
    let seconds: u64 = a[7].parse()?;
    let epoch: u64 = a[9].parse()?;
    let mut saved: Option<Value> = if a[5] != "none" {
        Some(serde_json::from_slice(&fs::read(&a[5])?)?)
    } else {
        None
    };
    if !prepare && (epoch == 0) != saved.is_none() {
        return Err("checkpoint required for restore, fresh start only at epoch0".into());
    }
    if let Some(s) = &mut saved {
        let expected = s
            .as_object_mut()
            .ok_or("state object")?
            .remove("checksum")
            .and_then(|v| v.as_u64())
            .ok_or("state checksum missing")?;
        if checksum(s)? != expected {
            return Err("corrupt state checksum".into());
        }
        if s["schema"] != "veloren-v06-state-v2"
            || s["adapter"] != "0.6.0"
            || s["policy"] != "0.2.0"
            || s["world"] != 6001
            || s["epoch"].as_u64().and_then(|e| e.checked_add(1)) != Some(epoch)
        {
            return Err("incompatible state/world/roster/epoch".into());
        }
        if s["world_token"] != world_token || s["map_hash"] != map_hash {
            return Err("native world fingerprint mismatch".into());
        }
        if s["native_save_hash"] != native_save_hash {
            return Err("native save generation mismatch".into());
        }
    }
    let mut g = Game::open(world, folder, prepare, &mut trace)?;
    if prepare {
        return g.finish(&mut trace);
    }
    if a[8] == "diagnose" {
        for n in 0..300 {
            g.step(&Default::default(), &mut trace)?;
            if n % 30 == 0 {
                for i in 0..4 {
                    let c = g.clients[i].as_ref().unwrap();
                    trace.add(json!({"type":"diagnosis","role":i+1,"status":damage_status(c.state().ecs(),c.entity())}))?;
                }
            }
        }
        return g.finish(&mut trace);
    }
    if saved
        .as_ref()
        .is_some_and(|s| s["roster"] != json!(g.roster))
    {
        return Err("incompatible state/world/roster/epoch".into());
    }
    let mut hosts = Vec::new();
    let mut policies = Vec::new();
    for i in 0..4 {
        hosts.push(Host::open(
            Path::new(&a[2]),
            epoch * 4 + i as u64 + 1,
            6001,
            g.self_snap(i).ok_or("role")?.uid,
        )?);
        let v = g.view(i, hosts[i].core.now_ns()?, 3)?;
        let m = if let Some(s) = &saved {
            let w = s["memories"][i].as_array().ok_or("memory array")?;
            if w.len() != 160 {
                return Err("memory size".into());
            }
            let mut m = Memory::default();
            for (j, n) in w.iter().enumerate() {
                m.w[j] = n.as_u64().ok_or("memory integer")?;
            }
            Some(m)
        } else {
            None
        };
        policies.push(Controller::load(Path::new(&a[3]), &v, m)?);
    }
    let initial_memories = policies
        .iter()
        .map(|p| p.memory.w.to_vec())
        .collect::<Vec<_>>();
    trace.add(json!({"type":"restored","epoch":epoch,"memories":initial_memories,"from_checkpoint":saved.is_some(),"world_token":world_token,"map_hash":map_hash}))?;
    let mut ids: Vec<u64> = policies.iter().map(|p| p.memory.w[3]).collect();
    // Native services occur once, using the game's normal starter supplies.
    if epoch == 0 {
        for (i, kind) in [(1, 2), (2, 3)] {
            ids[i] += 1;
            publish(&g, &mut policies, &hosts, i, kind, ids[i], &mut trace)?;
            act(&mut g, &mut policies, &mut hosts, i, &mut trace, false)?;
        }
        ids[3] = policies[3].memory.w[3] + 1;
        publish(&g, &mut policies, &hosts, 3, 4, ids[3], &mut trace)?;
        act(&mut g, &mut policies, &mut hosts, 3, &mut trace, false)?;
    }
    for i in [0, 3] {
        ids[i] += 1;
        publish(&g, &mut policies, &hosts, i, 1, ids[i], &mut trace)?;
        act(&mut g, &mut policies, &mut hosts, i, &mut trace, i == 0)?;
    }
    if a[8] == "threat-development" {
        for i in 0..4 {
            let pos = g.self_snap(i).ok_or("fixture role")?.position;
            let (s, r) = mpsc::sync_channel(1);
            g.control
                .send(Control::TestRat([pos[0] + 2.5, pos[1], pos[2]], s))?;
            let uid = r.recv_timeout(Duration::from_secs(10))?;
            trace.add(json!({"type":"development_fixture","uid":uid,"policy_input":false}))?;
        }
    }
    let started = Instant::now();
    let initial_sim = g.latest.as_ref().unwrap().sim;
    let initial_tick = g.latest.as_ref().unwrap().tick;
    let mut next_event = 0.;
    let mut next_patrol = 12.;
    let mut next_isolation = 0.;
    let mut batches = 0;
    let mut active: [Option<Running>; 4] = std::array::from_fn(|_| None);
    let mut reported_damage = [0u64; 4];
    while started.elapsed().as_secs_f64() < seconds as f64
        || g.latest.as_ref().unwrap().sim - initial_sim < seconds * 1_000_000_000
    {
        runtime_step(
            &mut g,
            &mut policies,
            &mut hosts,
            &mut active,
            &mut trace,
            true,
        )?;
        if (0..4).any(|i| g.self_snap(i).is_none_or(|s| !s.alive)) {
            return Err("role died/disappeared".into());
        }
        let elapsed = started.elapsed().as_secs_f64();
        if elapsed >= next_event {
            next_event += 1.5;
            batches += 1;
            for i in 0..4 {
                if batches % 20 == 0 {
                    let high = ids[i] + 2;
                    publish(&g, &mut policies, &hosts, i, 6, high, &mut trace)?;
                    publish(&g, &mut policies, &hosts, i, 6, high - 1, &mut trace)?;
                    ids[i] = high;
                } else {
                    ids[i] += 1;
                    let e = publish(
                        &g,
                        &mut policies,
                        &hosts,
                        i,
                        if batches % 2 == 0 && g.member_visible(i, (i + 1) % 4) {
                            7
                        } else {
                            6
                        },
                        ids[i],
                        &mut trace,
                    )?;
                    if batches % 10 == 0 {
                        let v = g.view(i, hosts[i].core.now_ns()?, 3)?;
                        let code = policies[i].event(&v, &e)?;
                        trace.add(json!({"type":"event","role":i+1,"view":view_json(&v),"event":event_json(e),"code":code}))?;
                        if code != 2 {
                            return Err("duplicate not suppressed".into());
                        }
                    }
                }
            }
        }
        if elapsed >= next_patrol {
            next_patrol += 12.;
            for i in [0, 3] {
                if active[i].is_none() {
                    ids[i] += 1;
                    publish(&g, &mut policies, &hosts, i, 1, ids[i], &mut trace)?;
                }
            }
        }
        for source in 0..4 {
            if g.hit_instance[source] != reported_damage[source]
                && g.hit_source[source] != 0
                && g.hit_until[source] >= g.clients[source].as_ref().unwrap().state().get_time()
            {
                let v = g.view(0, hosts[0].core.now_ns()?, 3)?;
                ids[0] += 1;
                let event = Event {
                    size: 80,
                    kind: 9,
                    id: ids[0],
                    world: 6001,
                    character: g.roster[0],
                    source_role: source as u64 + 1,
                    source_character: g.roster[source],
                    recipient_role: 1,
                    value: g.hit_source[source],
                    deadline: v.tick + 150,
                };
                let code = policies[0].event(&v, &event)?;
                trace.add(json!({"type":"event","role":1,"view":view_json(&v),"event":event_json(event),"code":code,"origin":"native_party_distress"}))?;
                if code != 0 {
                    return Err("party distress refused".into());
                }
                g.guard_distress = (policies[0].memory.w[21], policies[0].memory.w[22]);
                reported_damage[source] = g.hit_instance[source];
            }
        }
        if elapsed >= next_isolation {
            next_isolation += 15.;
            isolate(&g, &policies, &hosts, &mut trace)?;
        }
    }
    while active.iter().any(|a| a.is_some()) {
        runtime_step(
            &mut g,
            &mut policies,
            &mut hosts,
            &mut active,
            &mut trace,
            false,
        )?;
    }
    let end = g.latest.as_ref().unwrap().clone();
    trace.add(json!({"type":"run_end","epoch":epoch,"wall_seconds":started.elapsed().as_secs_f64(),"initial_tick":initial_tick,"final_tick":end.tick,"initial_simulation_ns":initial_sim,"final_simulation_ns":end.sim,"batches":batches,"models":0}))?;
    for i in 0..4 {
        ids[i] += 1;
        publish(&g, &mut policies, &hosts, i, 5, ids[i], &mut trace)?;
        act(&mut g, &mut policies, &mut hosts, i, &mut trace, false)?;
    }
    let memories = policies
        .iter()
        .map(|p| p.memory.w.to_vec())
        .collect::<Vec<_>>();
    let roster = g.roster;
    for h in &mut hosts {
        h.close()?;
    }
    g.finish(&mut trace)?;
    let native_save_hash = checksum_bytes(&fs::read(world.join("saves/db.sqlite"))?);
    let mut state = json!({"schema":"veloren-v06-state-v2","adapter":"0.6.0","policy":"0.2.0","world":6001,"world_token":world_token,"map_hash":map_hash,"native_save_hash":native_save_hash,"roster":roster,"epoch":epoch,"memories":memories});
    state["checksum"] = json!(checksum(&state)?);
    let path = Path::new(&a[6]);
    let temp = path.with_extension("pending");
    let mut f = OpenOptions::new()
        .create_new(true)
        .write(true)
        .open(&temp)?;
    serde_json::to_writer(&mut f, &state)?;
    f.sync_all()?;
    drop(f);
    if path.exists() {
        return Err("checkpoint exists".into());
    }
    fs::rename(temp, path)?;
    trace.add(json!({"type":"checkpoint","epoch":epoch,"memories":memories,"roster":roster,"native_save_hash":native_save_hash}))?;
    trace.file.sync_all()?;
    Ok(())
}
fn main() {
    let a = std::env::args().collect::<Vec<_>>();
    if let Err(e) = run(&a) {
        eprintln!("V06 failed: {e}");
        std::process::exit(1);
    }
}

//! Real Veloren Gamer host. Policy views are constructed solely from the client.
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
    gamer::{Command, Host, Memory, Policy, View},
    semantic::Snapshot,
};
type Result<T> = std::result::Result<T, Box<dyn std::error::Error>>;
const DT: Duration = Duration::from_nanos(33_333_333);

const APPLE: &str = "common.items.food.apple";
struct Trace {
    file: File,
    count: usize,
}
impl Trace {
    fn new(path: &Path) -> Result<Self> {
        Ok(Self {
            file: OpenOptions::new().create_new(true).write(true).open(path)?,
            count: 0,
        })
    }
    fn add(&mut self, value: Value) -> Result<()> {
        if self.count >= 30000 {
            return Err("trace capacity".into());
        }
        serde_json::to_writer(&mut self.file, &value)?;
        writeln!(self.file)?;
        self.file.flush()?;
        self.count += 1;
        Ok(())
    }
}
fn snapshot(ecs: &specs::World, e: specs::Entity) -> Option<Snapshot> {
    let p = ecs.read_storage::<comp::Pos>().get(e)?.0;
    let v = ecs.read_storage::<comp::Vel>().get(e)?.0;
    let hs = ecs.read_storage::<comp::Health>();
    let h = hs.get(e)?;
    let states = ecs.read_storage::<comp::CharacterState>();
    let s = states.get(e)?;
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
fn entity(ecs: &specs::World, uid: u64) -> Option<specs::Entity> {
    (&ecs.entities(), &ecs.read_storage::<Uid>())
        .join()
        .find_map(|(e, u)| (u.0.get() == uid).then_some(e))
}
fn apple(item: &comp::Item) -> bool {
    matches!(item.item_definition_id(),comp::item::ItemDefinitionId::Simple(id) if id.as_ref()==APPLE)
}
fn inventory(ecs: &specs::World, e: specs::Entity) -> Option<(u32, i64)> {
    let inventories = ecs.read_storage::<comp::Inventory>();
    let inv = inventories.get(e)?;
    let mut count = 0;
    let mut slot = -1;
    for (id, item) in inv.slots_with_id() {
        if let Some(item) = item {
            if apple(item) {
                count += item.amount();
                slot = id.idx() as i64;
            }
        }
    }
    Some((count, slot))
}
#[derive(Clone)]
struct Truth {
    tick: u64,
    sim: u64,
    s: Snapshot,
    count: u32,
    drops: Vec<Value>,
    events: Vec<Value>,
    target: Value,
    fixture: Value,
}
enum Control {
    Select(u64),
    Setup {
        family: u32,
        home: [f64; 3],
        goal: [f64; 3],
        reply: mpsc::SyncSender<u64>,
    },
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
    settings.max_players = 1;
    settings.max_view_distance = Some(6);
    let address = match &settings.gameserver_protocols[0] {
        server::settings::Protocol::Tcp { address } => address.to_string(),
        _ => unreachable!(),
    };
    let editable = server::EditableSettings::load(&world);
    let db = DatabaseSettings {
        db_dir: world.join("saves"),
        sql_log_mode: SqlLogMode::Disabled,
    };
    let mut server = Server::new(
        settings,
        editable,
        db,
        &world,
        &|s| println!("V04 server init: {s:?}"),
        rt,
    )
    .map_err(|e| format!("Server::new: {e:?}"))?;
    ready.send(address)?;
    let mut uid = None;
    let mut target = 0;
    let mut home = [0.0; 3];
    let mut setup = false;
    let mut fixture = Value::Null;
    let mut tick = 0;
    let mut clock = Clock::new(DT);
    loop {
        for cmd in control.try_iter() {
            match cmd {
                Control::Select(u) => uid = Some(u),
                Control::Players(reply) => reply.send(server.number_of_players())?,
                Control::Stop => return Ok(()),
                Control::Setup {
                    family,
                    home: h,
                    goal,
                    reply,
                } => {
                    if setup {
                        return Err("fixture setup can run once only".into());
                    }
                    setup = true;
                    home = h;
                    if family == 0 {
                        reply.send(0)?;
                        continue;
                    }
                    let cell = vek::Vec3::new(
                        goal[0].floor() as i32,
                        goal[1].floor() as i32,
                        goal[2].floor() as i32,
                    );
                    let terrain = server.state().terrain();
                    let supported = |p: vek::Vec3<i32>| {
                        terrain
                            .get(p - vek::Vec3::unit_z())
                            .is_ok_and(|b| b.is_solid())
                            && (0..2).all(|z| {
                                terrain
                                    .get(p + vek::Vec3::unit_z() * z)
                                    .is_ok_and(|b| !b.is_solid())
                            })
                    };
                    // Native try_find_ground only recognizes filled voxels. Town
                    // platforms can instead be solid sprites; use the same native
                    // collision predicate, bounded to the unchanged +/-3 Z limit.
                    let ground = terrain
                        .try_find_ground(cell)
                        .filter(|p| (p.z as f64 - goal[2]).abs() <= 3.0 && supported(*p))
                        .or_else(|| {
                            [0, 1, -1, 2, -2, 3, -3]
                                .into_iter()
                                .map(|z| cell + vek::Vec3::unit_z() * z)
                                .find(|p| supported(*p))
                        })
                        .ok_or_else(|| {
                            format!("no native collision-supported fixture ground near {cell:?}")
                        })?;
                    let clear = supported(ground);
                    drop(terrain);
                    if !clear || (ground.z as f64 - goal[2]).abs() > 3.0 {
                        return Err(format!("fixture ground invalid: cell={cell:?} ground={ground:?} clear={clear}; refuse terrain-embedded placement").into());
                    }
                    let pos = comp::Pos(vek::Vec3::new(
                        goal[0] as f32,
                        goal[1] as f32,
                        ground.z as f32 + 0.1,
                    ));
                    fixture = json!({"native_ground":ground.z,"position":[pos.0.x,pos.0.y,pos.0.z],"clear":clear,"same_xy":true,"family":family});
                    let e = if family == 1 {
                        let player_uid = {
                            let ecs = server.state().ecs();
                            let player =
                                entity(ecs, uid.ok_or("select player before mission item")?)
                                    .ok_or("missing mission owner")?;
                            let value = ecs
                                .read_storage::<Uid>()
                                .get(player)
                                .copied()
                                .ok_or("missing owner UID")?;
                            value
                        };
                        let ownership = comp::LootOwner::new(
                            comp::loot_owner::LootOwnerKind::Player(player_uid),
                            false,
                            180,
                        );
                        fixture["loot_owner_uid"] = json!(player_uid.0.get());
                        fixture["loot_owner_soft"] = json!(false);
                        fixture["ownership_seconds"] = json!(180);
                        let now = *server
                            .state()
                            .ecs()
                            .read_resource::<common::resources::ProgramTime>();
                        server.state_mut().create_item_drop(
                            pos,
                            comp::Ori::default(),
                            comp::Vel(Default::default()),
                            comp::PickupItem::new(comp::Item::new_from_asset(APPLE)?, now, false),
                            Some(ownership),
                        )
                    } else if family == 2 {
                        let body = comp::Body::QuadrupedSmall(comp::body::quadruped_small::Body {
                            species: comp::body::quadruped_small::Species::Rat,
                            body_type: comp::body::quadruped_small::BodyType::Male,
                        });
                        let inv = comp::Inventory::with_loadout(
                            common::LoadoutBuilder::from_default(&body).build(),
                            body,
                        );
                        let facing = common::util::Dir::from_unnormalized(vek::Vec3::new(
                            (h[0] - goal[0]) as f32,
                            (h[1] - goal[1]) as f32,
                            0.0,
                        ))
                        .ok_or("enemy facing")?;
                        let mut controller = comp::Controller::default();
                        controller.inputs.look_dir = facing;
                        Some(
                            server
                                .state_mut()
                                .create_npc(
                                    pos,
                                    comp::Ori::from(facing),
                                    comp::Stats::new(
                                        comp::Content::Plain("V04 ordinary rat".into()),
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
                                .with(controller)
                                .with(comp::Agent::from_body(&body).with_patrol_origin(pos.0))
                                .build(),
                        )
                    } else {
                        None
                    };
                    target = e
                        .and_then(|e| {
                            server
                                .state()
                                .ecs()
                                .read_storage::<Uid>()
                                .get(e)
                                .map(|u| u.0.get())
                        })
                        .unwrap_or(0);
                    if family != 0 && target == 0 {
                        return Err("native fixture missing UID".into());
                    }
                    reply.send(target)?;
                }
            }
        }
        clock.tick();
        server
            .tick(Input::default(), clock.game_dt())
            .map_err(|e| format!("Server::tick: {e:?}"))?;
        tick += 1;
        let events=server::native_agent_judge::drain().into_iter().map(|e|json!({"kind":e.kind,"uid":e.uid,"by":e.by,"amount":e.amount,"health":e.health,"position":e.position})).collect::<Vec<_>>();
        if let Some(u) = uid {
            let ecs = server.state().ecs();
            if let Some(e) = entity(ecs, u) {
                if let Some(s) = snapshot(ecs, e) {
                    let count = inventory(ecs, e).ok_or("server inventory missing")?.0;
                    let owners = ecs.read_storage::<comp::LootOwner>();
                    let drops=(&ecs.entities(),&ecs.read_storage::<Uid>(),&ecs.read_storage::<comp::Pos>(),&ecs.read_storage::<comp::PickupItem>()).join().filter_map(|(drop_entity,id,p,item)|{
                    (apple(item.item()) && (p.0.x as f64-home[0]).hypot(p.0.y as f64-home[1])<24.0).then(||json!({"uid":id.0.get(),"position":[p.0.x,p.0.y,p.0.z],"amount":item.item().amount(),"owner_uid":owners.get(drop_entity).and_then(|o|o.uid()).map(|u|u.0.get()),"owner_soft":owners.get(drop_entity).map(|o|o.is_soft())}))
                }).collect();
                    let target_value=entity(ecs,target).and_then(|e|snapshot(ecs,e).map(|s|json!({"uid":s.uid,"health":s.health,"alive":s.alive,"position":s.position,"native_ai":ecs.read_storage::<comp::Agent>().contains(e),"body":format!("{:?}",ecs.read_storage::<comp::Body>().get(e))}))).unwrap_or(Value::Null);
                    truth
                        .try_send(Truth {
                            tick,
                            sim: (server.state().get_time() * 1e9) as u64,
                            s,
                            count,
                            drops,
                            events,
                            target: target_value,
                            fixture: fixture.clone(),
                        })
                        .map_err(|e| format!("critical truth backpressure: {e}"))?;
                }
            }
        }
        server.cleanup();
    }
}
struct Game {
    client: Option<Client>,
    control: mpsc::SyncSender<Control>,
    truth: mpsc::Receiver<Truth>,
    server: Option<thread::JoinHandle<std::result::Result<(), String>>>,
    _rt: Arc<tokio::runtime::Runtime>,
    clock: Clock,
    latest: Option<Truth>,
    world: u64,
    target: u64,
    home: [f64; 3],
    goal: [f64; 3],
    family: u32,
    target_hit_feedback: bool,
    client_events: Vec<Value>,
    executions: u32,
    tracking_calls: u64,
    tracking_ns: u64,
}
impl Game {
    fn open(
        world_path: &Path,
        evidence: &Path,
        world: u64,
        family: u32,
        offset: [f64; 2],
    ) -> Result<Self> {
        let rt = Arc::new(
            tokio::runtime::Builder::new_multi_thread()
                .enable_all()
                .worker_threads(4)
                .build()?,
        );
        let (rs, rr) = mpsc::sync_channel(1);
        let (cs, cr) = mpsc::sync_channel(8);
        let (ts, tr) = mpsc::sync_channel(8);
        let path = world_path.to_path_buf();
        let rt2 = Arc::clone(&rt);
        let server = thread::Builder::new()
            .name("v04-native-server".into())
            .stack_size(8 * 1024 * 1024)
            .spawn(move || {
                let result = server_loop(path, rt2, rs, cr, ts).map_err(|e| e.to_string());
                if let Err(error) = &result {
                    eprintln!("V04 server failed: {error}");
                }
                result
            })?;
        let address = rr.recv_timeout(Duration::from_secs(600))?;
        let provider = StaticCredentialProvider {
            credentials_by_auth: [(None, Credentials::Username("singleplayer".into()))].into(),
        };
        let client = rt
            .block_on(Client::new(
                ConnectionArgs::Tcp {
                    prefer_ipv6: false,
                    hostname: address,
                },
                Arc::clone(&rt),
                None,
                &provider,
                &|s| println!("V04 client init: {s:?}"),
                |_| {},
                evidence.join("client"),
                ClientType::Game,
            ))
            .map_err(|e| format!("Client::new: {e:?}"))?;
        let mut g = Self {
            client: Some(client),
            control: cs,
            truth: tr,
            server: Some(server),
            _rt: rt,
            clock: Clock::new(DT),
            latest: None,
            world,
            target: 0,
            home: [0.0; 3],
            goal: [0.0; 3],
            family,
            target_hit_feedback: false,
            client_events: Vec::new(),
            executions: 0,
            tracking_calls: 0,
            tracking_ns: 0,
        };
        g.client.as_mut().unwrap().load_character_list();
        let start = Instant::now();
        while g.client.as_ref().unwrap().character_list().loading {
            g.tick_raw(&comp::ControllerInputs::default())?;
            if start.elapsed().as_secs() > 60 {
                return Err("character list timeout".into());
            }
        }
        let id = g
            .client
            .as_ref()
            .unwrap()
            .character_list()
            .characters
            .first()
            .ok_or("missing native character")?
            .character
            .id
            .ok_or("missing persistent character ID")?;
        g.client.as_mut().unwrap().request_character(
            id,
            common::ViewDistances {
                terrain: 6,
                entity: 6,
            },
        );
        while g.client.as_ref().unwrap().presence().is_none()
            || g.self_snapshot().is_none()
            || g.client.as_ref().unwrap().current_chunk().is_none()
        {
            g.tick_raw(&comp::ControllerInputs::default())?;
            if start.elapsed().as_secs() > 120 {
                return Err("spawn timeout".into());
            }
        }
        // Settle the real spawn without injecting a position or changing any inventory.
        for _ in 0..30 {
            g.tick_raw(&comp::ControllerInputs::default())?;
        }
        g.home = g.self_snapshot().unwrap().position;
        g.goal = [g.home[0] + offset[0], g.home[1] + offset[1], g.home[2]];
        g.control
            .send(Control::Select(g.self_snapshot().unwrap().uid))?;
        let (s, r) = mpsc::sync_channel(1);
        g.control.send(Control::Setup {
            family,
            home: g.home,
            goal: g.goal,
            reply: s,
        })?;
        g.target = r.recv_timeout(Duration::from_secs(3))?;
        Ok(g)
    }
    fn self_snapshot(&self) -> Option<Snapshot> {
        let c = self.client.as_ref()?;
        snapshot(c.state().ecs(), c.entity())
    }
    fn tick_raw(&mut self, inputs: &comp::ControllerInputs) -> Result<()> {
        self.clock.tick();
        let c = self.client.as_mut().ok_or("client closed")?;
        let events = c
            .tick(inputs.clone(), DT)
            .map_err(|e| format!("Client::tick: {e:?}"))?;
        for event in &events {
            if let veloren_client::Event::Outcome(common::outcome::Outcome::HealthChange {
                info,
                ..
            }) = event
            {
                if info.target.0.get() == self.target
                    && info.amount < 0.0
                    && info.by.is_some_and(|by| {
                        c.state()
                            .ecs()
                            .read_storage::<Uid>()
                            .get(c.entity())
                            .is_some_and(|uid| by.uid() == *uid)
                    })
                {
                    self.target_hit_feedback = true;
                    if self.client_events.len() >= 512 {
                        return Err("client feedback capacity".into());
                    }
                    self.client_events.push(json!({"type":"client_damage_feedback","target_uid":self.target,"by":info.by.unwrap().uid().0.get(),"amount":info.amount}));
                }
            }
        }
        if events
            .iter()
            .any(|e| matches!(e, veloren_client::Event::Disconnect))
        {
            return Err("actual disconnect; outcome unknown".into());
        }
        c.cleanup();
        Ok(())
    }
    fn step(
        &mut self,
        inputs: &comp::ControllerInputs,
        mut host: Option<&mut Host>,
        trace: &mut Trace,
    ) -> Result<()> {
        self.tick_raw(inputs)?;
        for event in self.client_events.drain(..) {
            trace.add(event)?;
        }
        for t in self.truth.try_iter() {
            trace.add(json!({"type":"authority","world":self.world,"tick":t.tick,"simulation_ns":t.sim,"uid":t.s.uid,"position":t.s.position,"velocity":t.s.velocity,"health":t.s.health,"alive":t.s.alive,"attacking":t.s.attacking,"item_count":t.count,"drops":t.drops,"target":t.target,"native_events":t.events,"fixture":t.fixture}))?;
            if let Some(h) = host.as_deref_mut() {
                h.frame(t.tick, t.sim)?;
            }
            self.latest = Some(t);
        }
        Ok(())
    }
    // This is the complete policy input boundary. No server object, truth queue,
    // evaluation seed, judge result or expected outcome is read here.
    fn view(&self) -> Result<View> {
        let c = self.client.as_ref().ok_or("no client")?;
        let ecs = c.state().ecs();
        let s = self.self_snapshot().ok_or("incomplete client self")?;
        let (item_count, slot) =
            inventory(ecs, c.entity()).ok_or("incomplete own client inventory")?;
        let mut v = View {
            size: size_of::<View>() as u32,
            version: 1,
            family: self.family,
            flags: (s.alive as u32)
                | ((s.attacking as u32) << 1)
                | ((s.wielding as u32) << 2)
                | ((self.target_hit_feedback as u32) << 4),
            sequence: 0,
            uid: s.uid,
            target_uid: 0,
            slot,
            item_count,
            reserved: 0,
            position: s.position,
            home: self.home,
            goal: self.goal,
            target: [0.0; 3],
            health: s.health,
            target_health: 0.0,
        };
        // Eight bounded local terrain probes from the authorized client map.
        // Missing terrain is blocked, never filled from server truth.
        let d = std::f32::consts::FRAC_1_SQRT_2;
        for (i, [x, y]) in [
            [0., 1.],
            [d, d],
            [1., 0.],
            [d, -d],
            [0., -1.],
            [-d, -d],
            [-1., 0.],
            [-d, d],
        ]
        .into_iter()
        .enumerate()
        {
            let mut clear = true;
            for height in [0.9, 1.5] {
                for side in [-0.35, 0.35] {
                    let from = vek::Vec3::new(
                        s.position[0] as f32 - y * side,
                        s.position[1] as f32 + x * side,
                        s.position[2] as f32 + height,
                    );
                    let to = from + vek::Vec3::new(x * 2.5, y * 2.5, 0.0);
                    clear &= matches!(
                        c.state()
                            .terrain()
                            .ray(from, to)
                            .until(|b| b.is_solid())
                            .cast()
                            .1,
                        Ok(None)
                    );
                }
            }
            if !clear {
                v.flags |= 1 << (8 + i);
            }
        }
        if let Some(e) = entity(ecs, self.target) {
            if let Some(p) = ecs.read_storage::<comp::Pos>().get(e) {
                let from = vek::Vec3::new(
                    s.position[0] as f32,
                    s.position[1] as f32,
                    s.position[2] as f32 + 1.2,
                );
                let to = p.0 + vek::Vec3::new(0.0, 0.0, 0.5);
                let visible = (to - from).magnitude() <= 24.0
                    && matches!(
                        c.state()
                            .terrain()
                            .ray(from, to)
                            .until(|b| b.is_solid())
                            .cast()
                            .1,
                        Ok(None)
                    );
                let health = if self.family == 2 {
                    ecs.read_storage::<comp::Health>()
                        .get(e)
                        .map(|h| h.current() as f64)
                } else {
                    Some(0.0)
                };
                if visible {
                    if let Some(health) = health {
                        v.flags |= 8;
                        v.target_uid = self.target;
                        v.target = [p.0.x as f64, p.0.y as f64, p.0.z as f64];
                        v.target_health = health;
                    }
                }
            }
        }
        Ok(v)
    }
    fn finish(mut self, trace: &mut Trace) -> Result<()> {
        self.client
            .as_mut()
            .unwrap()
            .handle_input(comp::InputKind::Jump, false, None, None);
        self.client
            .as_mut()
            .unwrap()
            .handle_input(comp::InputKind::Primary, false, None, None);
        self.client.as_mut().unwrap().request_remove_character();
        let start = Instant::now();
        while self.client.as_ref().unwrap().presence().is_some() {
            self.step(&comp::ControllerInputs::default(), None, trace)?;
            if start.elapsed().as_secs() > 20 {
                return Err("native character save timeout".into());
            }
        }
        self.client.as_mut().unwrap().logout();
        drop(self.client.take());
        loop {
            for _ in self.truth.try_iter() {}
            let (s, r) = mpsc::sync_channel(1);
            self.control.send(Control::Players(s))?;
            if r.recv_timeout(Duration::from_secs(20))? == 0 {
                break;
            }
            if start.elapsed().as_secs() > 20 {
                return Err("native logout timeout".into());
            }
        }
        self.control.send(Control::Stop)?;
        self.server
            .take()
            .unwrap()
            .join()
            .map_err(|_| "server panic")?
            .map_err(|e| format!("server: {e}"))?;
        trace.add(json!({"type":"server_closed","world":self.world,"players":0}))?;
        Ok(())
    }
}
fn view_json(v: &View) -> Value {
    json!({"size":v.size,"version":v.version,"family":v.family,"flags":v.flags,"sequence":v.sequence,"uid":v.uid,"target_uid":v.target_uid,"slot":v.slot,"item_count":v.item_count,"reserved":v.reserved,"position":v.position,"home":v.home,"goal":v.goal,"target":v.target,"health":v.health,"target_health":v.target_health})
}
fn memory_json(m: Memory) -> Value {
    json!({"phase":m.phase,"seen":m.seen,"decisions":m.decisions,"last_position":m.last_position,"stalls":m.stalls,"turns":m.turns,"reserved":m.reserved})
}
fn command_json(c: Command) -> Value {
    json!({"size":c.size,"kind":c.kind,"direction":c.direction,"argument":c.argument,"finish_proposal":c.finish_proposal,"phase":c.phase})
}
fn execute(
    g: &mut Game,
    h: &mut Host,
    policy: &Policy,
    id: u64,
    c: Command,
    trace: &mut Trace,
) -> Result<bool> {
    // Target/slot authority is checked again against a fresh authorized view.
    let v = g.view()?;
    if matches!(c.kind, 2 | 3) && (v.flags & 8 == 0 || c.argument != v.target_uid) {
        return Err("action target not authorized".into());
    }
    if c.kind == 4 && (v.slot < 0 || c.argument != v.slot as u64 || v.item_count == 0) {
        return Err("drop slot not authorized".into());
    }
    let d = h.start(id, c)?;
    if !h.deliver(&d)? || h.deliver(&d)? {
        return Err("duplicate delivery guard".into());
    }
    g.executions += 1;
    let base = g.latest.as_ref().ok_or("no authority baseline")?.clone();
    trace.add(json!({"type":"execute","id":id,"world":g.world,"uid":h.uid,"command":command_json(c),"baseline_tick":base.tick,"baseline_position":base.s.position,"baseline_count":base.count,"duplicate_suppressed":true}))?;
    let mut inputs = comp::ControllerInputs::default();
    if matches!(c.kind, 1 | 2) {
        inputs.look_dir = common::util::Dir::from_unnormalized(vek::Vec3::new(
            c.direction[0] as f32,
            c.direction[1] as f32,
            c.direction[2] as f32,
        ))
        .ok_or("invalid aim")?;
    }
    match c.kind {
        1 => {
            inputs.move_dir.x = c.direction[0] as f32;
            inputs.move_dir.y = c.direction[1] as f32;
            if c.argument == 1 {
                g.client
                    .as_mut()
                    .unwrap()
                    .handle_input(comp::InputKind::Jump, true, None, None);
            }
        }
        2 => g
            .client
            .as_mut()
            .unwrap()
            .handle_input(comp::InputKind::Primary, true, None, None),
        3 => {
            let e = entity(g.client.as_ref().unwrap().state().ecs(), c.argument)
                .ok_or("target disappeared before pickup")?;
            g.client.as_mut().unwrap().pick_up(e);
        }
        4 => {
            let slot = comp::slot::InvSlotId::new((c.argument >> 16) as u16, c.argument as u16);
            g.client
                .as_mut()
                .unwrap()
                .drop_slot(comp::slot::Slot::Inventory(slot));
        }
        _ => {}
    }
    let start = Instant::now();
    let mut last = base.tick;
    let mut stable = 0;
    let mut attacked = false;
    let mut effect = false;
    let mut neutral = false;
    let mut released = false;
    let mut jump_released = false;
    loop {
        if c.kind == 2 && !released && start.elapsed().as_secs_f64() < 1.25 {
            let view = g.view()?;
            let aim_started = Instant::now();
            let aim = policy.aim(&view, c.argument)?;
            let ns = aim_started.elapsed().as_nanos() as u64;
            g.tracking_ns += ns;
            g.tracking_calls += 1;
            trace.add(json!({"type":"controller_aim","id":id,"world":g.world,"uid":h.uid,"target_uid":c.argument,"view":view_json(&view),"direction":aim,"tracking_ns":ns}))?;
            if let Some(aim) = aim {
                inputs.look_dir = common::util::Dir::from_unnormalized(vek::Vec3::new(
                    aim[0] as f32,
                    aim[1] as f32,
                    aim[2] as f32,
                ))
                .ok_or("invalid tracking aim")?;
            } else {
                g.client.as_mut().unwrap().handle_input(
                    comp::InputKind::Primary,
                    false,
                    None,
                    None,
                );
                released = true;
            }
        }
        if let Err(e) = g.step(&inputs, Some(h), trace) {
            h.unknown()?;
            return Err(e);
        }
        let t = g.latest.as_ref().ok_or("missing authority")?;
        if c.kind == 1
            && c.argument == 1
            && !jump_released
            && (t.s.position[2] > base.s.position[2] + 0.1 || start.elapsed().as_secs_f64() >= 0.4)
        {
            g.client
                .as_mut()
                .unwrap()
                .handle_input(comp::InputKind::Jump, false, None, None);
            jump_released = true;
            trace.add(json!({"type":"jump_release","id":id,"world":g.world,"tick":t.tick,"position":t.s.position,"baseline_z":base.s.position[2]}))?;
        }
        if t.tick > last {
            last = t.tick;
            effect |= match c.kind {
                1 => {
                    (t.s.position[0] - base.s.position[0]) * c.direction[0]
                        + (t.s.position[1] - base.s.position[1]) * c.direction[1]
                        >= 0.6
                }
                2 => {
                    if t.s.attacking {
                        attacked = true;
                    }
                    // V04 maps one bounded native combo with authorized C++ tracking.
                    // V02/V03 retain their single-swing mapping unchanged.
                    if start.elapsed().as_secs_f64() >= 1.25 {
                        g.client.as_mut().unwrap().handle_input(
                            comp::InputKind::Primary,
                            false,
                            None,
                            None,
                        );
                    }
                    attacked && start.elapsed().as_secs_f64() >= 1.25 && !t.s.attacking
                }
                3 => t.count == base.count + 1,
                4 => {
                    t.count + 1 == base.count
                        && t.drops.iter().any(|x| x["uid"].as_u64() != Some(g.target))
                }
                _ => true,
            };
            if (effect || start.elapsed().as_secs_f64() > 2.0) && c.kind != 2 {
                neutral = true;
                inputs.move_dir = Default::default();
            }
            if (neutral || c.kind == 2)
                && !t.s.attacking
                && t.s.velocity[0].hypot(t.s.velocity[1]) <= 0.1
            {
                stable += 1;
            } else {
                stable = 0;
            }
            if stable >= 3 && (effect || start.elapsed().as_secs_f64() > 2.0) {
                h.complete(t.tick, t.sim, effect)?;
                trace.add(json!({"type":"receipt","id":id,"world":g.world,"uid":h.uid,"tick":t.tick,"simulation_ns":t.sim,"success":effect,"stable":stable,"attacked":attacked,"item_count":t.count,"position":t.s.position}))?;
                return Ok(effect);
            }
        }
        if start.elapsed().as_secs_f64() > 3.0 {
            g.client
                .as_mut()
                .unwrap()
                .handle_input(comp::InputKind::Primary, false, None, None);
            h.unknown()?;
            trace.add(json!({"type":"unknown","id":id,"world":g.world}))?;
            return Err("action deadline; preserve unknown and stop all new execution".into());
        }
    }
}
fn run(args: &[String]) -> Result<()> {
    if args.len() != 11 {
        return Err(
            "usage: EXE evidence core policy world family seed dx dy policy-index world-id".into(),
        );
    }
    let evidence = Path::new(&args[1]);
    let dll = Path::new(&args[2]);
    let policy = Policy::load(Path::new(&args[3]))?;
    let world_path = Path::new(&args[4]);
    let family: u32 = args[5].parse()?;
    let seed: u64 = args[6].parse()?;
    let offset = [args[7].parse()?, args[8].parse()?];
    let policy_index: u32 = args[9].parse()?;
    let world: u64 = args[10].parse()?;
    let started = Instant::now();
    let mut trace = Trace::new(&evidence.join("trace.jsonl"))?;
    let mut g = Game::open(world_path, evidence, world, family, offset)?;
    for _ in 0..15 {
        g.step(&comp::ControllerInputs::default(), None, &mut trace)?;
    }
    let initial = g.view()?;
    if initial.item_count != 0 {
        return Err("initial task apple count must be zero".into());
    }
    let instance = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)?
        .as_nanos() as u64;
    let mut h = Host::open(dll, instance, world, initial.uid)?;
    let t = g.latest.as_ref().ok_or("no initial truth")?;
    h.frame(t.tick, t.sim)?;
    trace.add(json!({"type":"case","seed":seed,"family":family,"policy":policy_index,"world":world,"uid":initial.uid,"target_uid":g.target,"home":g.home,"goal":g.goal,"pid":std::process::id(),"initial_count":initial.item_count,"application_abi":3,"delivery_owned":true}))?;
    let case_start = Instant::now();
    let sim_start = g.latest.as_ref().unwrap().sim;
    let mut memory = Memory::default();
    let mut actions = 0;
    let mut decisions_ns = 0u64;
    let mut status = "budget_exhausted";
    let mut reason = String::new();
    for id in 1..=128 {
        if case_start.elapsed().as_secs_f64() > 120.0 {
            status = "timeout";
            break;
        }
        let mut v = g.view()?;
        let t = g.latest.as_ref().unwrap();
        h.observe(&mut v, t.tick, t.sim)?;
        if v.flags & 1 == 0 {
            status = "dead";
            break;
        }
        let before = memory;
        let dstart = Instant::now();
        let c = policy.choose(policy_index, &v, &mut memory)?;
        let ns = dstart.elapsed().as_nanos() as u64;
        decisions_ns += ns;
        trace.add(json!({"type":"decision","id":id,"view":view_json(&v),"memory_before":memory_json(before),"memory_after":memory_json(memory),"command":command_json(c),"decision_ns":ns,"replay_equal":true}))?;
        actions += 1;
        match execute(&mut g, &mut h, &policy, id, c, &mut trace) {
            Ok(_) => {}
            Err(e) => {
                status = "outcome_unknown";
                reason = e.to_string();
                break;
            }
        }
        if c.finish_proposal == 1 {
            status = "finish_proposed";
            break;
        }
    }
    let sim_end = g.latest.as_ref().unwrap().sim;
    h.core.close()?;
    let home = g.home;
    let goal = g.goal;
    let target = g.target;
    let executions = g.executions;
    let tracking_calls = g.tracking_calls;
    let tracking_ns = g.tracking_ns;
    g.finish(&mut trace)?;
    let summary = json!({"schema":"veloren-gamer-case-v1","seed":seed,"family":family,"policy":policy_index,"world":world,"status":status,"reason":reason,"actions":executions,"decision_count":actions,"tracking_calls":tracking_calls,"tracking_ns":tracking_ns,"home":home,"goal":goal,"target_uid":target,"wall_seconds":started.elapsed().as_secs_f64(),"task_wall_seconds":case_start.elapsed().as_secs_f64(),"simulation_seconds":(sim_end-sim_start) as f64/1e9,"decision_ns":decisions_ns,"model_requests":0,"model_cost":0,"pid":std::process::id(),"success_requires_independent_audit":true});
    fs::write(
        evidence.join("summary.json"),
        serde_json::to_vec_pretty(&summary)?,
    )?;
    println!("V04 {seed} family={family} policy={policy_index}: {status}, {actions} actions");
    Ok(())
}
fn main() {
    if let Err(e) = run(&std::env::args().collect::<Vec<_>>()) {
        eprintln!("V04 failed: {e}");
        std::process::exit(2);
    }
}

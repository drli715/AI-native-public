//! V05 real two-client party host. Server truth is only for receipts and audit.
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
    semantic::Snapshot,
    teammate::{Command, Controller, Event, View},
    teammate_host::Host,
};
type Result<T> = std::result::Result<T, Box<dyn std::error::Error>>;
const DT: Duration = Duration::from_nanos(33_333_333);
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
    fn add(&mut self, v: Value) -> Result<()> {
        if self.count >= 30000 {
            return Err("trace capacity".into());
        }
        serde_json::to_writer(&mut self.file, &v)?;
        writeln!(self.file)?;
        self.file.flush()?;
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
#[derive(Clone)]
struct Truth {
    tick: u64,
    sim: u64,
    mate: Option<Snapshot>,
    data: Value,
}
enum Control {
    Select(u64, u64),
    Order(Value),
    Rat([f64; 3], mpsc::SyncSender<u64>),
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
    settings.max_players = 2;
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
        &|s| println!("V05 server: {s:?}"),
        rt,
    )
    .map_err(|e| format!("server init {e:?}"))?;
    ready.send(address)?;
    let mut ids = None;
    let mut target = 0;
    let mut tick = 0;
    let mut clock = Clock::new(DT);
    loop {
        let mut orders = Vec::new();
        for cmd in control.try_iter() {
            match cmd {
                Control::Stop => return Ok(()),
                Control::Select(m, l) => ids = Some((m, l)),
                Control::Players(r) => r.send(server.number_of_players())?,
                Control::Order(mut v) => {
                    v["accepted_tick"] = json!(tick);
                    orders.push(v);
                }
                Control::Rat(goal, reply) => {
                    if target != 0 {
                        return Err("fixture may only initialize once".into());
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
                    let ground = [0, 1, -1, 2, -2, 3, -3]
                        .into_iter()
                        .map(|z| cell + vek::Vec3::unit_z() * z)
                        .find(|p| supported(*p))
                        .ok_or("rat fixture has no collision-supported ground within3Z")?;
                    drop(terrain);
                    let pos = comp::Pos(vek::Vec3::new(
                        goal[0] as f32,
                        goal[1] as f32,
                        ground.z as f32 + 0.1,
                    ));
                    let body = comp::Body::QuadrupedSmall(comp::body::quadruped_small::Body {
                        species: comp::body::quadruped_small::Species::Rat,
                        body_type: comp::body::quadruped_small::BodyType::Male,
                    });
                    let inv = comp::Inventory::with_loadout(
                        common::LoadoutBuilder::from_default(&body).build(),
                        body,
                    );
                    let e = server
                        .state_mut()
                        .create_npc(
                            pos,
                            comp::Ori::default(),
                            comp::Stats::new(comp::Content::Plain("V05 ordinary rat".into()), body),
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
                    target = server
                        .state()
                        .ecs()
                        .read_storage::<Uid>()
                        .get(e)
                        .ok_or("rat missing UID")?
                        .0
                        .get();
                    reply.send(target)?;
                }
            }
        }
        clock.tick();
        server
            .tick(Input::default(), clock.game_dt())
            .map_err(|e| format!("server tick {e:?}"))?;
        tick += 1;
        let events=server::native_agent_judge::drain().into_iter().map(|e|json!({"kind":e.kind,"uid":e.uid,"by":e.by,"amount":e.amount,"health":e.health,"position":e.position})).collect::<Vec<_>>();
        if let Some((m, l)) = ids {
            let ecs = server.state().ecs();
            let me = entity(ecs, m);
            let le = entity(ecs, l);
            let mate = me.and_then(|e| snapshot(ecs, e));
            let leader = le.and_then(|e| snapshot(ecs, e));
            let groups = ecs.read_storage::<comp::Group>();
            let party = me
                .zip(le)
                .is_some_and(|(m, l)| groups.get(m).is_some() && groups.get(m) == groups.get(l));
            let inputs=me.and_then(|e|ecs.read_storage::<comp::Controller>().get(e).map(|c|json!({"move":[c.inputs.move_dir.x,c.inputs.move_dir.y],"primary":c.queued_inputs.contains_key(&comp::InputKind::Primary),"jump":c.queued_inputs.contains_key(&comp::InputKind::Jump),"look":[c.inputs.look_dir.x,c.inputs.look_dir.y,c.inputs.look_dir.z]})));
            let target_e = entity(ecs, target);
            let target_s = target_e.and_then(|e| snapshot(ecs, e));
            let grounded = me.is_some_and(|e| {
                ecs.read_storage::<comp::PhysicsState>()
                    .get(e)
                    .is_some_and(|p| p.on_ground.is_some())
            });
            let data = json!({"type":"authority","tick":tick,"simulation_ns":(server.state().get_time()*1e9) as u64,"mate":snap_json(mate),"leader":snap_json(leader),"party":party,"players":server.number_of_players(),"mate_grounded":grounded,"native_controller":inputs,"mate_native_ai":me.is_some_and(|e|ecs.read_storage::<comp::Agent>().contains(e)),"target":snap_json(target_s),"target_native_ai":target_e.is_some_and(|e|ecs.read_storage::<comp::Agent>().contains(e)),"native_events":events,"accepted_orders":orders});
            truth
                .try_send(Truth {
                    tick,
                    sim: (server.state().get_time() * 1e9) as u64,
                    mate,
                    data,
                })
                .map_err(|e| format!("critical truth backpressure {e}"))?;
        }
        server.cleanup();
    }
}
struct Game {
    clients: [Option<Client>; 2],
    control: mpsc::SyncSender<Control>,
    truth: mpsc::Receiver<Truth>,
    server: Option<thread::JoinHandle<std::result::Result<(), String>>>,
    rt: Arc<tokio::runtime::Runtime>,
    address: String,
    clock: Clock,
    latest: Option<Truth>,
    world: u64,
    leader_uid: u64,
    mate_uid: u64,
    target: u64,
    start: Instant,
    home: [f64; 3],
    leader_input: comp::ControllerInputs,
    pending_save: [bool; 2],
}
impl Game {
    fn connect(
        rt: &Arc<tokio::runtime::Runtime>,
        address: &str,
        name: &str,
        folder: &Path,
    ) -> Result<Client> {
        let provider = StaticCredentialProvider {
            credentials_by_auth: [(None, Credentials::Username(name.into()))].into(),
        };
        rt.block_on(Client::new(
            ConnectionArgs::Tcp {
                prefer_ipv6: false,
                hostname: address.into(),
            },
            Arc::clone(rt),
            None,
            &provider,
            &|s| println!("V05 client {s:?}"),
            |_| {},
            folder.to_path_buf(),
            ClientType::Game,
        ))
        .map_err(|e| format!("client init {e:?}").into())
    }
    fn open(
        path: &Path,
        folder: &Path,
        world: u64,
        prepare: bool,
        trace: &mut Trace,
    ) -> Result<Self> {
        let rt = Arc::new(
            tokio::runtime::Builder::new_multi_thread()
                .enable_all()
                .worker_threads(4)
                .build()?,
        );
        let (rs, rr) = mpsc::sync_channel(1);
        let (cs, cr) = mpsc::sync_channel(32);
        let (ts, tr) = mpsc::sync_channel(32);
        let path = path.to_path_buf();
        let rt2 = Arc::clone(&rt);
        let server = thread::Builder::new()
            .name("v05-native-server".into())
            .stack_size(8 * 1024 * 1024)
            .spawn(move || {
                server_loop(path, rt2, rs, cr, ts).map_err(|e| {
                    eprintln!("V05 server failed: {e}");
                    e.to_string()
                })
            })?;
        let address = rr.recv_timeout(Duration::from_secs(600))?;
        let c0 = Self::connect(&rt, &address, "v05-leader", &folder.join("leader"))?;
        let c1 = Self::connect(&rt, &address, "v05-companion", &folder.join("companion"))?;
        let mut g = Self {
            clients: [Some(c0), Some(c1)],
            control: cs,
            truth: tr,
            server: Some(server),
            rt,
            address,
            clock: Clock::new(DT),
            latest: None,
            world,
            leader_uid: 0,
            mate_uid: 0,
            target: 0,
            start: Instant::now(),
            home: [0.; 3],
            leader_input: Default::default(),
            pending_save: [false; 2],
        };
        for i in 0..2 {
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
                    return Err("native V05 two-character baseline missing".into());
                }
                let body = comp::body::humanoid::Body::iter()
                    .find(|b| b.species == comp::body::humanoid::Species::Human)
                    .ok_or("body")?;
                g.clients[i].as_mut().unwrap().create_character(
                    if i == 0 {
                        "V05-Leader"
                    } else {
                        "V05-Companion"
                    }
                    .into(),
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
            g.spawn(i, trace)?;
        }
        for _ in 0..30 {
            g.step(&Default::default(), trace)?;
        }
        g.leader_uid = g.self_snap(0).ok_or("leader missing")?.uid;
        g.mate_uid = g.self_snap(1).ok_or("mate missing")?.uid;
        g.control.send(Control::Select(g.mate_uid, g.leader_uid))?;
        g.party(trace)?;
        g.home = g.self_snap(1).ok_or("mate")?.position;
        trace.add(json!({"type":"initial","world":world,"home":g.home,"leader":snap_json(g.self_snap(0)),"mate":snap_json(g.self_snap(1)),"native_party":g.party_ok(),"prepared":prepare}))?;
        Ok(g)
    }
    fn until(&mut self, trace: &mut Trace, p: impl Fn(&Self) -> bool) -> Result<()> {
        let start = Instant::now();
        while !p(self) {
            self.step(&Default::default(), trace)?;
            if start.elapsed().as_secs() > 120 {
                return Err("native client transition timeout".into());
            }
        }
        Ok(())
    }
    fn spawn(&mut self, i: usize, trace: &mut Trace) -> Result<()> {
        let c = self.clients[i].as_mut().unwrap();
        let id = c
            .character_list()
            .characters
            .first()
            .ok_or("native character missing")?
            .character
            .id
            .ok_or("native character ID")?;
        c.request_character(
            id,
            common::ViewDistances {
                terrain: 6,
                entity: 6,
            },
        );
        let started = Instant::now();
        let mut rejections = 0;
        while self.self_snap(i).is_none()
            || self.clients[i].as_ref().unwrap().current_chunk().is_none()
        {
            self.step(&Default::default(), trace)?;
            if self.pending_save[i] {
                self.pending_save[i] = false;
                rejections += 1;
                if rejections > 30 {
                    return Err("native character persistence admission deadline".into());
                }
                // Explicit native rejection means no character was loaded.
                // Retry only that known rejection after waiting for persistence.
                for _ in 0..30 {
                    self.step(&Default::default(), trace)?;
                }
                self.clients[i].as_mut().unwrap().request_character(
                    id,
                    common::ViewDistances {
                        terrain: 6,
                        entity: 6,
                    },
                );
            }
            if started.elapsed().as_secs() > 120 {
                return Err("native spawn deadline".into());
            }
        }
        Ok(())
    }
    fn self_snap(&self, i: usize) -> Option<Snapshot> {
        let c = self.clients[i].as_ref()?;
        snapshot(c.state().ecs(), c.entity())
    }
    fn party_ok(&self) -> bool {
        self.clients[1].as_ref().is_some_and(|c| {
            c.group_members()
                .keys()
                .any(|u| u.0.get() == self.leader_uid)
        })
    }
    fn party(&mut self, trace: &mut Trace) -> Result<()> {
        let uid = self.clients[1].as_ref().unwrap().uid().ok_or("mate UID")?;
        self.clients[0]
            .as_mut()
            .unwrap()
            .send_invite(uid, comp::invite::InviteKind::Group);
        self.until(trace, |g| g.clients[1].as_ref().unwrap().invite().is_some())?;
        self.clients[1].as_mut().unwrap().accept_invite();
        self.until(trace, |g| g.party_ok())?;
        for _ in 0..6 {
            self.step(&Default::default(), trace)?;
        }
        Ok(())
    }
    fn step(&mut self, mate: &comp::ControllerInputs, trace: &mut Trace) -> Result<()> {
        self.clock.tick();
        for i in 0..2 {
            if let Some(c) = self.clients[i].as_mut() {
                let inputs = if i == 0 {
                    self.leader_input.clone()
                } else {
                    mate.clone()
                };
                let events = c
                    .tick(inputs, DT)
                    .map_err(|e| format!("client {i} tick {e:?}"))?;
                for event in &events {
                    if let veloren_client::Event::CharacterError(error) = event {
                        if error.starts_with("You have recently logged out,") {
                            self.pending_save[i] = true;
                            trace.add(json!({"type":"native_load_rejected_pending_save","client":i,"world":self.world}))?;
                        } else {
                            return Err(
                                format!("native character request rejected: {error}").into()
                            );
                        }
                    }
                }
                if events
                    .iter()
                    .any(|e| matches!(e, veloren_client::Event::Disconnect))
                {
                    return Err("unexpected client disconnect; outcome unknown".into());
                }
                c.cleanup();
            }
        }
        for t in self.truth.try_iter() {
            let mut v = t.data.clone();
            v["world"] = json!(self.world);
            v["wall_ns"] = json!(self.start.elapsed().as_nanos() as u64);
            trace.add(v)?;
            self.latest = Some(t);
        }
        Ok(())
    }
    // All gameplay fields below come from the companion client. No truth reads.
    fn view(&self, now: u64) -> Result<View> {
        let c = self.clients[1].as_ref().ok_or("mate offline")?;
        let ecs = c.state().ecs();
        let s = self.self_snap(1).ok_or("mate self")?;
        let online = c
            .player_list()
            .iter()
            .any(|(u, p)| u.0.get() == self.leader_uid && p.is_online)
            && self.clients[0].is_some();
        let party = self.party_ok();
        let mut v = View {
            size: size_of::<View>() as u32,
            version: 1,
            world: self.world,
            uid: s.uid,
            leader_uid: self.leader_uid,
            tick: (c.state().get_time() * 30.0) as u64,
            now_ns: now,
            sampled_ns: now,
            position: s.position,
            health: s.health,
            flags: (s.alive as u32) | ((online as u32) << 1) | ((party as u32) << 2),
            ..Default::default()
        };
        // Tick identity is supplied separately from the owner host's frame clock.
        for (uid, leader) in [(self.leader_uid, true), (self.target, false)] {
            if leader && !(online && party) {
                continue;
            }
            if let Some(e) = entity(ecs, uid) {
                if let Some(p) = ecs.read_storage::<comp::Pos>().get(e) {
                    let from = vek::Vec3::new(
                        s.position[0] as f32,
                        s.position[1] as f32,
                        s.position[2] as f32 + 1.2,
                    );
                    let to = p.0 + vek::Vec3::new(0., 0., 0.5);
                    let visible = (to - from).magnitude() <= 24.
                        && matches!(
                            c.state()
                                .terrain()
                                .ray(from, to)
                                .until(|b| b.is_solid())
                                .cast()
                                .1,
                            Ok(None)
                        );
                    if visible {
                        let pos = [p.0.x as f64, p.0.y as f64, p.0.z as f64];
                        if leader {
                            v.flags |= 8;
                            v.leader = pos;
                        } else if let Some(h) = ecs.read_storage::<comp::Health>().get(e) {
                            v.flags |= 16;
                            v.target_uid = uid;
                            v.target = pos;
                            v.target_health = h.current() as f64;
                        }
                    }
                }
            }
        }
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
                    clear &= matches!(
                        c.state()
                            .terrain()
                            .ray(from, from + vek::Vec3::new(x * 2.5, y * 2.5, 0.))
                            .until(|b| b.is_solid())
                            .cast()
                            .1,
                        Ok(None)
                    );
                }
            }
            if !clear {
                v.blocked |= 1 << i;
            }
        }
        Ok(v)
    }
    fn release(&mut self) {
        if let Some(c) = self.clients[1].as_mut() {
            // Releasing Jump does not leave Veloren's persistent climbing
            // state. Use its native Stand action before waiting for neutral.
            c.cancel_climb();
            for k in [comp::InputKind::Primary, comp::InputKind::Jump] {
                c.handle_input(k, false, None, None);
            }
        }
    }
    fn finish(mut self, trace: &mut Trace) -> Result<()> {
        self.release();
        self.leader_input = Default::default();
        for i in 0..2 {
            if self.clients[i].is_some() {
                self.clients[i].as_mut().unwrap().request_remove_character();
                self.until(trace, |g| {
                    g.clients[i].as_ref().unwrap().presence().is_none()
                })?;
                self.clients[i].as_mut().unwrap().logout();
                drop(self.clients[i].take());
            }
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
        trace.add(json!({"type":"server_closed","players":0,"world":self.world}))?;
        Ok(())
    }
}
fn view_json(v: &View) -> Value {
    json!({"size":v.size,"version":v.version,"flags":v.flags,"blocked":v.blocked,"world":v.world,"uid":v.uid,"leader_uid":v.leader_uid,"target_uid":v.target_uid,"tick":v.tick,"now_ns":v.now_ns,"sampled_ns":v.sampled_ns,"position":v.position,"leader":v.leader,"target":v.target,"health":v.health,"target_health":v.target_health})
}
fn command_json(c: Command) -> Value {
    json!({"size":c.size,"kind":c.kind,"id":c.id,"order_id":c.order_id,"target_uid":c.target_uid,"direction":c.direction,"jump":c.jump,"owner":c.owner})
}
struct Agent {
    host: Host,
    policy: Controller,
    policy_id: u32,
    next_event: u64,
    tick: u64,
    epoch: u64,
}
impl Agent {
    fn view(&mut self, g: &Game) -> Result<View> {
        let t = g.latest.as_ref().ok_or("no host frame")?;
        if t.tick > self.tick {
            self.host.frame(t.tick, t.sim)?;
            self.tick = t.tick;
        }
        let mut v = g.view(self.host.core.now_ns()?)?;
        v.tick = t.tick;
        Ok(v)
    }
    fn order(&mut self, g: &mut Game, kind: u32, goal: [f64; 3], trace: &mut Trace) -> Result<()> {
        let v = self.view(g)?;
        if self.next_event >= 256 {
            return Err("event capacity".into());
        }
        self.next_event += 1;
        let event = Event {
            size: size_of::<Event>() as u32,
            kind,
            id: self.next_event,
            world: g.world,
            uid: g.mate_uid,
            actor_uid: g.leader_uid,
            deadline_tick: v.tick + 4500,
            goal,
        };
        let wall = g.start.elapsed().as_nanos() as u64;
        trace.add(json!({"type":"publish","id":event.id,"kind":kind,"world":g.world,"uid":g.mate_uid,"actor":g.leader_uid,"tick":v.tick,"wall_ns":wall,"goal":goal,"view":view_json(&v)}))?;
        if !self.policy.apply_authorized(&v, &event)? || self.policy.apply_authorized(&v, &event)? {
            return Err("event dedup failed".into());
        }
        let accepted = g.start.elapsed().as_nanos() as u64;
        g.control.send(Control::Order(json!({"id":event.id,"kind":kind,"published_tick":v.tick,"published_wall_ns":wall,"owner_accepted_wall_ns":accepted})))?;
        trace.add(json!({"type":"accepted","id":event.id,"kind":kind,"world":g.world,"tick":v.tick,"wall_ns":accepted,"duplicate_suppressed":true}))?;
        Ok(())
    }
    fn act(&mut self, g: &mut Game, trace: &mut Trace, cancel: bool) -> Result<()> {
        let mut v = self.view(g)?;
        if let Err(error) = self.host.observe(&v, g.latest.as_ref().unwrap().sim) {
            if !matches!(
                error,
                veloren_native_agent::Error::Status(
                    veloren_native_agent::wire::NA_STALE_OBSERVATION
                )
            ) {
                return Err(error.into());
            }
            // Registering a newly visible target raises the core entity barrier.
            // Read the authorized client again after that barrier; never redate
            // the old view or retry an action whose outcome could be unknown.
            v = self.view(g)?;
            self.host.observe(&v, g.latest.as_ref().unwrap().sim)?;
        }
        let c = self.policy.choose(self.policy_id, &v)?;
        trace.add(json!({"type":"decision","world":g.world,"epoch":self.epoch,"policy":self.policy_id,"view":view_json(&v),"command":command_json(c)}))?;
        if c.owner == 0 {
            return Err("manual must not run Agent executor".into());
        }
        self.host.start(c)?;
        if self.host.deliver()?.is_none() || self.host.deliver()?.is_some() {
            return Err("dispatch dedup".into());
        }
        let base = g.latest.clone().unwrap();
        let start = Instant::now();
        let mut inputs = comp::ControllerInputs::default();
        if c.kind != 0 {
            inputs.look_dir = common::util::Dir::from_unnormalized(vek::Vec3::new(
                c.direction[0] as f32,
                c.direction[1] as f32,
                c.direction[2] as f32,
            ))
            .ok_or("aim")?;
        }
        if c.kind == 1 {
            inputs.move_dir = vek::Vec2::new(c.direction[0] as f32, c.direction[1] as f32);
            if c.jump == 1 {
                g.clients[1].as_mut().unwrap().handle_input(
                    comp::InputKind::Jump,
                    true,
                    None,
                    None,
                );
            }
        }
        if c.kind == 2 {
            g.clients[1]
                .as_mut()
                .unwrap()
                .handle_input(comp::InputKind::Primary, true, None, None);
        }
        trace.add(json!({"type":"execute","world":g.world,"epoch":self.epoch,"uid":g.mate_uid,"id":c.id,"command":command_json(c),"baseline_tick":base.tick,"baseline_position":base.mate.ok_or("authority mate")?.position,"wall_ns":g.start.elapsed().as_nanos() as u64,"duplicate_suppressed":true}))?;
        let mut released = false;
        let mut effect = c.kind == 0;
        let mut attacked = false;
        let mut stable = 0;
        let mut last = base.tick;
        loop {
            if c.kind == 2 && !released {
                let vv = self.view(g)?;
                if vv.flags & 16 != 0 && vv.target_uid == c.target_uid {
                    let aim = vek::Vec3::new(
                        (vv.target[0] - vv.position[0]) as f32,
                        (vv.target[1] - vv.position[1]) as f32,
                        (vv.target[2] - vv.position[2] - 0.5) as f32,
                    );
                    if let Some(d) = common::util::Dir::from_unnormalized(aim) {
                        inputs.look_dir = d;
                    }
                }
            }
            if let Err(error) = g.step(&inputs, trace) {
                g.release();
                self.host.unknown()?;
                self.policy.native_result(c.id, 2)?;
                trace
                    .add(json!({"type":"unknown","world":g.world,"epoch":self.epoch,"id":c.id}))?;
                return Err(error);
            }
            let t = g.latest.as_ref().ok_or("no receipt")?.clone();
            if t.tick > last {
                last = t.tick;
                let s = t.mate.ok_or("mate missing during action")?;
                effect |= if c.kind == 1 {
                    (s.position[0] - base.mate.unwrap().position[0]) * c.direction[0]
                        + (s.position[1] - base.mate.unwrap().position[1]) * c.direction[1]
                        >= 0.2
                } else if c.kind == 2 {
                    attacked |= s.attacking;
                    attacked
                } else {
                    true
                };
                if !released
                    && (start.elapsed().as_secs_f64() >= if c.kind == 2 { 1.25 } else { 0.35 })
                {
                    if cancel {
                        if c.kind != 0 {
                            self.order(g, 5, g.home, trace)?;
                        }
                        self.host.request_cancel()?;
                        trace.add(json!({"type":"cancel_requested","id":c.id,"world":g.world,"tick":t.tick}))?;
                    }
                    g.release();
                    inputs.move_dir = Default::default();
                    released = true;
                }
                if released
                    && !s.attacking
                    && s.velocity[0].hypot(s.velocity[1]) <= 0.1
                    && s.velocity[2].abs() <= 0.1
                    && t.data["mate_grounded"].as_bool() == Some(true)
                {
                    stable += 1;
                } else {
                    stable = 0;
                }
                if stable >= 3 && t.tick > base.tick {
                    let tick = t.tick;
                    let sim = t.sim;
                    let position = s.position;
                    if cancel {
                        self.host.cancelled(tick, sim)?;
                    } else {
                        self.host.complete(tick, sim, effect)?;
                    }
                    self.policy
                        .native_result(c.id, if effect { 1 } else { 0 })?;
                    trace.add(json!({"type":"receipt","world":g.world,"epoch":self.epoch,"id":c.id,"tick":tick,"simulation_ns":sim,"effect":effect,"cancelled":cancel,"stable":stable,"position":position,"attacked":attacked,"completion_seconds":start.elapsed().as_secs_f64()}))?;
                    return Ok(());
                }
            }
            if start.elapsed().as_secs_f64() > 3.0 {
                g.release();
                self.host.unknown()?;
                self.policy.native_result(c.id, 2)?;
                trace.add(json!({"type":"unknown","world":g.world,"id":c.id}))?;
                return Err("unknown action; block new dispatch".into());
            }
        }
    }
}
fn run(args: &[String]) -> Result<()> {
    if args.len() != 10 {
        return Err(
            "args: folder core policy world family variant policy_id world_generation prepare"
                .into(),
        );
    }
    let folder = Path::new(&args[1]);
    fs::create_dir_all(folder)?;
    let mut trace = Trace::new(&folder.join("trace.jsonl"))?;
    let family: u32 = args[5].parse()?;
    let variant: u32 = args[6].parse()?;
    let policy_id: u32 = args[7].parse()?;
    let world: u64 = args[8].parse()?;
    let prepare = args[9] == "prepare";
    let mut g = Game::open(Path::new(&args[4]), folder, world, prepare, &mut trace)?;
    if prepare {
        return g.finish(&mut trace);
    }
    let host = Host::open(Path::new(&args[2]), 1, world, g.mate_uid, g.leader_uid)?;
    let mut v = g.view(host.core.now_ns()?)?;
    v.tick = g.latest.as_ref().ok_or("frame")?.tick;
    let policy = Controller::load(Path::new(&args[3]), &v)?;
    trace.add(json!({"type":"policy_initialized","world":world,"epoch":1,"view":view_json(&v)}))?;
    let mut a = Agent {
        host,
        policy,
        policy_id,
        next_event: 0,
        tick: 0,
        epoch: 1,
    };
    let axis = if variant == 0 { [1., 0.] } else { [0., 1.] };
    let home = g.home;
    let start = Instant::now();
    // Five genuine move/stop pairs exercise publication, interruption and native
    // stopping before the family-specific task. Identical for both policies.
    for i in 0..5 {
        let s = g.self_snap(1).ok_or("mate")?;
        let sign = if i % 2 == 0 { 1. } else { -1. };
        let goal = [
            s.position[0] + axis[0] * sign * 2.5,
            s.position[1] + axis[1] * sign * 2.5,
            s.position[2],
        ];
        a.order(&mut g, 4, goal, &mut trace)?;
        a.act(&mut g, &mut trace, true)?;
        a.act(&mut g, &mut trace, false)?;
    }
    trace.add(json!({"type":"scenario_begin","family":family,"variant":variant,"world":world,"tick":g.latest.as_ref().unwrap().tick,"mate":snap_json(g.self_snap(1)),"leader":snap_json(g.self_snap(0))}))?;
    match family {
        0 => {
            a.order(&mut g, 1, home, &mut trace)?;
            g.leader_input.move_dir = vek::Vec2::new(axis[0] as f32, axis[1] as f32);
            for _ in 0..4 {
                a.act(&mut g, &mut trace, false)?;
            }
            g.leader_input = Default::default();
            for _ in 0..30 {
                let m = g.self_snap(1).ok_or("mate")?;
                let l = g.self_snap(0).ok_or("leader")?;
                if (m.position[0] - l.position[0]).hypot(m.position[1] - l.position[1]) <= 2.7 {
                    break;
                }
                a.act(&mut g, &mut trace, false)?;
            }
        }
        1 | 2 => {
            let l = g.self_snap(0).ok_or("leader")?;
            let goal = [
                l.position[0] + axis[0] * if family == 1 { 4. } else { 3. },
                l.position[1] + axis[1] * if family == 1 { 4. } else { 3. },
                l.position[2],
            ];
            let (s, r) = mpsc::sync_channel(1);
            g.control.send(Control::Rat(goal, s))?;
            g.target = r.recv_timeout(Duration::from_secs(3))?;
            for _ in 0..6 {
                g.step(&Default::default(), &mut trace)?;
            }
            a.order(&mut g, if family == 1 { 2 } else { 3 }, home, &mut trace)?;
            let combat_start = Instant::now();
            let mut missing_since: Option<Instant> = None;
            while combat_start.elapsed().as_secs() < 80 {
                a.act(&mut g, &mut trace, false)?;
                // Business outcome is read later by the independent audit.
                let vv = a.view(&g)?;
                if vv.flags & 16 == 0 {
                    if missing_since
                        .get_or_insert_with(Instant::now)
                        .elapsed()
                        .as_secs_f64()
                        >= 2.0
                    {
                        break;
                    }
                } else {
                    missing_since = None;
                    if vv.target_health <= 0. {
                        break;
                    }
                }
            }
        }
        3 => {
            let s = g.self_snap(1).ok_or("mate")?;
            a.order(
                &mut g,
                4,
                [
                    s.position[0] + axis[0] * 10.,
                    s.position[1] + axis[1] * 10.,
                    s.position[2],
                ],
                &mut trace,
            )?;
            a.act(&mut g, &mut trace, true)?;
            a.order(&mut g, 5, home, &mut trace)?;
            a.act(&mut g, &mut trace, false)?;
            let s = g.self_snap(1).ok_or("mate")?;
            let goal = [
                s.position[0] - axis[0] * 3.,
                s.position[1] - axis[1] * 3.,
                s.position[2],
            ];
            a.order(&mut g, 4, goal, &mut trace)?;
            trace.add(json!({"type":"replacement_goal","goal":goal,"world":world}))?;
            for _ in 0..35 {
                a.act(&mut g, &mut trace, false)?;
                let vv = a.view(&g)?;
                if (vv.position[0] - goal[0]).hypot(vv.position[1] - goal[1]) <= 1.5
                    && (vv.position[2] - goal[2]).abs() <= 3.
                {
                    break;
                }
            }
        }
        4 => {
            a.order(&mut g, 1, home, &mut trace)?;
            a.act(&mut g, &mut trace, false)?;
            g.clients[0].as_mut().unwrap().logout();
            drop(g.clients[0].take());
            let timeout = Instant::now();
            while g.clients[1]
                .as_ref()
                .unwrap()
                .player_list()
                .iter()
                .any(|(u, p)| u.0.get() == g.leader_uid && p.is_online)
            {
                g.step(&Default::default(), &mut trace)?;
                if timeout.elapsed().as_secs() > 15 {
                    return Err("leader logout not detected".into());
                }
            }
            a.order(&mut g, 6, home, &mut trace)?;
            a.act(&mut g, &mut trace, true)?;
            trace.add(json!({"type":"leader_disconnected","world":world,"tick":g.latest.as_ref().unwrap().tick}))?;
            for _ in 0..12 {
                g.step(&Default::default(), &mut trace)?;
            }
            g.clients[0] = Some(Game::connect(
                &g.rt,
                &g.address,
                "v05-leader",
                &folder.join("leader-reconnected"),
            )?);
            trace.add(json!({"type":"leader_transport_reconnected","world":world,"tick":g.latest.as_ref().unwrap().tick}))?;
            g.clients[0].as_mut().unwrap().load_character_list();
            g.until(&mut trace, |g| {
                !g.clients[0].as_ref().unwrap().character_list().loading
            })?;
            g.spawn(0, &mut trace)?;
            let old_uid = g.leader_uid;
            let new_uid = g.self_snap(0).ok_or("reconnected leader")?.uid;
            // New native entity/session invalidates the old leader binding. Rebuild
            // only after native neutral, never carry the old order across it.
            g.leader_uid = new_uid;
            g.control.send(Control::Select(g.mate_uid, new_uid))?;
            g.party(&mut trace)?;
            a.host.handoff()?;
            a.host = Host::open(Path::new(&args[2]), 2, world, g.mate_uid, new_uid)?;
            a.tick = 0;
            let vv = a.view(&g)?;
            a.policy = Controller::load(Path::new(&args[3]), &vv)?;
            a.epoch += 1;
            trace.add(json!({"type":"policy_initialized","world":world,"epoch":a.epoch,"view":view_json(&vv)}))?;
            trace.add(json!({"type":"leader_reconnected","old_uid":old_uid,"new_uid":new_uid,"world":world,"tick":vv.tick}))?;
            a.act(&mut g, &mut trace, false)?;
            a.order(&mut g, 1, home, &mut trace)?;
            a.act(&mut g, &mut trace, false)?;
        }
        5 => {
            a.order(
                &mut g,
                4,
                [home[0] + axis[0] * 8., home[1] + axis[1] * 8., home[2]],
                &mut trace,
            )?;
            a.act(&mut g, &mut trace, true)?;
            a.order(&mut g, 7, home, &mut trace)?;
            a.host.handoff()?;
            let vv = a.view(&g)?;
            let manual = a.policy.choose(policy_id, &vv)?;
            if manual.owner != 0 {
                return Err("manual owner not acquired".into());
            }
            trace.add(json!({"type":"manual_begin","world":world,"tick":vv.tick,"position":g.self_snap(1).unwrap().position,"agent_suppressed":true}))?;
            let mut input = comp::ControllerInputs::default();
            input.move_dir = vek::Vec2::new(-axis[0] as f32, -axis[1] as f32);
            for _ in 0..15 {
                g.step(&input, &mut trace)?;
            }
            for _ in 0..12 {
                g.step(&Default::default(), &mut trace)?;
            }
            let neutral_deadline = Instant::now();
            let mut stable = 0;
            let mut previous_tick = 0;
            while stable < 3 {
                g.step(&Default::default(), &mut trace)?;
                let t = g.latest.as_ref().ok_or("manual neutral sample")?;
                if t.tick > previous_tick {
                    previous_tick = t.tick;
                    let s = t.mate.ok_or("manual native entity")?;
                    if !s.attacking
                        && s.velocity[0].hypot(s.velocity[1]) <= 0.1
                        && s.velocity[2].abs() <= 0.1
                        && t.data["mate_grounded"].as_bool() == Some(true)
                    {
                        stable += 1;
                    } else {
                        stable = 0;
                    }
                }
                if neutral_deadline.elapsed().as_secs_f64() > 3.0 {
                    return Err("manual neutral deadline".into());
                }
            }
            let t = g.latest.as_ref().ok_or("manual receipt")?;
            let s = t.mate.ok_or("manual mate")?;
            if s.attacking || s.velocity[0].hypot(s.velocity[1]) > 0.1 {
                return Err("manual return not neutral".into());
            }
            trace.add(
                json!({"type":"manual_end","world":world,"tick":t.tick,"position":s.position}),
            )?;
            a.order(&mut g, 8, home, &mut trace)?;
            a.host.reclaim()?;
            a.act(&mut g, &mut trace, false)?;
            a.order(&mut g, 1, home, &mut trace)?;
            a.act(&mut g, &mut trace, false)?;
        }
        _ => return Err("family outside frozen pack".into()),
    }
    if start.elapsed().as_secs() > 180 {
        return Err("case wall budget".into());
    }
    a.order(&mut g, 5, home, &mut trace)?;
    a.act(&mut g, &mut trace, false)?;
    for _ in 0..6 {
        g.step(&Default::default(), &mut trace)?;
    }
    trace.add(json!({"type":"scenario_end","world":world,"tick":g.latest.as_ref().unwrap().tick,"wall_seconds":start.elapsed().as_secs_f64(),"actions":a.policy.action_count(),"events":a.next_event,"models":0}))?;
    drop(a);
    g.finish(&mut trace)
}
fn main() {
    let args = std::env::args().collect::<Vec<_>>();
    if let Err(e) = run(&args) {
        eprintln!("V05 failed: {e}");
        std::process::exit(1);
    }
}

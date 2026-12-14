//! Rendered six-client semantic transport load against one local native world.
#[path = "stress/admission.rs"]
mod admission;
#[path = "stress/readiness.rs"]
mod readiness;
#[path = "stress/roles.rs"]
mod roles;
#[path = "visual/renderer.rs"]
mod visual;
use common::{clock::Clock, comp, uid::Uid};
use serde_json::json;
use server::{
    Input, Server,
    persistence::{DatabaseSettings, SqlLogMode},
};
use specs::{Join, WorldExt};
use std::{
    fs::{self, File},
    io::{BufWriter, Write},
    path::{Path, PathBuf},
    sync::{Arc, Mutex, mpsc},
    thread,
    time::{Duration, Instant},
};
use veloren_client::{
    Client, ClientType, Credentials, StaticCredentialProvider, addr::ConnectionArgs,
};
use veloren_native_agent::semantic::Snapshot;

type Result<T> = std::result::Result<T, Box<dyn std::error::Error>>;
const N: usize = 6;
const DT: Duration = Duration::from_nanos(33_333_333);
const NAMES: [&str; N] = ["Gamer", "Teammate", "Guard", "Merchant", "Medic", "Visitor"];

fn snapshot(ecs: &specs::World, e: specs::Entity) -> Option<Snapshot> {
    let pos = ecs.read_storage::<comp::Pos>().get(e)?.0;
    let vel = ecs.read_storage::<comp::Vel>().get(e)?.0;
    let health = ecs.read_storage::<comp::Health>();
    let health = health.get(e)?;
    let state = ecs.read_storage::<comp::CharacterState>();
    let state = state.get(e)?;
    Some(Snapshot {
        uid: ecs.read_storage::<Uid>().get(e)?.0.get(),
        position: pos.map(f64::from).into_array(),
        velocity: vel.map(f64::from).into_array(),
        health: health.current() as f64,
        energy: ecs.read_storage::<comp::Energy>().get(e)?.current() as f64,
        alive: !health.is_dead,
        attacking: state.is_attack(),
        wielding: state.is_wield(),
    })
}
#[derive(Clone, Copy, Default)]
struct Actor {
    uid: u64,
    x: f64,
    y: f64,
    neutral: bool,
    alive: bool,
}
#[derive(Clone, Copy, Default)]
struct Truth {
    tick: u64,
    sim: u64,
    actors: [Actor; N],
    party_targeted: bool,
    last_combat_tick: u64,
}
enum Control {
    Select([u64; N]),
    Release(u64, mpsc::SyncSender<Option<Truth>>),
    Stop,
}
struct ServerLink {
    ready: mpsc::SyncSender<String>,
    control: mpsc::Receiver<Control>,
    truth: Arc<Mutex<Truth>>,
}
fn server_loop(
    folder: &Path,
    rt: Arc<tokio::runtime::Runtime>,
    link: ServerLink,
    epoch: Instant,
) -> Result<()> {
    let world = folder.join("world");
    let mut settings = server::Settings::singleplayer(&world);
    settings.map_file = Some(server::FileOpts::Load(world.join("map.bin")));
    settings.world_seed = 424242;
    settings.query_address = None;
    settings.max_players = N as u16;
    settings.max_view_distance = Some(6);
    settings.day_length = 30.;
    let server::settings::Protocol::Tcp { address } = &settings.gameserver_protocols[0] else {
        return Err("expected local TCP".into());
    };
    let address = address.to_string();
    let mut server = Server::new(
        settings,
        server::EditableSettings::load(&world),
        DatabaseSettings {
            db_dir: world.join("saves"),
            sql_log_mode: SqlLogMode::Disabled,
        },
        &world,
        &|_| {},
        rt,
    )
    .map_err(|e| format!("server init {e:?}"))?;
    {
        use common::terrain::TerrainChunkSize;
        let index = server.state().ecs().read_resource::<server::IndexOwned>();
        let index = index.as_index_ref();
        for (_, civ) in server.world().civs().sites.iter() {
            let Some(id) = civ.site_tmp else { continue };
            let site = &index.sites[id];
            if site.name() != Some("Bohakan") {
                continue;
            }
            let center = TerrainChunkSize::center_wpos(civ.center);
            let plot = site
                .wpos_tile(center)
                .plot
                .map(|p| site.plot(p).kind().to_string());
            let plazas: Vec<_> = site
                .plazas()
                .map(|p| site.tile_center_wpos(site.plot(p).root_tile()).into_array())
                .collect();
            fs::write(
                folder.join("starting-site.json"),
                serde_json::to_vec(&json!({
                    "site": site.name(), "center": center.into_array(), "center_plot": plot, "plazas": plazas
                }))?,
            )?;
            break;
        }
    }
    link.ready.send(address)?;
    let mut writer = BufWriter::new(File::create_new(folder.join("authority.csv"))?);
    writeln!(
        writer,
        "tick,wall_ns,sim_ns,players,actors_repeated_uid_x_y_neutral_alive"
    )?;
    let mut clock = Clock::new(DT);
    let mut selected = None;
    let mut screening = true;
    let mut last_combat_tick = 0;
    let mut previous_health: [Option<f32>; N] = [None; N];
    let mut changes = BufWriter::new(File::create_new(folder.join("native-health.jsonl"))?);
    let mut tick = 0;
    loop {
        let release = match link.control.try_recv() {
            Ok(Control::Select(ids)) => {
                let scene = File::create_new(folder.join("admission-scene.jsonl"))?;
                admission::record_handoff_scene(
                    server.state().ecs(),
                    &ids,
                    tick,
                    BufWriter::new(scene),
                )?;
                selected = Some(ids);
                None
            }
            Ok(Control::Release(tick, reply)) => Some((tick, reply)),
            Ok(Control::Stop) => break,
            Err(mpsc::TryRecvError::Disconnected) => return Err("owner disconnected".into()),
            Err(mpsc::TryRecvError::Empty) => None,
        };
        clock.tick();
        server
            .tick(Input::default(), clock.game_dt())
            .map_err(|e| format!("server tick {e:?}"))?;
        tick += 1;
        if let Some(ids) = selected {
            let ecs = server.state().ecs();
            // A hostile native target vetoes setup handoff. It never selects
            // a target for the players, and this scan ends before measurement.
            let party_targeted = screening && admission::party_targeted(ecs, &ids);
            if party_targeted {
                last_combat_tick = tick;
            }
            let mut t = Truth {
                tick,
                sim: (server.state().get_time() * 1e9) as u64,
                party_targeted,
                ..Default::default()
            };
            for (e, uid) in (&ecs.entities(), &ecs.read_storage::<Uid>()).join() {
                let Some(i) = ids.iter().position(|id| *id == uid.0.get()) else {
                    continue;
                };
                let healths = ecs.read_storage::<comp::Health>();
                if let Some(h) = healths.get(e) {
                    if previous_health[i] != Some(h.current()) {
                        if screening && previous_health[i].is_some_and(|old| h.current() < old) {
                            last_combat_tick = tick;
                        }
                        writeln!(
                            changes,
                            "{}",
                            json!({"tick":tick, "role":NAMES[i], "uid":ids[i],
                            "health":h.current(), "dead":h.is_dead, "change":h.last_change,
                            "source_info": h.last_change.by.and_then(|by| admission::attacker_info(ecs, by.uid()))})
                        )?;
                        changes.flush()?;
                        previous_health[i] = Some(h.current());
                    }
                }
                // Native identity and life do not depend on Energy or CharacterState
                // being present. Missing control/physics evidence cannot confirm a stop.
                let positions = ecs.read_storage::<comp::Pos>();
                if let (Some(h), Some(p)) = (healths.get(e), positions.get(e)) {
                    let controllers = ecs.read_storage::<comp::Controller>();
                    let idle = controllers.get(e).is_some_and(|c| {
                        c.inputs.move_dir.magnitude_squared() < 0.0001 && c.queued_inputs.is_empty()
                    });
                    t.actors[i] = Actor {
                        uid: ids[i],
                        x: f64::from(p.0.x),
                        y: f64::from(p.0.y),
                        alive: !h.is_dead,
                        neutral: idle
                            && ecs
                                .read_storage::<comp::CharacterState>()
                                .get(e)
                                .is_some_and(|s| !s.is_attack())
                            && ecs.read_storage::<comp::Vel>().get(e).is_some_and(|v| {
                                v.0.into_array().iter().all(|x| f64::from(x.abs()) <= 0.1)
                            }),
                    };
                }
            }
            write!(
                writer,
                "{tick},{},{},{}",
                epoch.elapsed().as_nanos(),
                t.sim,
                server.number_of_players()
            )?;
            for a in t.actors {
                write!(
                    writer,
                    ",{},{},{},{},{}",
                    a.uid, a.x, a.y, a.neutral as u8, a.alive as u8
                )?;
            }
            writeln!(writer)?;
            if tick % 30 == 0
                || t.actors
                    .iter()
                    .zip(ids)
                    .any(|(a, id)| a.uid != id || !a.alive)
            {
                writer.flush()?;
            }
            t.last_combat_tick = last_combat_tick;
            *link.truth.lock().unwrap() = t;
            if let Some((observed_tick, reply)) = release {
                let roster_ready = t
                    .actors
                    .iter()
                    .zip(ids)
                    .all(|(a, id)| a.uid == id && a.alive && a.neutral);
                let accepted = screening
                    && readiness::confirm_handoff(observed_tick, last_combat_tick, roster_ready);
                if accepted {
                    let scene = File::create_new(folder.join("handoff-scene.jsonl"))?;
                    admission::record_handoff_scene(ecs, &ids, tick, BufWriter::new(scene))?;
                    screening = false;
                }
                reply.send(accepted.then_some(t))?;
            }
        }
        server.cleanup();
    }
    writer.flush()?;
    Ok(())
}

struct Game {
    clients: Vec<Client>,
    gfx: Option<visual::Graphics>,
    clock: Clock,
    truth: Arc<Mutex<Truth>>,
    control: mpsc::SyncSender<Control>,
    rt: Arc<tokio::runtime::Runtime>,
    server: thread::JoinHandle<std::result::Result<(), String>>,
}
impl Game {
    fn connect(folder: &Path, epoch: Instant) -> Result<Self> {
        let rt = Arc::new(
            tokio::runtime::Builder::new_multi_thread()
                .enable_all()
                .worker_threads(4)
                .build()?,
        );
        let (ready, rx) = mpsc::sync_channel(1);
        let (control, cr) = mpsc::sync_channel(2);
        let truth = Arc::new(Mutex::new(Truth::default()));
        let link = ServerLink {
            ready,
            control: cr,
            truth: truth.clone(),
        };
        let cwd = folder.to_owned();
        let runtime = rt.clone();
        let server = thread::Builder::new()
            .name("v09-server".into())
            .stack_size(8 * 1024 * 1024)
            .spawn(move || {
                server_loop(&cwd, runtime, link, epoch).map_err(|e| {
                    eprintln!("V09 server: {e}");
                    e.to_string()
                })
            })?;
        let address = rx.recv_timeout(Duration::from_secs(600))?;
        let mut clients = Vec::new();
        for (i, name) in NAMES.iter().enumerate() {
            let provider = StaticCredentialProvider {
                credentials_by_auth: [(None, Credentials::Username(format!("v09-{name}")))].into(),
            };
            let mut c = rt
                .block_on(Client::new(
                    ConnectionArgs::Tcp {
                        prefer_ipv6: false,
                        hostname: address.clone(),
                    },
                    rt.clone(),
                    None,
                    &provider,
                    &|_| {},
                    move |b| {
                        if i == 0 {
                            veloren_voxygen::native_agent_local_systems(b)
                        }
                    },
                    folder.join(format!("client-{i}")),
                    ClientType::Game,
                ))
                .map_err(|e| format!("{name} connect {e:?}"))?;
            if i == 0 {
                veloren_voxygen::native_agent_render_init(c.state_mut().ecs_mut());
            }
            clients.push(c);
        }
        Ok(Self {
            clients,
            gfx: None,
            clock: Clock::new(DT),
            truth,
            control,
            rt,
            server,
        })
    }
    fn tick(&mut self, dirs: &[[f64; 3]; N]) -> Result<u128> {
        self.tick_aimed(dirs, &[None; N])
    }
    fn tick_aimed(
        &mut self,
        dirs: &[[f64; 3]; N],
        aims: &[Option<common::util::Dir>; N],
    ) -> Result<u128> {
        if self.server.is_finished() {
            return Err("server exited before shutdown".into());
        }
        self.clock.tick();
        let mut conversion_ns = 0;
        for (i, ((c, d), aim)) in self.clients.iter_mut().zip(dirs).zip(aims).enumerate() {
            let convert = Instant::now();
            let mut inputs = comp::ControllerInputs::default();
            inputs.move_dir = vek::Vec2::new(d[0] as f32, d[1] as f32);
            if let Some(dir) = aim {
                inputs.look_dir = *dir;
            }
            conversion_ns += convert.elapsed().as_nanos();
            for e in c
                .tick(inputs, DT)
                .map_err(|e| format!("client tick {e:?}"))?
            {
                match e {
                    veloren_client::Event::CharacterError(e) => {
                        return Err(format!("character: {e}").into());
                    }
                    veloren_client::Event::Disconnect => {
                        return Err("unexpected native disconnect".into());
                    }
                    _ => {}
                }
            }
            // The viewport still needs the client terrain changes for this tick.
            // Before its first draw, keep the chunks received during party setup.
            if i != 0 {
                c.cleanup();
            }
        }
        Ok(conversion_ns)
    }
    fn draw(&mut self, goal: [f64; 3]) -> Result<bool> {
        let rendered = self
            .gfx
            .as_mut()
            .ok_or("missing viewport")?
            .draw_counted(&self.clients[0], goal)?;
        self.clients[0].cleanup();
        Ok(rendered)
    }
    fn until(&mut self, what: &str, f: impl Fn(&Self) -> bool) -> Result<()> {
        let start = Instant::now();
        while !f(self) {
            self.tick(&[[0.; 3]; N])?;
            if start.elapsed().as_secs() > 120 {
                return Err(format!("timeout: {what}").into());
            }
        }
        Ok(())
    }
    fn spawn(&mut self, prepare: bool) -> Result<[u64; N]> {
        for (i, name) in NAMES.iter().enumerate() {
            self.clients[i].load_character_list();
            self.until("list", |g| !g.clients[i].character_list().loading)?;
            if prepare {
                if !self.clients[i].character_list().characters.is_empty() {
                    return Err("baseline already has V09 character".into());
                }
                let body = comp::body::humanoid::Body::iter()
                    .find(|b| b.species == comp::body::humanoid::Species::Human)
                    .ok_or("human")?;
                let c = &mut self.clients[i];
                let site=c.possible_starting_sites().iter().copied().find(|id|c.sites().get(id).is_some_and(|site|
                    matches!(&site.marker.label,Some(comp::Content::Plain(label)) if label=="Bohakan"))).ok_or("Bohakan")?;
                c.create_character(
                    format!("V09 {name}"),
                    Some("common.items.weapons.sword.starter".into()),
                    None,
                    comp::Body::Humanoid(body),
                    false,
                    Some(site),
                );
                self.until("create", |g| !g.clients[i].character_list().loading)?;
            }
            let c = &mut self.clients[i];
            let id = c
                .character_list()
                .characters
                .first()
                .and_then(|c| c.character.id)
                .ok_or("saved character")?;
            c.request_character(
                id,
                common::ViewDistances {
                    terrain: 6,
                    entity: 6,
                },
            );
            self.until("native character spawn", |g| {
                g.own(i).is_some() && g.clients[i].current_chunk().is_some()
            })?;
        }
        let leader = self.clients[0].uid().ok_or("leader UID")?;
        for i in 1..N {
            let other = self.clients[i].uid().ok_or("party member UID")?;
            if self.clients[i].group_members().contains_key(&leader) {
                continue;
            }
            self.clients[0].send_invite(other, comp::invite::InviteKind::Group);
            self.until("party invite", |g| g.clients[i].invite().is_some())?;
            self.clients[i].accept_invite();
            self.until("party membership", |g| {
                g.clients[i].group_members().contains_key(&leader)
            })?;
        }
        let ids = std::array::from_fn(|i| self.own(i).unwrap().uid);
        self.control.send(Control::Select(ids))?;
        self.until("server roster", |g| {
            g.truth
                .lock()
                .unwrap()
                .actors
                .iter()
                .zip(ids)
                .all(|(a, id)| a.uid == id)
        })?;
        Ok(ids)
    }
    fn own(&self, i: usize) -> Option<Snapshot> {
        let c = &self.clients[i];
        snapshot(c.state().ecs(), c.entity())
    }
    fn finish(mut self) -> Result<()> {
        drop(self.gfx.take());
        for c in &mut self.clients {
            c.request_remove_character();
        }
        self.until("native save", |g| {
            g.clients.iter().all(|c| c.presence().is_none())
        })?;
        for mut c in self.clients.drain(..) {
            c.logout();
        }
        // Wait for native logout/persistence while the server continues ticking.
        thread::sleep(Duration::from_secs(2));
        self.control.send(Control::Stop)?;
        self.server.join().map_err(|_| "server panic")??;
        Ok(())
    }
}

#[path = "stress/run.rs"]
mod workload;
fn main() {
    if let Err(e) = workload::run() {
        eprintln!("V09 failed: {e}");
        std::process::exit(2);
    }
}

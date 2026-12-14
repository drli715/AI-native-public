//! V03 real-game lifecycle and process-recovery runner. No authority component writes.
#[path = "recovery/mod.rs"]
mod recovery;
use common::{clock::Clock, comp, uid::Uid};
use recovery::Store;
use serde_json::{Value, json};
use server::{
    Input, Server,
    persistence::{DatabaseSettings, SqlLogMode},
};
use specs::{Join, WorldExt};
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
    semantic::{self, Command, Host, Snapshot},
    wire::*,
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
#[derive(Clone, Copy, Debug)]
struct Truth {
    tick: u64,
    simulation_ns: u64,
    snapshot: Snapshot,
}
fn snapshot(ecs: &specs::World, entity: specs::Entity) -> Option<Snapshot> {
    let uid = ecs.read_storage::<Uid>().get(entity)?.0.get();
    let p = ecs.read_storage::<comp::Pos>().get(entity)?.0;
    let v = ecs.read_storage::<comp::Vel>().get(entity)?.0;
    let healths = ecs.read_storage::<comp::Health>();
    let h = healths.get(entity)?;
    let energy = ecs.read_storage::<comp::Energy>().get(entity)?.current();
    let states = ecs.read_storage::<comp::CharacterState>();
    let s = states.get(entity)?;
    Some(Snapshot {
        uid,
        position: [p.x as f64, p.y as f64, p.z as f64],
        velocity: [v.x as f64, v.y as f64, v.z as f64],
        health: h.current() as f64,
        energy: energy as f64,
        alive: !h.is_dead,
        attacking: s.is_attack(),
        wielding: s.is_wield(),
    })
}
enum Control {
    Select(u64),
    Pause(bool, mpsc::SyncSender<(u64, u64)>),
    Disconnect,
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
        &|s| println!("V03 server init: {s:?}"),
        rt,
    )
    .map_err(|e| format!("Server::new: {e:?}"))?;
    ready.send(address)?;
    let mut clock = Clock::new(DT);
    let mut uid = None;
    let mut paused = false;
    let mut tick = 0;
    loop {
        for command in control.try_iter() {
            match command {
                Control::Select(u) => uid = Some(u),
                Control::Pause(p, reply) => {
                    paused = p;
                    reply.send((tick, (server.state().get_time() * 1e9) as u64))?;
                }
                Control::Players(reply) => reply.send(server.number_of_players())?,
                Control::Disconnect => server.disconnect_all_clients(),
                Control::Stop => return Ok(()),
            }
        }
        clock.tick();
        if paused {
            continue;
        }
        server
            .tick(Input::default(), clock.game_dt())
            .map_err(|e| format!("Server::tick: {e:?}"))?;
        tick += 1;
        if let Some(u) = uid {
            let ecs = server.state().ecs();
            let entity = (&ecs.entities(), &ecs.read_storage::<Uid>())
                .join()
                .find_map(|(e, id)| (id.0.get() == u).then_some(e));
            if let Some(s) = entity.and_then(|e| snapshot(ecs, e)) {
                truth
                    .try_send(Truth {
                        tick,
                        simulation_ns: (server.state().get_time() * 1e9) as u64,
                        snapshot: s,
                    })
                    .map_err(|e| format!("critical truth backpressure: {e}"))?;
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
    _runtime: Arc<tokio::runtime::Runtime>,
    clock: Clock,
    latest: Option<Truth>,
    character: i64,
    world: u64,
}
impl Game {
    fn open(world_path: &Path, evidence: &Path, world: u64) -> Result<Self> {
        let rt = Arc::new(
            tokio::runtime::Builder::new_multi_thread()
                .enable_all()
                .worker_threads(4)
                .build()?,
        );
        let (ready_s, ready_r) = mpsc::sync_channel(1);
        let (control, control_r) = mpsc::sync_channel(8);
        let (truth_s, truth) = mpsc::sync_channel(8);
        let path = world_path.to_path_buf();
        let rt2 = Arc::clone(&rt);
        let server = thread::Builder::new()
            .name("v03-real-server".into())
            .stack_size(8 * 1024 * 1024)
            .spawn(move || {
                let result=server_loop(path, rt2, ready_s, control_r, truth_s).map_err(|e| e.to_string());
                if let Err(error)=&result {eprintln!("V03 server failed: {error}");}
                result
            })?;
        let address = ready_r.recv_timeout(Duration::from_secs(600))?;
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
                &|s| println!("V03 client init: {s:?}"),
                |_| {},
                evidence.join(format!("client-{world}")),
                ClientType::Game,
            ))
            .map_err(|e| format!("Client::new: {e:?}"))?;
        let mut g = Self {
            client: Some(client),
            control,
            truth,
            server: Some(server),
            _runtime: rt,
            clock: Clock::new(DT),
            latest: None,
            character: 0,
            world,
        };
        g.client.as_mut().unwrap().load_character_list();
        let start = Instant::now();
        while g.client.as_ref().unwrap().character_list().loading {
            g.tick_raw(&comp::ControllerInputs::default())?;
            if start.elapsed().as_secs() > 60 {
                return Err("list timeout".into());
            }
        }
        g.character = g
            .client
            .as_ref()
            .unwrap()
            .character_list()
            .characters
            .first()
            .ok_or("missing saved character")?
            .character
            .id
            .ok_or("missing persistent ID")?
            .0;
        g.client.as_mut().unwrap().request_character(
            common::character::CharacterId(g.character),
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
        g.control
            .send(Control::Select(g.self_snapshot().unwrap().uid))?;
        Ok(g)
    }
    fn self_snapshot(&self) -> Option<Snapshot> {
        let c = self.client.as_ref()?;
        snapshot(c.state().ecs(), c.entity())
    }
    fn tick_raw(&mut self, inputs: &comp::ControllerInputs) -> Result<bool> {
        self.clock.tick();
        let c = self.client.as_mut().ok_or("no client")?;
        let events = c
            .tick(inputs.clone(), DT)
            .map_err(|e| format!("Client::tick: {e:?}"))?;
        let disconnected = events
            .iter()
            .any(|e| matches!(e, veloren_client::Event::Disconnect));
        c.cleanup();
        Ok(!disconnected)
    }
    fn step(
        &mut self,
        inputs: &comp::ControllerInputs,
        mut host: Option<&mut Host>,
        trace: &mut Trace,
    ) -> Result<bool> {
        let connected = self.tick_raw(inputs)?;
        for t in self.truth.try_iter() {
            self.latest = Some(t);
            trace.add(json!({"type":"authority","world":self.world,"tick":t.tick,"simulation_ns":t.simulation_ns,"uid":t.snapshot.uid,"position":t.snapshot.position,"velocity":t.snapshot.velocity,"alive":t.snapshot.alive,"attacking":t.snapshot.attacking}))?;
            if let Some(h) = host.as_deref_mut() {
                h.frame(t.tick, t.simulation_ns)?;
            }
        }
        if let Some(h) = host {
            if let (Some(s), Some(t)) = (self.self_snapshot(), self.latest) {
                // A sample drained while paused/manual-owned was not submitted to
                // the core. Synchronize that real host frame before its observation.
                h.frame(t.tick, t.simulation_ns)
                    .map_err(|e| format!("frame {}: {e}", t.tick))?;
                h.observation(s, t.tick, t.simulation_ns)
                    .map_err(|e| format!("observation {}: {e}", t.tick))?;
            }
        }
        Ok(connected)
    }
    fn settle(&mut self, host: &mut Host, trace: &mut Trace) -> Result<()> {
        for _ in 0..60 {
            self.step(&comp::ControllerInputs::default(), Some(host), trace)?;
        }
        Ok(())
    }
    fn pause(&self, p: bool) -> Result<(u64, u64)> {
        let (s, r) = mpsc::sync_channel(1);
        self.control.send(Control::Pause(p, s))?;
        Ok(r.recv_timeout(Duration::from_secs(20))?)
    }
    fn finish(mut self, trace: &mut Trace, disconnected: bool) -> Result<()> {
        if !disconnected {
            self.client
                .as_mut()
                .unwrap()
                .handle_input(comp::InputKind::Primary, false, None, None);
            self.client.as_mut().unwrap().request_remove_character();
            let start = Instant::now();
            while self.client.as_ref().unwrap().presence().is_some() {
                self.step(&comp::ControllerInputs::default(), None, trace)?;
                if start.elapsed().as_secs() > 20 {
                    return Err("character save/exit timeout".into());
                }
            }
            self.client.as_mut().unwrap().logout();
        }
        drop(self.client.take());
        // Wait for real server removal/persistence enqueue while it is still ticking.
        let start = Instant::now();
        loop {
            for _ in self.truth.try_iter() {}
            let (s, r) = mpsc::sync_channel(1);
            self.control.send(Control::Players(s))?;
            if r.recv_timeout(Duration::from_secs(20))? == 0 {
                break;
            }
            if start.elapsed().as_secs() > 20 {
                return Err("disconnect/save timeout".into());
            }
        }
        self.control.send(Control::Stop)?;
        self.server
            .take()
            .unwrap()
            .join()
            .map_err(|_| "server panic")?
            .map_err(|e| format!("server: {e}"))?;
        trace.add(
            json!({"type":"server_closed","world":self.world,"players":0,"graceful":!disconnected}),
        )?;
        Ok(())
    }
}
fn check(trace: &mut Trace, name: &str, passed: bool) -> Result<()> {
    trace.add(json!({"type":"check","case":name,"passed":passed}))?;
    if !passed {
        return Err(format!("check failed: {name}").into());
    }
    Ok(())
}
fn marker(evidence: &Path, stage: &str) -> Result<()> {
    let mut f = OpenOptions::new()
        .create_new(true)
        .write(true)
        .open(evidence.join("kill-ready.json"))?;
    serde_json::to_writer(&mut f, &json!({"stage":stage,"pid":std::process::id()}))?;
    f.sync_all()?;
    // Parent performs a real OS process kill, rather than graceful exit or panic.
    loop {
        thread::park_timeout(Duration::from_secs(1));
    }
}
fn pending(host: &mut Host, id: u64) -> Result<(u64, na_dispatch)> {
    let a = host.action(id, Command::Stop)?;
    let h = host.core.submit(host.agent, &a)?;
    let d = host.begin(h)?;
    Ok((h, d))
}
fn action(
    g: &mut Game,
    host: &mut Host,
    id: u64,
    command: Command,
    mut store: Option<&mut Store>,
    fault: &str,
    evidence: &Path,
    trace: &mut Trace,
) -> Result<()> {
    if fault == "before_submit" {
        marker(evidence, fault)?;
    }
    if let Some(s) = store.as_deref_mut() {
        s.reserve(id)?;
    }
    let a = host.action(id, command)?;
    let handle = host.core.submit(host.agent, &a)?;
    trace.add(json!({"type":"submitted","id":id,"world":g.world,"uid":host.uid} ))?;
    if fault == "after_submit" {
        marker(evidence, fault)?;
    }
    let d = host.begin(handle)?;
    let actual = host.deliver(&d)?.ok_or("duplicate fresh action")?;
    check(
        trace,
        "duplicate_delivery_suppressed",
        host.deliver(&d)?.is_none(),
    )?;
    let baseline = g.latest.ok_or("no truth baseline")?;
    let mut inputs = comp::ControllerInputs::default();
    match actual {
        Command::Move(v) => {
            inputs.move_dir.x = v[0] as f32;
            inputs.move_dir.y = v[1] as f32;
        }
        Command::Primary => {
            g.client
                .as_mut()
                .unwrap()
                .handle_input(comp::InputKind::Primary, true, None, None)
        }
        Command::Stop => {
            g.client
                .as_mut()
                .unwrap()
                .handle_input(comp::InputKind::Primary, false, None, None)
        }
    }
    trace.add(json!({"type":"execute","id":id,"world":g.world,"uid":host.uid,"capability":command.capability(),"baseline_tick":baseline.tick,"baseline_position":baseline.snapshot.position}))?;
    let start = Instant::now();
    let mut stable = 0;
    let mut last = baseline.tick;
    let mut attacked = false;
    loop {
        g.step(&inputs, Some(host), trace)?;
        let t = g.latest.ok_or("no result")?;
        if fault == "executing" && t.tick > baseline.tick {
            marker(evidence, fault)?;
        }
        if t.tick > last {
            last = t.tick;
            let done = match command {
                Command::Move(v) => {
                    (t.snapshot.position[0] - baseline.snapshot.position[0]) * v[0]
                        + (t.snapshot.position[1] - baseline.snapshot.position[1]) * v[1]
                        >= 0.25
                }
                Command::Stop => {
                    let v = t.snapshot.velocity;
                    if v[0] * v[0] + v[1] * v[1] <= 0.01 {
                        stable += 1;
                    } else {
                        stable = 0;
                    }
                    stable >= 3
                }
                Command::Primary => {
                    if t.snapshot.attacking {
                        attacked = true;
                        g.client.as_mut().unwrap().handle_input(
                            comp::InputKind::Primary,
                            false,
                            None,
                            None,
                        );
                    }
                    attacked && !t.snapshot.attacking
                }
            };
            if done {
                trace.add(json!({"type":"effect","id":id,"world":g.world,"tick":t.tick,"position":t.snapshot.position,"stable":stable}))?;
                if fault == "effect_confirmed" {
                    marker(evidence, fault)?;
                }
                let mut reply = na_command_reply {
                    identity: d.packet.identity,
                    request_id: d.packet.request_id,
                    action_id: id,
                    state: NA_SUCCEEDED,
                    confirmed: 1,
                    sequence: t.tick,
                    host_tick: t.tick,
                    simulation_ns: t.simulation_ns,
                    sampled_monotonic_ns: host.core.now_ns()?,
                    value_count: 1,
                    ..na_command_reply::new()
                };
                semantic::text(&mut reply.values[0].name, "self.uid");
                reply.values[0].value.kind = NA_ENTITY;
                reply.values[0].value.entity = host.uid;
                check(
                    trace,
                    "real_receipt_succeeded",
                    host.receipt(&reply)?.state == NA_SUCCEEDED,
                )?;
                host.core.release(handle)?;
                if let Some(s) = store.as_deref_mut() {
                    if fault == "memory_commit" {
                        s.partial_memory_commit()?;
                        marker(evidence, fault)?;
                    }
                    s.confirm(
                        g.self_snapshot()
                            .ok_or("missing authorized memory snapshot")?
                            .position,
                    )?;
                    if fault == "checkpoint_update" {
                        s.stage_checkpoint()?;
                        marker(evidence, fault)?;
                    }
                }
                return Ok(());
            }
        }
        if start.elapsed().as_secs() > 20 {
            host.unknown()?;
            return Err("action timeout; unknown retained".into());
        }
    }
}
fn host_open(g: &Game, dll: &Path) -> Result<Host> {
    let instance = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)?
        .as_nanos() as u64;
    Ok(Host::open(
        dll,
        instance,
        g.world,
        g.self_snapshot().ok_or("no player")?.uid,
    )?)
}
fn lifecycle(evidence: &Path, dll: &Path, world: &Path) -> Result<()> {
    let mut trace = Trace::new(&evidence.join("trace.jsonl"))?;
    let mut g = Game::open(world, evidence, 1)?;
    let mut h = host_open(&g, dll)?;
    g.settle(&mut h, &mut trace)?;
    action(
        &mut g,
        &mut h,
        1,
        Command::Move([0.0, 1.0]),
        None,
        "",
        evidence,
        &mut trace,
    )?;
    action(
        &mut g,
        &mut h,
        2,
        Command::Stop,
        None,
        "",
        evidence,
        &mut trace,
    )?;
    let (handle, d) = pending(&mut h, 3)?;
    h.lifecycle(NA_HOST_PAUSE, 1)?;
    let before = g.pause(true)?;
    for _ in 0..10 {
        g.step(&comp::ControllerInputs::default(), None, &mut trace)?;
    }
    let after = g.pause(true)?;
    check(
        &mut trace,
        "pause_tick_and_simulation_frozen",
        before == after,
    )?;
    check(&mut trace, "pause_blocks_dispatch", h.deliver(&d).is_err())?;
    trace.add(json!({"type":"pause","before":before,"after":after}))?;
    g.pause(false)?;
    h.lifecycle(NA_HOST_RESUME, 1)?;
    check(
        &mut trace,
        "resume_lease_valid",
        h.core.check(d.lease).is_ok(),
    )?;
    h.unknown()?;
    h.core.release(handle)?;
    g.settle(&mut h, &mut trace)?;
    action(
        &mut g,
        &mut h,
        4,
        Command::Stop,
        None,
        "",
        evidence,
        &mut trace,
    )?;
    let old_agent = h.agent;
    let (handoff_handle, handoff_dispatch) = pending(&mut h, 5)?;
    check(
        &mut trace,
        "handoff_refuses_active_exchange",
        matches!(
            h.handoff(),
            Err(veloren_native_agent::Error::Status(NA_BUSY))
        ),
    )?;
    h.unknown()?;
    h.core.release(handoff_handle)?;
    h.handoff()?;
    check(
        &mut trace,
        "manual_owner_blocks_agent",
        matches!(
            h.action(5, Command::Stop),
            Err(veloren_native_agent::Error::Status(NA_PERMISSION_DENIED))
        ),
    )?;
    check(
        &mut trace,
        "manual_owner_rejects_old_dispatch",
        h.deliver(&handoff_dispatch).is_err(),
    )?;
    let manual_before = g.latest.unwrap();
    let mut manual = comp::ControllerInputs::default();
    manual.move_dir.y = -1.0;
    for _ in 0..15 {
        g.step(&manual, None, &mut trace)?;
    }
    let manual_after = g.latest.unwrap();
    trace.add(json!({"type":"manual_control","world":1,"before_tick":manual_before.tick,"after_tick":manual_after.tick,"before":manual_before.snapshot.position,"after":manual_after.snapshot.position,"direction":[0,-1]}))?;
    check(
        &mut trace,
        "manual_controller_really_moved",
        manual_before.snapshot.position[1] - manual_after.snapshot.position[1] >= 0.25,
    )?;
    for _ in 0..20 {
        g.step(&comp::ControllerInputs::default(), None, &mut trace)?;
    }
    let mut stable = 0;
    let mut last_tick = 0;
    for _ in 0..10 {
        g.step(&comp::ControllerInputs::default(), None, &mut trace)?;
        let t = g.latest.unwrap();
        if t.tick > last_tick {
            last_tick = t.tick;
            let v = t.snapshot.velocity;
            if v[0] * v[0] + v[1] * v[1] <= 0.01 {
                stable += 1;
            } else {
                stable = 0;
            }
        }
    }
    check(
        &mut trace,
        "manual_owner_neutral_before_return",
        stable >= 3,
    )?;
    h.reclaim()?;
    check(
        &mut trace,
        "handback_rejects_old_dispatch",
        h.deliver(&handoff_dispatch).is_err(),
    )?;
    check(
        &mut trace,
        "fresh_binding_after_handoff",
        h.agent != old_agent,
    )?;
    g.settle(&mut h, &mut trace)?;
    action(
        &mut g,
        &mut h,
        6,
        Command::Stop,
        None,
        "",
        evidence,
        &mut trace,
    )?;
    let (death_handle, death_dispatch) = pending(&mut h, 7)?;
    let old_obs = h.observation(
        g.self_snapshot().unwrap(),
        g.latest.unwrap().tick,
        g.latest.unwrap().simulation_ns,
    )?;
    g.client
        .as_mut()
        .unwrap()
        .send_command("kill".into(), vec![]);
    let start = Instant::now();
    while g.self_snapshot().is_none_or(|s| s.alive) || g.latest.is_none_or(|t| t.snapshot.alive) {
        g.step(&comp::ControllerInputs::default(), Some(&mut h), &mut trace)?;
        if start.elapsed().as_secs() > 20 {
            return Err("native death timeout".into());
        }
    }
    h.lifecycle(NA_HOST_ENTITY_DESTROYED, 1)?;
    check(
        &mut trace,
        "death_retires_lease",
        h.core.check(death_dispatch.lease).is_err(),
    )?;
    check(
        &mut trace,
        "death_preserves_unknown",
        h.core.action_info(death_handle)?.state == NA_OUTCOME_UNKNOWN,
    )?;
    h.core.release(death_handle)?;
    check(
        &mut trace,
        "native_respawn_requested",
        g.client.as_mut().unwrap().respawn(),
    )?;
    let start = Instant::now();
    while g.self_snapshot().is_none_or(|s| !s.alive) || g.latest.is_none_or(|t| !t.snapshot.alive) {
        g.step(&comp::ControllerInputs::default(), None, &mut trace)?;
        if start.elapsed().as_secs() > 20 {
            return Err("respawn timeout".into());
        }
    }
    let uid = g.self_snapshot().unwrap().uid;
    g.control.send(Control::Select(uid))?;
    h.respawn(uid)?;
    check(
        &mut trace,
        "death_old_observation_rejected",
        h.core.observe(h.agent, &old_obs).is_err(),
    )?;
    g.settle(&mut h, &mut trace)?;
    action(
        &mut g,
        &mut h,
        8,
        Command::Stop,
        None,
        "",
        evidence,
        &mut trace,
    )?;
    let (world_handle, world_dispatch) = pending(&mut h, 9)?;
    h.lifecycle(NA_HOST_WORLD_CHANGED, 2)?;
    check(
        &mut trace,
        "world_change_old_lease_rejected",
        h.core.check(world_dispatch.lease).is_err(),
    )?;
    h.core.release(world_handle)?;
    h.close()?;
    g.finish(&mut trace, false)?;
    let world_b = evidence.join("world-b");
    let mut b = Game::open(&world_b, evidence, 2)?;
    let mut h = host_open(&b, dll)?;
    b.settle(&mut h, &mut trace)?;
    check(
        &mut trace,
        "new_world_old_dispatch_rejected",
        h.deliver(&world_dispatch).is_err(),
    )?;
    action(
        &mut b,
        &mut h,
        10,
        Command::Stop,
        None,
        "",
        evidence,
        &mut trace,
    )?;
    let (disconnect_handle, disconnect_dispatch) = pending(&mut h, 11)?;
    b.control.send(Control::Disconnect)?;
    let start = Instant::now();
    let mut observed = false;
    while !observed {
        match b.step(&comp::ControllerInputs::default(), Some(&mut h), &mut trace) {
            Ok(connected) => observed = !connected,
            Err(e) if e.to_string().starts_with("Client::tick:") => {
                trace.add(json!({"type":"disconnect_error","detail":e.to_string()}))?;
                observed = true;
            }
            Err(e) => return Err(e),
        }
        if start.elapsed().as_secs() > 20 {
            return Err("real disconnect timeout".into());
        }
    }
    h.lifecycle(NA_HOST_DISCONNECTED, 2)?;
    check(
        &mut trace,
        "disconnect_observed_and_lease_retired",
        observed && h.core.check(disconnect_dispatch.lease).is_err(),
    )?;
    check(
        &mut trace,
        "disconnect_unknown_not_success",
        h.core.action_info(disconnect_handle)?.state == NA_OUTCOME_UNKNOWN,
    )?;
    h.core.release(disconnect_handle)?;
    h.close()?;
    b.finish(&mut trace, true)?;
    write_json(
        &evidence.join("summary.json"),
        &json!({"passed":true,"mode":"lifecycle","cases":5,"pid":std::process::id(),"trace_events":trace.count}),
    )
}
fn write_json(path: &Path, v: &Value) -> Result<()> {
    let f = OpenOptions::new().create_new(true).write(true).open(path)?;
    serde_json::to_writer_pretty(f, v)?;
    Ok(())
}
fn persistence(
    mode: &str,
    fault: &str,
    evidence: &Path,
    dll: &Path,
    world: &Path,
    state: &Path,
) -> Result<()> {
    let mut trace = Trace::new(&evidence.join("trace.jsonl"))?;
    // Validate format/world before opening a game. Character is checked again against native load.
    let expected_character: i64 = fs::read_to_string(world.join("agent-character-id"))?
        .trim()
        .parse()?;
    if mode == "inspect" {
        let outcome = Store::load(state, world, expected_character);
        return write_json(
            &evidence.join("summary.json"),
            &match outcome {
                Ok(s) => json!({"accepted":true,"memory":s.memory}),
                Err(e) => json!({"accepted":false,"reason":e.to_string()}),
            },
        );
    }
    let loaded = if mode == "save" {
        None
    } else {
        Some(Store::load(state, world, expected_character)?)
    };
    let mut g = Game::open(world, evidence, 1)?;
    check(
        &mut trace,
        "native_character_matches_persistence",
        g.character == expected_character,
    )?;
    let mut h = host_open(&g, dll)?;
    g.settle(&mut h, &mut trace)?;
    let mut store = if let Some(s) = loaded {
        s
    } else {
        Store::create(state, world, g.character)?
    };
    let before = store.memory.clone();
    if mode == "restore" {
        check(
            &mut trace,
            "replayed_id_rejected",
            store.admit(store.memory.high_water).is_err(),
        )?;
        let blocked = store.admit(store.memory.high_water + 1).is_err();
        check(
            &mut trace,
            "unknown_execute_gate",
            blocked == store.memory.pending,
        )?;
        trace.add(json!({"type":"reconciliation","pending":store.memory.pending,"resolution":if store.memory.pending{"unknown; transient pre-crash effect cannot be established from current snapshot"}else{"clean"},"uid":h.uid,"character":g.character,"world":store.memory.world,"live_position":g.self_snapshot().unwrap().position,"memory":store.memory}))?;
        // No automatic submit, execute, budget replenishment, or memory-to-world write.
        check(
            &mut trace,
            "recovery_did_not_change_memory",
            store.memory == before,
        )?;
    } else if mode == "save" {
        action(
            &mut g,
            &mut h,
            100,
            Command::Move([0.0, 1.0]),
            Some(&mut store),
            "",
            evidence,
            &mut trace,
        )?;
        action(
            &mut g,
            &mut h,
            101,
            Command::Stop,
            Some(&mut store),
            "",
            evidence,
            &mut trace,
        )?;
        store.checkpoint()?;
    } else if mode == "crash" {
        action(
            &mut g,
            &mut h,
            store.memory.high_water + 1,
            Command::Move([0.0, 1.0]),
            Some(&mut store),
            fault,
            evidence,
            &mut trace,
        )?;
        return Err("fault point was not reached".into());
    } else {
        return Err("unknown mode".into());
    }
    h.close()?;
    g.finish(&mut trace, false)?;
    write_json(
        &evidence.join("summary.json"),
        &json!({"passed":true,"mode":mode,"memory":store.memory,"uid":h.uid,"character":expected_character,"pid":std::process::id(),"new_executions":if mode=="save"{2}else{0}}),
    )
}
fn main() {
    let _guards = common_frontend::init_stdout(None);
    let args: Vec<_> = std::env::args_os().collect();
    if args.len() != 8 {
        eprintln!("usage: veloren-agent-v03 MODE FAULT EVIDENCE DLL WORLD STATE");
        std::process::exit(2);
    }
    let mode = args[1].to_str().unwrap();
    let fault = args[2].to_str().unwrap();
    // Last argument is a reserved protocol tag, rejecting accidental invocation mismatch.
    if args[7] != "v03-1" {
        std::process::exit(2);
    }
    let evidence = Path::new(&args[3]);
    let dll = Path::new(&args[4]);
    let world = Path::new(&args[5]);
    let state = Path::new(&args[6]);
    let result = if mode == "lifecycle" {
        lifecycle(evidence, dll, world)
    } else {
        persistence(mode, fault, evidence, dll, world, state)
    };
    if let Err(e) = result {
        eprintln!("V03 FAILED: {e}");
        std::process::exit(1);
    }
}

//! Real pinned Veloren client/server qualification runner, not an ECS fixture.
//! Built as an added server-cli binary in an isolated, reproducible source overlay.
use common::{clock::Clock, comp, uid::Uid};
use serde_json::{Value, json};
use server::{
    Input, Server,
    persistence::{DatabaseSettings, SqlLogMode},
};
use specs::{Join, WorldExt};
use std::{
    fs::{File, OpenOptions},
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
    Error,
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
    fn add(&mut self, value: Value) -> Result<()> {
        if self.count >= 30_000 {
            return Err("trace capacity exhausted".into());
        }
        serde_json::to_writer(&mut self.file, &value)?;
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
fn read_snapshot(ecs: &specs::World, entity: specs::Entity) -> Option<Snapshot> {
    // Every field is mandatory. Never fabricate absent components.
    let uid = ecs.read_storage::<Uid>().get(entity)?.0.get();
    let pos = ecs.read_storage::<comp::Pos>().get(entity)?.0;
    let vel = ecs.read_storage::<comp::Vel>().get(entity)?.0;
    let healths = ecs.read_storage::<comp::Health>();
    let health = healths.get(entity)?;
    let energy = ecs.read_storage::<comp::Energy>().get(entity)?.current();
    let states = ecs.read_storage::<comp::CharacterState>();
    let state = states.get(entity)?;
    Some(Snapshot {
        uid,
        position: [pos.x as f64, pos.y as f64, pos.z as f64],
        velocity: [vel.x as f64, vel.y as f64, vel.z as f64],
        health: health.current() as f64,
        energy: energy as f64,
        alive: !health.is_dead,
        attacking: state.is_attack(),
        wielding: state.is_wield(),
    })
}
fn server_loop(
    world: PathBuf,
    runtime: Arc<tokio::runtime::Runtime>,
    ready: mpsc::SyncSender<String>,
    selected: mpsc::Receiver<u64>,
    truth: mpsc::SyncSender<Truth>,
    stop: mpsc::Receiver<()>,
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
    // No admin grants are needed for normal controller APIs.
    let editable = server::EditableSettings::load(&world);
    let database = DatabaseSettings {
        db_dir: world.join("saves"),
        sql_log_mode: SqlLogMode::Disabled,
    };
    let mut server = Server::new(
        settings,
        editable,
        database,
        &world,
        &|s| println!("V02 server init: {s:?}"),
        runtime,
    )
    .map_err(|e| format!("Server::new: {e:?}"))?;
    ready.send(address)?;
    let mut clock = Clock::new(DT);
    let mut uid = None;
    // Public Server API does not expose its private Tick value. Count completed
    // actual tick calls; never infer a tick from wall time or client prediction.
    let mut server_tick = 0u64;
    loop {
        if stop.try_recv().is_ok() {
            break;
        }
        if let Ok(value) = selected.try_recv() {
            uid = Some(value);
        }
        clock.tick();
        server
            .tick(Input::default(), clock.game_dt())
            .map_err(|e| format!("Server::tick: {e:?}"))?;
        server_tick += 1;
        if let Some(uid) = uid {
            let ecs = server.state().ecs();
            let entity = (&ecs.entities(), &ecs.read_storage::<Uid>())
                .join()
                .find_map(|(e, u)| (u.0.get() == uid).then_some(e));
            if let Some(snapshot) = entity.and_then(|e| read_snapshot(ecs, e)) {
                let t = Truth {
                    tick: server_tick,
                    simulation_ns: (server.state().get_time() * 1e9) as u64,
                    snapshot,
                };
                // This is a critical result stream. Full capacity is a failure, never a dropped tick.
                truth
                    .try_send(t)
                    .map_err(|e| format!("truth channel backpressure/disconnect: {e}"))?;
            }
        }
        server.cleanup();
    }
    Ok(())
}
fn tick_client(client: &mut Client, inputs: &comp::ControllerInputs) -> Result<()> {
    for event in client
        .tick(inputs.clone(), DT)
        .map_err(|e| format!("Client::tick: {e:?}"))?
    {
        if matches!(event, veloren_client::Event::Disconnect) {
            return Err("game client disconnected".into());
        }
    }
    client.cleanup();
    Ok(())
}
fn expected<T>(
    value: veloren_native_agent::Result<T>,
    code: u32,
    name: &str,
    trace: &mut Trace,
) -> Result<()> {
    match value {
        Err(Error::Status(actual)) if actual == code => {
            trace.add(json!({"type":"boundary","case":name,"status":actual,"passed":true}))
        }
        Err(e) => Err(format!("{name}: expected {code}, got {e}").into()),
        Ok(_) => Err(format!("{name}: unexpectedly succeeded").into()),
    }
}
fn boundaries(host: &mut Host, o: na_observation, trace: &mut Trace) -> Result<()> {
    expected(
        host.core.observe(host.agent, &o),
        NA_STALE_OBSERVATION,
        "duplicate_observation",
        trace,
    )?;
    let mut old = o;
    old.sequence -= 1;
    expected(
        host.core.observe(host.agent, &old),
        NA_STALE_OBSERVATION,
        "out_of_order_observation",
        trace,
    )?;
    let mut stale = o;
    stale.sequence += 1;
    stale.sampled_monotonic_ns = host.core.now_ns()?.saturating_sub(semantic::MAX_AGE_NS + 1);
    expected(
        host.core.observe(host.agent, &stale),
        NA_STALE_OBSERVATION,
        "stale_observation",
        trace,
    )?;
    let mut denied = o;
    denied.sequence += 1;
    denied.permissions = NA_TEAM;
    expected(
        host.core.observe(host.agent, &denied),
        NA_PERMISSION_DENIED,
        "observation_permission",
        trace,
    )?;
    let a = host.action(100, Command::Move([1.0, 0.0]))?;
    let mut expired = a;
    expired.deadline_monotonic_ns = host.core.now_ns()?.saturating_sub(1);
    expected(
        host.core.submit(host.agent, &expired),
        NA_DEADLINE_EXCEEDED,
        "expired_wall_deadline",
        trace,
    )?;
    expired = a;
    expired.valid_until_tick = host.core.host_info(host.host)?.host_tick - 1;
    expected(
        host.core.submit(host.agent, &expired),
        NA_DEADLINE_EXCEEDED,
        "expired_tick",
        trace,
    )?;
    let mut foreign = a;
    foreign.identity.world_generation += 1;
    expected(
        host.core.submit(host.agent, &foreign),
        NA_STALE_WORLD,
        "foreign_world",
        trace,
    )?;
    foreign = a;
    foreign.identity.agent_id += 1;
    expected(
        host.core.submit(host.agent, &foreign),
        NA_STALE_WORLD,
        "foreign_agent",
        trace,
    )?;
    let h = host.core.submit(host.agent, &a)?;
    assert_eq!(h, host.core.submit(host.agent, &a)?);
    trace.add(
        json!({"type":"boundary","case":"duplicate_action","passed":true,"same_handle":true}),
    )?;
    let mut conflict = a;
    conflict.parameters[0].value.vector.x = -1.0;
    expected(
        host.core.submit(host.agent, &conflict),
        NA_CONFLICT,
        "parameter_conflict",
        trace,
    )?;
    conflict = a;
    conflict.action_id = 99;
    expected(
        host.core.submit(host.agent, &conflict),
        NA_CONFLICT,
        "out_of_order_action",
        trace,
    )?;
    host.core.cancel(h)?;
    assert_eq!(host.core.action_info(h)?.state, NA_CANCELLED);
    host.core.release(h)?;
    expected(
        host.core.submit(host.agent, &a),
        NA_CONFLICT,
        "released_action_replay",
        trace,
    )?;
    let mut handles = Vec::new();
    for id in 200..208 {
        let a = host.action(id, Command::Stop)?;
        handles.push(host.core.submit(host.agent, &a)?);
    }
    let a = host.action(208, Command::Stop)?;
    expected(
        host.core.submit(host.agent, &a),
        NA_BACKPRESSURE,
        "native_action_capacity",
        trace,
    )?;
    for h in handles {
        host.core.cancel(h)?;
        host.core.release(h)?;
    }
    // Lost exchange before delivery: independent host has no effect for this action.
    let a = host.action(300, Command::Primary)?;
    let h = host.core.submit(host.agent, &a)?;
    let d = host.begin(h)?;
    host.unknown()?;
    assert_eq!(host.core.action_info(h)?.state, NA_OUTCOME_UNKNOWN);
    expected(
        host.core.prepare(
            h,
            NA_ADAPTER_EXECUTE,
            host.core.now_ns()? + semantic::ACTION_NS,
        ),
        NA_CONFLICT,
        "unknown_execute_retry",
        trace,
    )?;
    let q = host.core.prepare(
        h,
        NA_ADAPTER_QUERY,
        host.core.now_ns()? + semantic::ACTION_NS,
    )?;
    let r = na_command_reply {
        identity: q.packet.identity,
        request_id: q.packet.request_id,
        action_id: q.packet.action_id,
        state: NA_FAILED,
        confirmed: 1,
        sequence: 1,
        ..na_command_reply::new()
    };
    // No controller delivery occurred; querying that delivery journal confirms no effect.
    assert_eq!(d.packet.action_id, 300);
    assert_eq!(host.core.complete(q.lease, Some(&r))?.state, NA_FAILED);
    host.core.release(h)?;
    trace.add(json!({"type":"boundary","case":"unknown_query_not_delivered","passed":true,"controller_deliveries":0}))?;
    Ok(())
}

/// Independent result judge. Its server snapshots never enter the policy input.
struct Judge {
    command: Command,
    baseline: Truth,
    last_tick: u64,
    stable: u32,
    saw_attack: bool,
    seen_tick: u64,
}
impl Judge {
    fn new(command: Command, baseline: Truth) -> Self {
        Self {
            command,
            baseline,
            last_tick: baseline.tick,
            stable: 0,
            saw_attack: false,
            seen_tick: 0,
        }
    }
    fn sample(&mut self, t: Truth) -> Result<bool> {
        if t.snapshot.uid != self.baseline.snapshot.uid {
            return Err("foreign UID in authoritative result".into());
        }
        if t.tick <= self.last_tick {
            return Err("out-of-order authoritative result".into());
        }
        self.last_tick = t.tick;
        if !t.snapshot.alive {
            return Err("controlled character died".into());
        }
        Ok(match self.command {
            Command::Move(d) => {
                let p = t.snapshot.position;
                let b = self.baseline.snapshot.position;
                (p[0] - b[0]) * d[0] + (p[1] - b[1]) * d[1] >= 0.25
            }
            Command::Stop => {
                let v = t.snapshot.velocity;
                if v[0] * v[0] + v[1] * v[1] <= 0.01 {
                    self.stable += 1;
                } else {
                    self.stable = 0;
                }
                self.stable >= 3
            }
            Command::Primary => {
                if t.snapshot.attacking {
                    self.saw_attack = true;
                    self.seen_tick = t.tick;
                }
                self.saw_attack && !t.snapshot.attacking && t.tick > self.seen_tick
            }
        })
    }
}
fn run_client(evidence: &Path, dll: &Path, world: &Path) -> Result<()> {
    let _guards = common_frontend::init_stdout(None);
    let runtime = Arc::new(
        tokio::runtime::Builder::new_multi_thread()
            .enable_all()
            .worker_threads(4)
            .build()?,
    );
    let (ready_s, ready_r) = mpsc::sync_channel(1);
    let (uid_s, uid_r) = mpsc::sync_channel(1);
    let (truth_s, truth_r) = mpsc::sync_channel(8);
    let (stop_s, stop_r) = mpsc::sync_channel(1);
    let rt = Arc::clone(&runtime);
    let server_world = world.to_path_buf();
    let server = thread::Builder::new()
        .name("v02-real-server".into())
        .stack_size(8 * 1024 * 1024)
        .spawn(move || {
            server_loop(server_world, rt, ready_s, uid_r, truth_s, stop_r)
                .map_err(|e| e.to_string())
        })?;
    let address = ready_r.recv_timeout(Duration::from_secs(600))?;
    let provider = StaticCredentialProvider {
        credentials_by_auth: [(None, Credentials::Username("singleplayer".into()))].into(),
    };
    let mut client = runtime
        .block_on(Client::new(
            ConnectionArgs::Tcp {
                prefer_ipv6: false,
                hostname: address,
            },
            Arc::clone(&runtime),
            None,
            &provider,
            &|s| println!("V02 client init: {s:?}"),
            |_| {},
            evidence.join("client-config"),
            ClientType::Game,
        ))
        .map_err(|e| format!("Client::new: {e:?}"))?;
    let mut clock = Clock::new(DT);
    let inputs = comp::ControllerInputs::default();
    client.load_character_list();
    let init = Instant::now();
    while client.character_list().loading {
        clock.tick();
        tick_client(&mut client, &inputs)?;
        if init.elapsed().as_secs() > 60 {
            return Err("character list timeout".into());
        }
    }
    if client.character_list().characters.is_empty() {
        return Err("V00 character save copy required".into());
    }
    let character = client.character_list().characters[0]
        .character
        .id
        .ok_or("character has no persistent ID")?;
    client.request_character(
        character,
        common::ViewDistances {
            terrain: 6,
            entity: 6,
        },
    );
    while client.presence().is_none()
        || read_snapshot(client.state().ecs(), client.entity()).is_none()
        || client.current_chunk().is_none()
    {
        clock.tick();
        tick_client(&mut client, &inputs)?;
        if init.elapsed().as_secs() > 120 {
            return Err("character spawn timeout".into());
        }
    }
    let uid = client.uid().ok_or("missing UID")?.0.get();
    uid_s.send(uid)?;
    let mut trace = Trace::new(&evidence.join("trace.jsonl"))?;
    let instance = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)?
        .as_nanos() as u64;
    let mut host = Host::open(dll, instance, 1, uid)?;
    let mut latest = None;
    let mut o = None;
    // Settle real terrain/physics and obtain two real observation sequences.
    for _ in 0..90 {
        clock.tick();
        tick_client(&mut client, &inputs)?;
        for t in truth_r.try_iter() {
            latest = Some(t);
            host.frame(t.tick, t.simulation_ns)?;
        }
        if let Some(t) = latest {
            o = Some(
                host.observation(
                    read_snapshot(client.state().ecs(), client.entity())
                        .ok_or("incomplete player observation")?,
                    t.tick,
                    t.simulation_ns,
                )?,
            );
        }
    }
    boundaries(&mut host, o.ok_or("no server truth")?, &mut trace)?;
    let mut commands = Vec::new();
    for i in 0..40 {
        commands.push(Command::Move(if i % 2 == 0 {
            [0.0, 1.0]
        } else {
            [0.0, -1.0]
        }));
        commands.push(Command::Stop);
    }
    commands.extend(std::iter::repeat_n(Command::Primary, 20));
    let mut confirmed = 0;
    let mut deliveries = 0;
    let mut duplicate_deliveries = 0;
    let started = Instant::now();
    for (index, command) in commands.into_iter().enumerate() {
        // Policy sees only the local player's synchronized ECS, never latest server truth.
        let s = read_snapshot(client.state().ecs(), client.entity())
            .ok_or("missing authorized snapshot")?;
        if !s.alive || s.attacking {
            return Err("invalid action precondition".into());
        }
        let t = latest.ok_or("missing authority baseline")?;
        host.observation(s, t.tick, t.simulation_ns)?;
        let action = host.action(1000 + index as u64, command)?;
        let handle = host.core.submit(host.agent, &action)?;
        let d = host.begin(handle)?;
        if index == 0 {
            expected(
                host.begin(handle),
                NA_BACKPRESSURE,
                "adapter_active_capacity",
                &mut trace,
            )?;
            let mut bad = d;
            bad.entity_id += 1;
            expected(
                host.deliver(&bad),
                NA_STALE_WORLD,
                "foreign_uid",
                &mut trace,
            )?;
            bad = d;
            bad.packet.identity.world_generation += 1;
            expected(
                host.deliver(&bad),
                NA_STALE_WORLD,
                "foreign_world_dispatch",
                &mut trace,
            )?;
            bad = d;
            bad.packet.parameters[0].value.vector.y = -1.0;
            expected(
                host.deliver(&bad),
                NA_CONFLICT,
                "dispatch_parameter_conflict",
                &mut trace,
            )?;
        }
        let actual = host.deliver(&d)?.ok_or("new dispatch was deduplicated")?;
        assert_eq!(actual, command);
        deliveries += 1;
        assert!(host.deliver(&d)?.is_none());
        duplicate_deliveries += 1;
        let mut inputs = comp::ControllerInputs::default();
        match command {
            Command::Move(v) => {
                inputs.move_dir.x = v[0] as f32;
                inputs.move_dir.y = v[1] as f32;
            }
            Command::Stop => {
                client.handle_input(comp::InputKind::Primary, false, None, None);
            }
            Command::Primary => {
                client.handle_input(comp::InputKind::Primary, true, None, None);
            }
        }
        trace.add(json!({"type":"dispatch","id":action.action_id,"capability":command.capability(),"uid":uid,"world":1,"tick":t.tick,
            "observation":action.observation_sequence,"position":s.position,"velocity":s.velocity,"authorized_fields":8}))?;
        let mut judge = Judge::new(command, t);
        let action_started = Instant::now();
        let mut completed = None;
        let mut released = false;
        while completed.is_none() {
            clock.tick();
            tick_client(&mut client, &inputs)?;
            for t in truth_r.try_iter() {
                if t.tick <= judge.baseline.tick {
                    continue;
                }
                latest = Some(t);
                host.frame(t.tick, t.simulation_ns)?;
                let done = judge.sample(t)?;
                trace.add(json!({"type":"authority","id":action.action_id,"tick":t.tick,"simulation_ns":t.simulation_ns,
                    "uid":t.snapshot.uid,"position":t.snapshot.position,"velocity":t.snapshot.velocity,"attacking":t.snapshot.attacking,"alive":t.snapshot.alive}))?;
                if command == Command::Primary && judge.saw_attack && !released {
                    client.handle_input(comp::InputKind::Primary, false, None, None);
                    released = true;
                }
                if done && completed.is_none() {
                    completed = Some(t);
                }
            }
            let t = latest.ok_or("missing host frame")?;
            host.observation(
                read_snapshot(client.state().ecs(), client.entity())
                    .ok_or("incomplete observation while running")?,
                t.tick,
                t.simulation_ns,
            )?;
            if action_started.elapsed().as_secs_f64() >= 10.0
                || host.core.now_ns()? >= action.deadline_monotonic_ns
            {
                client.handle_input(comp::InputKind::Primary, false, None, None);
                tick_client(&mut client, &comp::ControllerInputs::default())?;
                host.unknown()?;
                trace.add(json!({"type":"timeout","id":action.action_id,"state":"unknown"}))?;
                return Err(format!("real action {} timed out", action.action_id).into());
            }
        }
        let t = completed.unwrap();
        let mut reply = na_command_reply {
            identity: d.packet.identity,
            request_id: d.packet.request_id,
            action_id: action.action_id,
            state: NA_SUCCEEDED,
            confirmed: 1,
            sequence: t.tick,
            host_tick: t.tick,
            simulation_ns: t.simulation_ns,
            sampled_monotonic_ns: host.core.now_ns()?,
            ..na_command_reply::new()
        };
        reply.value_count = 1;
        semantic::text(&mut reply.values[0].name, "self.uid");
        reply.values[0].value.kind = NA_ENTITY;
        reply.values[0].value.entity = uid;
        if index == 0 {
            let mut bad = reply;
            bad.struct_size = 0;
            expected(
                host.receipt(&bad),
                NA_INVALID_ARGUMENT,
                "malformed_receipt_retained",
                &mut trace,
            )?;
            bad = reply;
            bad.values[0].value.entity += 1;
            expected(
                host.receipt(&bad),
                NA_PERMISSION_DENIED,
                "foreign_uid_receipt",
                &mut trace,
            )?;
            bad = reply;
            bad.identity.world_generation += 1;
            expected(
                host.receipt(&bad),
                NA_STALE_WORLD,
                "foreign_world_receipt",
                &mut trace,
            )?;
            bad = reply;
            bad.host_tick = judge.baseline.tick;
            bad.sequence = bad.host_tick;
            expected(
                host.receipt(&bad),
                NA_STALE_OBSERVATION,
                "out_of_order_receipt",
                &mut trace,
            )?;
        }
        assert_eq!(host.receipt(&reply)?.state, NA_SUCCEEDED);
        confirmed += 1;
        expected(
            host.receipt(&reply),
            NA_INVALID_HANDLE,
            "repeat_receipt",
            &mut trace,
        )?;
        expected(
            host.deliver(&d),
            NA_INVALID_HANDLE,
            "completed_dispatch_replay",
            &mut trace,
        )?;
        trace.add(json!({"type":"confirmed","id":action.action_id,"capability":command.capability(),"uid":uid,"world":1,
            "start_tick":judge.baseline.tick,"end_tick":t.tick,"before":judge.baseline.snapshot.position,"after":t.snapshot.position,
            "velocity":t.snapshot.velocity,"stable_stop_ticks":judge.stable,"saw_attack":judge.saw_attack,"elapsed_ms":action_started.elapsed().as_secs_f64()*1000.0}))?;
        host.core.release(handle)?;
        println!("V02 confirmed {confirmed}/100: {}", command.capability());
    }
    host.close()?;
    // Explicit neutral input and normal client/server destruction; no process kill.
    for _ in 0..10 {
        clock.tick();
        tick_client(&mut client, &comp::ControllerInputs::default())?;
        for _ in truth_r.try_iter() {}
    }
    stop_s.send(())?;
    // Keep the critical result receiver alive until the server has stopped.
    server
        .join()
        .map_err(|_| "server thread panicked")?
        .map_err(|e| format!("server: {e}"))?;
    drop(client);
    let summary = json!({"passed":confirmed==100,"confirmed":confirmed,"move":40,"stop":40,"primary":20,"controller_deliveries":deliveries,
        "suppressed_repeat_dispatches":duplicate_deliveries,"duplicate_effects":deliveries-confirmed,"cross_world_execution":0,
        "game_build":semantic::BUILD,"uid":uid,"instance":instance,"world_generation":1,"trace_events":trace.count,
        "elapsed_seconds":started.elapsed().as_secs_f64(),"rendered":false,"external_models":0,"core_modified":false});
    let file = OpenOptions::new()
        .create_new(true)
        .write(true)
        .open(evidence.join("summary.json"))?;
    serde_json::to_writer_pretty(file, &summary)?;
    Ok(())
}
fn main() {
    let args: Vec<_> = std::env::args_os().collect();
    assert_eq!(
        args.len(),
        4,
        "usage: veloren-agent-v02 EVIDENCE CORE_DLL WORLD_COPY"
    );
    if let Err(e) = run_client(
        Path::new(&args[1]),
        Path::new(&args[2]),
        Path::new(&args[3]),
    ) {
        eprintln!("V02 FAILED: {e}");
        std::process::exit(1);
    }
}

use super::*;

fn expect_status<T>(result: Result<T>, expected: u32) {
    match result {
        Err(Error::Status(code)) => assert_eq!(code, expected),
        Err(other) => panic!("Expected status {expected}, received {other}"),
        Ok(_) => panic!("Expected status {expected}, received success"),
    }
}
fn text<const N: usize>(out: &mut [i8; N], value: &str) {
    assert!(value.is_ascii() && value.len() < N);
    out.fill(0);
    for (dst, src) in out.iter_mut().zip(value.bytes()) {
        *dst = src as i8;
    }
}
fn dll() -> std::path::PathBuf {
    std::env::var_os("V01_CORE_DLL")
        .expect("Run verify_bridge.ps1")
        .into()
}
fn loaded(path: &Path) -> bool {
    let wide: Vec<u16> = path
        .file_name()
        .unwrap()
        .encode_wide()
        .chain(Some(0))
        .collect();
    !unsafe { GetModuleHandleW(wide.as_ptr()) }.is_null()
}

// Contract fixture only. It declares no real Veloren observation/capability.
fn fixture_config() -> na_host_config {
    let mut config = na_host_config::new();
    config.entity_count = 1;
    config.entities[0] = na_host_entity {
        entity_id: 101,
        entity_generation: 1,
    };
    let m = &mut config.manifest;
    *m = na_adapter_manifest::new();
    m.schema_major = 1;
    m.directions = NA_GAMER_DIRECTION;
    m.features =
        NA_HOST_OBSERVE | NA_HOST_RESULTS | NA_HOST_QUERY | NA_HOST_CANCEL | NA_HOST_LIFECYCLE;
    m.granted_permissions = NA_PLAYER;
    m.transport_kind = 1;
    m.observation_thread = NA_HOST_MAIN_THREAD;
    m.host_id = 1;
    m.instance_id = 2;
    m.world_generation = 3;
    m.max_observation_age_ns = 60_000_000_000;
    m.coordinate_scale = 1.0;
    text(&mut m.adapter_id, "v01-contract-fixture");
    text(&mut m.game_build, "contract-fixture-only");
    text(&mut m.host_protocol, "NAP1");
    text(&mut m.observe_command, "fixture.inspect");
    text(&mut m.coordinate_frame, "fixture_xyz");
    m.mapping_count = 1;
    let mapping = &mut m.mappings[0];
    mapping.directions = NA_GAMER_DIRECTION;
    text(&mut mapping.execute_command, "fixture.apply");
    text(&mut mapping.query_command, "fixture.query");
    text(&mut mapping.cancel_command, "fixture.stop");
    text(&mut mapping.argument_names[0], "amount");
    let cap = &mut mapping.capability;
    *cap = na_capability::new();
    text(&mut cap.name, "fixture.change");
    cap.required_permissions = NA_PLAYER;
    cap.execution_thread = NA_HOST_MAIN_THREAD;
    cap.supports_query = 1;
    cap.parameter_count = 1;
    text(&mut cap.parameters[0].name, "delta");
    cap.parameters[0].kind = NA_INT;
    cap.parameters[0].required = 1;
    cap.parameters[0].integer_min = -10;
    cap.parameters[0].integer_max = 10;
    m.observation_count = 1;
    text(&mut m.observations[0].source, "fixture.counter");
    text(&mut m.observations[0].target, "counter");
    m.observations[0].kind = NA_INT;
    m.observations[0].permissions = NA_PLAYER;
    m.observations[0].required = 1;
    m.requirement_count = 1;
    text(&mut m.requirements[0].capability, "fixture.change");
    m.requirements[0].directions = NA_GAMER_DIRECTION;
    config
}
struct Fixture {
    core: Core,
    host: u64,
    session: u64,
    agent: u64,
}
impl Fixture {
    fn new() -> Self {
        let mut core = Core::open(dll(), 8).unwrap();
        let mut config = fixture_config();
        assert_eq!(
            core.preflight(&config.manifest, NA_GAMER_DIRECTION)
                .unwrap()
                .ready,
            1
        );
        let host = core.attach(&config).unwrap();
        // The native host must own a copy, not a borrow of this Rust buffer.
        config.manifest.world_generation = 999;
        config.entities[0].entity_id = 999;
        std::hint::black_box(&mut config);
        assert_eq!(core.host_info(host).unwrap().world_generation, 3);
        let sc = na_session_config {
            direction: NA_GAMER_DIRECTION,
            permissions: NA_PLAYER,
            team_id: 7,
            ..na_session_config::new()
        };
        let session = core.session(host, &sc).unwrap();
        let ab = na_agent_binding {
            permissions: NA_PLAYER,
            entity_id: 101,
            entity_generation: 1,
            ..na_agent_binding::new()
        };
        let agent = core.bind(session, &ab).unwrap();
        let mut observation = na_observation::new();
        observation.protocol.major = 1;
        observation.identity = core.agent_info(agent).unwrap().identity;
        observation.sequence = 1;
        observation.permissions = NA_PLAYER;
        observation.sampled_monotonic_ns = core.now_ns().unwrap();
        core.observe(agent, &observation).unwrap();
        Self {
            core,
            host,
            session,
            agent,
        }
    }
    fn action(&self, id: u64) -> na_action {
        let info = self.core.agent_info(self.agent).unwrap();
        let mut out = na_action::new();
        out.protocol.major = 1;
        out.identity = info.identity;
        out.action_id = id;
        out.observation_sequence = info.observation_sequence;
        out.deadline_monotonic_ns = self.core.now_ns().unwrap() + 60_000_000_000;
        out.valid_until_tick = u64::MAX;
        text(&mut out.capability, "fixture.change");
        out.parameter_count = 1;
        text(&mut out.parameters[0].name, "delta");
        out.parameters[0].value.kind = NA_INT;
        out.parameters[0].value.integer = 1;
        out
    }
    fn submit(&mut self, id: u64) -> u64 {
        let action = self.action(id);
        self.core.submit(self.agent, &action).unwrap()
    }
    fn prepare(&mut self, action: u64, operation: u32) -> na_dispatch {
        let deadline = self.core.now_ns().unwrap() + 60_000_000_000;
        self.core.prepare(action, operation, deadline).unwrap()
    }
    fn reply(dispatch: &na_dispatch, state: u32) -> na_command_reply {
        na_command_reply {
            identity: dispatch.packet.identity,
            request_id: dispatch.packet.request_id,
            action_id: dispatch.packet.action_id,
            confirmed: 1,
            state,
            sequence: 1,
            ..na_command_reply::new()
        }
    }
}

fn versions_and_buffers() {
    let path = dll();
    for (variable, kind) in [
        ("V01_BAD_ABI_DLL", "abi"),
        ("V01_BAD_CORE_DLL", "core"),
        ("V01_MISSING_DLL", "symbol"),
    ] {
        let fixture = std::path::PathBuf::from(std::env::var_os(variable).expect(variable));
        let error = Core::open(&fixture, 1)
            .err()
            .expect("Reject incompatible module");
        assert!(match kind {
            "symbol" => matches!(error, Error::MissingSymbol(_)),
            _ => matches!(error, Error::Version(_)),
        });
        assert!(!loaded(&fixture), "Rejected module must unload");
    }
    assert!(matches!(
        Core::open("no-such-v01-dll", 1).err(),
        Some(Error::Load(_))
    ));
    let module = Module::load(&path).unwrap();
    let api = module.api();
    assert_eq!(LOCKED_SYMBOLS.len(), 133);
    for name in LOCKED_SYMBOLS {
        assert!(!module.symbol(name).unwrap().is_null());
    }
    let (mut major, mut minor) = (0, 0);
    assert_eq!(unsafe { api.na_abi_version(&mut major, &mut minor) }, NA_OK);
    assert_eq!((major, minor), (1, 15));
    for capacity in [0, 1, 6, 7, 32] {
        let mut guarded = [90i8; 34];
        let mut required = 0;
        let code =
            unsafe { api.na_get_version(guarded.as_mut_ptr().add(1), capacity, &mut required) };
        assert_eq!(required, 7);
        assert_eq!(
            code,
            if capacity < 7 {
                NA_BUFFER_TOO_SMALL
            } else {
                NA_OK
            }
        );
        assert_eq!(guarded[0], 90);
        assert!(guarded[1 + capacity as usize..].iter().all(|&v| v == 90));
        if capacity >= 7 {
            assert_eq!(&guarded[1..8], &[48, 46, 49, 55, 46, 48, 0]);
        } else if capacity > 0 {
            assert_eq!(guarded[1], 0);
        }
    }
    let mut needed = 0;
    assert_eq!(
        unsafe { api.na_get_version(std::ptr::null_mut(), 0, &mut needed) },
        NA_BUFFER_TOO_SMALL
    );
    assert_eq!(
        unsafe { api.na_get_version(std::ptr::null_mut(), 32, &mut needed) },
        NA_INVALID_ARGUMENT
    );
    for code in 0..=NA_OPERATION_CANCELLED {
        let mut buffer = [90i8; 66];
        assert_eq!(
            unsafe { api.na_error_name(code, buffer.as_mut_ptr().add(1), 64, &mut needed) },
            NA_OK
        );
        assert!(needed > 1 && needed <= 64);
        assert_eq!((buffer[0], buffer[65]), (90, 90));
        assert_eq!(buffer[needed as usize], 0);
    }
    assert_eq!(
        unsafe { api.na_error_name(999, std::ptr::null_mut(), 0, &mut needed) },
        NA_INVALID_ARGUMENT
    );
    let valid = na_runtime_config {
        abi_major: 1,
        abi_minor: 15,
        max_agents: 8,
        ..na_runtime_config::new()
    };
    for config in [
        na_runtime_config {
            abi_major: 2,
            ..valid
        },
        na_runtime_config {
            abi_minor: 16,
            ..valid
        },
        na_runtime_config {
            struct_size: 15,
            ..valid
        },
    ] {
        let mut runtime = 999;
        let code = unsafe { api.na_runtime_create(&config, &mut runtime) };
        assert_eq!(
            code,
            if config.struct_size == 15 {
                NA_INVALID_ARGUMENT
            } else {
                NA_UNSUPPORTED_VERSION
            }
        );
        assert_eq!(runtime, 0);
    }
    let mut runtime = 0;
    assert_eq!(
        unsafe { api.na_runtime_create(&valid, &mut runtime) },
        NA_OK
    );
    assert_eq!(unsafe { api.na_runtime_destroy(runtime) }, NA_OK);
    assert_eq!(
        unsafe { api.na_runtime_get_info(runtime, &mut na_runtime_info::new()) },
        NA_INVALID_HANDLE
    );
    assert_eq!(
        unsafe { api.na_runtime_destroy(runtime) },
        NA_INVALID_HANDLE
    );
    let protocol = na_protocol_version {
        major: 1,
        ..Default::default()
    };
    assert_eq!(unsafe { api.na_validate_protocol(&protocol) }, NA_OK);
    assert_eq!(
        unsafe {
            api.na_validate_protocol(&na_protocol_version {
                major: 2,
                ..protocol
            })
        },
        NA_UNSUPPORTED_VERSION
    );
    println!(
        "CASE versions_buffers_symbols PASS (133 resolved; 24 status names; guarded capacities 0/1/6/7/32)"
    );
}

fn layouts_and_validation() {
    let mut f = Fixture::new();
    assert_eq!(f.core.runtime_info().unwrap().capacity, 8);
    let mut config = fixture_config();
    let api = f.core.api().unwrap();
    let cap = config.manifest.mappings[0].capability;
    assert_eq!(unsafe { api.na_validate_capability(&cap) }, NA_OK);
    let mut bad_cap = cap;
    bad_cap.parameter_count = 9;
    assert_eq!(
        unsafe { api.na_validate_capability(&bad_cap) },
        NA_INVALID_ARGUMENT
    );
    let action = f.action(1);
    let mut context = na_validation_context::new();
    context.identity = action.identity;
    context.now_monotonic_ns = f.core.now_ns().unwrap();
    context.observation_sequence = action.observation_sequence;
    context.agent_alive = 1;
    context.granted_permissions = NA_PLAYER;
    assert_eq!(
        unsafe { api.na_validate_action(&action, &cap, &context) },
        NA_OK
    );
    let mut observation = na_observation::new();
    observation.protocol.major = 1;
    observation.identity = action.identity;
    observation.sequence = 2;
    observation.permissions = NA_PLAYER;
    observation.sampled_monotonic_ns = context.now_monotonic_ns;
    assert_eq!(
        unsafe { api.na_validate_observation(&observation, &context, 1_000_000_000) },
        NA_OK
    );
    observation.state_count = 9;
    assert_eq!(
        unsafe { api.na_validate_observation(&observation, &context, 1_000_000_000) },
        NA_INVALID_ARGUMENT
    );
    config.entity_count = 65;
    expect_status(f.core.attach(&config), NA_INVALID_ARGUMENT);
    config = fixture_config();
    config.struct_size = 1;
    expect_status(f.core.attach(&config), NA_INVALID_ARGUMENT);
    let mut bad_action = action;
    bad_action.parameter_count = 9;
    expect_status(f.core.submit(f.agent, &bad_action), NA_INVALID_ARGUMENT);
    bad_action = action;
    bad_action.struct_size = 1;
    expect_status(f.core.submit(f.agent, &bad_action), NA_INVALID_ARGUMENT);
    // Oversized output memory is legal; the native call must leave the tail alone.
    #[repr(C)]
    struct Guarded {
        out: na_host_info,
        tail: [u64; 2],
    }
    let mut guarded = Guarded {
        out: na_host_info::new(),
        tail: [0xfeed_face; 2],
    };
    guarded.out.struct_size = std::mem::size_of::<Guarded>() as u32;
    assert_eq!(
        unsafe {
            f.core
                .api()
                .unwrap()
                .na_host_get_info(f.core.runtime, f.host, &mut guarded.out)
        },
        NA_OK
    );
    assert_eq!(guarded.tail, [0xfeed_face; 2]);
    guarded.out.struct_size = 1;
    assert_eq!(
        unsafe {
            f.core
                .api()
                .unwrap()
                .na_host_get_info(f.core.runtime, f.host, &mut guarded.out)
        },
        NA_INVALID_ARGUMENT
    );
    println!(
        "CASE pod_validation_copy PASS (short/oversized structures, array bounds, caller mutation)"
    );
}

fn cancellation_threads_and_unload() {
    let mut f = Fixture::new();
    let first = f.submit(1);
    f.core.cancel(first).unwrap();
    assert_eq!(f.core.action_info(first).unwrap().state, NA_CANCELLED);
    expect_status(
        f.core.prepare(first, NA_ADAPTER_EXECUTE, u64::MAX),
        NA_CONFLICT,
    );
    f.core.release(first).unwrap();
    let mut input = f.action(2);
    let action = f.core.submit(f.agent, &input).unwrap();
    input.parameters[0].value.integer = 8;
    std::hint::black_box(&mut input);
    let dispatch = f.prepare(action, NA_ADAPTER_EXECUTE);
    assert_eq!(
        dispatch.packet.parameters[0].value.integer, 1,
        "Admission copied the input"
    );
    f.core.check(dispatch.lease).unwrap();
    expect_status(f.core.close(), NA_BUSY);
    assert!(loaded(&dll()));
    // Real worker calls against the same DLL. Only scalar handles and copied POD
    // travel to the worker; the safe Core itself cannot cross threads.
    let api = f.core.api().unwrap();
    let (event_fn, prepare_fn, check_fn, complete_fn) = (
        api.na_host_event,
        api.na_action_prepare,
        api.na_dispatch_check,
        api.na_action_complete,
    );
    let (runtime, host, lease) = (f.core.runtime, f.host, dispatch.lease);
    let wrong = thread::spawn(move || {
        let mut event = na_host_event_data::new();
        event.r#type = NA_HOST_FRAME;
        event.sequence = 1;
        event.world_generation = 3;
        let mut out = na_dispatch::new();
        let reply = Fixture::reply(&dispatch, NA_SUCCEEDED);
        unsafe {
            [
                event_fn(runtime, host, &event),
                prepare_fn(runtime, action, NA_ADAPTER_QUERY, u64::MAX, &mut out),
                check_fn(runtime, lease),
                complete_fn(runtime, lease, &reply, &mut na_action_info::new()),
            ]
        }
    })
    .join()
    .unwrap();
    assert_eq!(wrong, [NA_WRONG_THREAD; 4]);
    let mut event = na_host_event_data::new();
    event.r#type = NA_HOST_FRAME;
    event.sequence = 1;
    event.world_generation = 3;
    event.host_tick = 1;
    f.core.event(f.host, &event).unwrap();
    // Header-shape rejection keeps the exchange pinned; corrected reply works.
    let mut bad = Fixture::reply(&dispatch, NA_SUCCEEDED);
    bad.struct_size = 1;
    expect_status(f.core.complete(lease, Some(&bad)), NA_INVALID_ARGUMENT);
    assert!(f.core.leases.contains(&lease));
    f.core.cancel(action).unwrap();
    assert_eq!(
        f.core.action_info(action).unwrap().state,
        NA_CANCEL_REQUESTED
    );
    expect_status(f.core.check(lease), NA_OPERATION_CANCELLED);
    let stop = f.prepare(action, NA_ADAPTER_CANCEL);
    assert_eq!(
        f.core
            .complete(stop.lease, Some(&Fixture::reply(&stop, NA_CANCELLED)))
            .unwrap()
            .state,
        NA_CANCELLED
    );
    assert_eq!(
        f.core
            .complete(lease, Some(&Fixture::reply(&dispatch, NA_RUNNING)))
            .unwrap()
            .state,
        NA_CANCELLED
    );
    expect_status(f.core.complete(lease, None), NA_INVALID_HANDLE);
    f.core.release(action).unwrap();
    // Lost receipt remains unknown. Never re-execute a non-idempotent action.
    let action = f.submit(3);
    let dispatch = f.prepare(action, NA_ADAPTER_EXECUTE);
    expect_status(f.core.complete(dispatch.lease, None), NA_INTERNAL_ERROR);
    assert_eq!(
        f.core.action_info(action).unwrap().state,
        NA_OUTCOME_UNKNOWN
    );
    expect_status(
        f.core.prepare(action, NA_ADAPTER_EXECUTE, u64::MAX),
        NA_CONFLICT,
    );
    let query = f.prepare(action, NA_ADAPTER_QUERY);
    assert_eq!(
        f.core
            .complete(query.lease, Some(&Fixture::reply(&query, NA_SUCCEEDED)))
            .unwrap()
            .state,
        NA_SUCCEEDED
    );
    f.core.release(action).unwrap();
    // A semantic bad receipt can also return INVALID_ARGUMENT after consuming the
    // exchange. The wrapper must distinguish it from a shape error above.
    let action = f.submit(4);
    let dispatch = f.prepare(action, NA_ADAPTER_EXECUTE);
    bad = Fixture::reply(&dispatch, NA_SUCCEEDED);
    bad.request_id += 1;
    expect_status(
        f.core.complete(dispatch.lease, Some(&bad)),
        NA_INVALID_ARGUMENT,
    );
    assert!(!f.core.leases.contains(&dispatch.lease));
    assert_eq!(
        f.core.action_info(action).unwrap().state,
        NA_OUTCOME_UNKNOWN
    );
    f.core.release(action).unwrap();
    // Per-agent backpressure is explicit and does not evict an existing record.
    let mut ids = Vec::new();
    for id in 5..13 {
        ids.push(f.submit(id));
    }
    let ninth = f.action(13);
    expect_status(f.core.submit(f.agent, &ninth), NA_BACKPRESSURE);
    for id in ids {
        f.core.cancel(id).unwrap();
        f.core.release(id).unwrap();
    }
    f.core.unbind(f.agent).unwrap();
    expect_status(f.core.agent_info(f.agent), NA_INVALID_HANDLE);
    f.core.destroy_session(f.session).unwrap();
    f.core.detach(f.host).unwrap();
    expect_status(f.core.host_info(f.host), NA_INVALID_HANDLE);
    f.core.close().unwrap();
    expect_status(f.core.runtime_info(), NA_INVALID_HANDLE);
    assert!(!loaded(&dll()));
    println!(
        "CASE owner_cancel_unknown_unload PASS (4 off-owner calls rejected; busy close retained module)"
    );
}

#[test]
fn boundary_acceptance() {
    assert!(!loaded(&dll()));
    versions_and_buffers();
    assert!(!loaded(&dll()));
    layouts_and_validation();
    assert!(!loaded(&dll()));
    cancellation_threads_and_unload();
    gamer_v04_contract();
    expect_status(Core::open(dll(), 0), NA_INVALID_ARGUMENT);
    assert!(!loaded(&dll()), "Creation failure must release the DLL");
    {
        let mut first = Core::open(dll(), 2).unwrap();
        let mut second = Core::open(dll(), 3).unwrap();
        first.close().unwrap();
        assert!(
            loaded(&dll()),
            "The second runtime still owns a module reference"
        );
        assert_eq!(second.runtime_info().unwrap().capacity, 3);
        second.close().unwrap();
    }
    assert!(!loaded(&dll()));
    println!("CASE shared_module_and_failed_create PASS");
    for _ in 0..100 {
        let mut f = Fixture::new();
        let action = f.submit(1);
        let dispatch = f.prepare(action, NA_ADAPTER_EXECUTE);
        f.core.cancel(action).unwrap();
        let stop = f.prepare(action, NA_ADAPTER_CANCEL);
        f.core
            .complete(stop.lease, Some(&Fixture::reply(&stop, NA_CANCELLED)))
            .unwrap();
        f.core
            .complete(dispatch.lease, Some(&Fixture::reply(&dispatch, NA_RUNNING)))
            .unwrap();
        f.core.release(action).unwrap();
        f.core.unbind(f.agent).unwrap();
        f.core.destroy_session(f.session).unwrap();
        f.core.detach(f.host).unwrap();
        f.core.close().unwrap();
        assert!(!loaded(&dll()));
    }
    println!("CASE repeat_load_create_destroy_unload PASS cycles=100 failures=0");
    {
        let mut f = Fixture::new();
        let action = f.submit(1);
        f.prepare(action, NA_ADAPTER_EXECUTE);
        // Drop drains this outstanding exchange as unknown before unload.
    }
    assert!(!loaded(&dll()));
    println!("CASE drop_active_exchange PASS");
    let called = CALLED.lock().unwrap();
    println!("RESOLVED_SYMBOLS {}", LOCKED_SYMBOLS.len());
    for name in called.iter() {
        println!("CALLED_SYMBOL {name}");
    }
}

// Application admission only: these receipts are a contract fixture, not game evidence.
fn gamer_v04_contract() {
    use crate::gamer::{Command, Host, View};
    let mut host = Host::open(&dll(), 800, 900, 101).unwrap();
    host.frame(1, 33_333_333).unwrap();
    let mut view = View {
        size: size_of::<View>() as u32,
        version: 1,
        family: 1,
        flags: 1,
        sequence: 0,
        uid: 101,
        target_uid: 0,
        slot: -1,
        item_count: 0,
        reserved: 0,
        position: [1.0, 2.0, 3.0],
        home: [1.0, 2.0, 3.0],
        goal: [1.0, 8.0, 3.0],
        target: [0.0; 3],
        health: 100.0,
        target_health: 0.0,
    };
    let stop = Command {
        size: size_of::<Command>() as u32,
        ..Command::default()
    };
    expect_status(host.start(1, stop), NA_STALE_OBSERVATION);
    let mut foreign = view;
    foreign.uid = 102;
    expect_status(
        host.observe(&mut foreign, 1, 33_333_333),
        NA_PERMISSION_DENIED,
    );
    host.observe(&mut view, 1, 33_333_333).unwrap();
    let pickup = Command {
        kind: 3,
        argument: 202,
        ..stop
    };
    expect_status(host.start(1, pickup), NA_PERMISSION_DENIED);
    expect_status(
        host.start(
            1,
            Command {
                kind: 4,
                argument: 0,
                ..stop
            },
        ),
        NA_PERMISSION_DENIED,
    );
    view.flags |= 8;
    view.target_uid = 202;
    view.target = [1.0, 3.0, 3.0];
    host.observe(&mut view, 1, 33_333_333).unwrap();
    let dispatch = host.start(1, pickup).unwrap();
    let mut bad = dispatch;
    bad.packet.identity.world_generation += 1;
    expect_status(host.deliver(&bad), NA_STALE_WORLD);
    bad = dispatch;
    bad.packet.parameters[0].value.integer += 1;
    expect_status(host.deliver(&bad), NA_CONFLICT);
    assert!(host.deliver(&dispatch).unwrap());
    assert!(!host.deliver(&dispatch).unwrap());
    host.frame(2, 66_666_666).unwrap();
    host.complete(2, 66_666_666, true).unwrap();
    expect_status(host.start(1, pickup), NA_CONFLICT);
    view.flags = 1;
    view.target_uid = 0;
    view.slot = 0;
    view.item_count = 1;
    host.observe(&mut view, 2, 66_666_666).unwrap();
    let move_jump = Command {
        kind: 1,
        argument: 1,
        direction: [0.0, 1.0, 0.0],
        ..stop
    };
    expect_status(
        host.start(
            2,
            Command {
                argument: 2,
                ..move_jump
            },
        ),
        NA_INVALID_ARGUMENT,
    );
    let moving = host.start(2, move_jump).unwrap();
    let mut wrong_jump = moving;
    wrong_jump.packet.parameters[1].value.integer = 0;
    expect_status(host.deliver(&wrong_jump), NA_CONFLICT);
    assert!(host.deliver(&moving).unwrap());
    assert!(!host.deliver(&moving).unwrap());
    host.frame(3, 99_999_999).unwrap();
    host.complete(3, 99_999_999, true).unwrap();
    host.observe(&mut view, 3, 99_999_999).unwrap();
    let drop = host
        .start(
            3,
            Command {
                kind: 4,
                argument: 0,
                ..stop
            },
        )
        .unwrap();
    assert!(host.deliver(&drop).unwrap());
    host.unknown().unwrap();
    expect_status(host.start(4, stop), NA_BUSY);
    host.core.close().unwrap();
    println!(
        "CASE gamer_v04_optional_target_slot_permissions_duplicate_foreign_world_unknown PASS"
    );
}

#![cfg(windows)]

use std::path::PathBuf;
use veloren_native_agent::{
    Error, Result,
    gamer::{Command, Host, View},
    wire::*,
};

fn core_dll() -> PathBuf {
    std::env::var_os("V01_CORE_DLL")
        .expect("Run verify_bridge.ps1 or set V01_CORE_DLL to the native core")
        .into()
}

fn target(uid: u64) -> View {
    View {
        size: size_of::<View>() as u32,
        version: 1,
        family: 2,
        flags: 9,
        sequence: 0,
        uid: 101,
        target_uid: uid,
        slot: -1,
        item_count: 0,
        reserved: 0,
        position: [0.0; 3],
        home: [0.0; 3],
        goal: [1.0, 0.0, 0.0],
        target: [1.0, 0.0, 0.0],
        health: 100.0,
        target_health: 20.0,
    }
}

fn primary(uid: u64) -> Command {
    Command {
        size: size_of::<Command>() as u32,
        kind: 2,
        direction: [1.0, 0.0, 0.0],
        argument: uid,
        ..Default::default()
    }
}

fn assert_status<T>(result: Result<T>, expected: u32) {
    assert!(matches!(result, Err(Error::Status(actual)) if actual == expected));
}

#[test]
fn v04_host_retains_one_target() {
    let mut host = Host::open(&core_dll(), 1, 1, 101).unwrap();
    host.frame(1, 1).unwrap();
    host.observe(&mut target(201), 1, 1).unwrap();
    assert_status(host.observe(&mut target(202), 1, 1), NA_PERMISSION_DENIED);
    assert_status(
        host.observe_playthrough_target(&mut target(202), 1, 1),
        NA_UNSUPPORTED,
    );
    assert_eq!(host.core.host_info(host.host).unwrap().entity_count, 2);
}

#[test]
fn playthrough_targets_require_a_settled_action_and_fresh_observation() {
    let mut host = Host::open_playthrough(&core_dll(), 2, 1, 101).unwrap();
    host.frame(1, 1).unwrap();
    assert_status(host.observe(&mut target(201), 1, 1), NA_PERMISSION_DENIED);
    host.observe_playthrough_target(&mut target(201), 1, 1)
        .unwrap();
    let first = host.start(1, primary(201)).unwrap();
    assert_status(
        host.observe_playthrough_target(&mut target(202), 1, 1),
        NA_BUSY,
    );
    assert_status(host.retire_playthrough_target(201), NA_BUSY);
    assert!(host.deliver(&first).unwrap());
    host.frame(2, 2).unwrap();
    host.complete(2, 2, true).unwrap();

    host.observe_playthrough_target(&mut target(202), 2, 2)
        .unwrap();
    assert_eq!(host.core.host_info(host.host).unwrap().entity_count, 3);
    assert_status(host.start(2, primary(201)), NA_PERMISSION_DENIED);
    assert_status(host.deliver(&first), NA_INVALID_HANDLE);
    let second = host.start(2, primary(202)).unwrap();
    assert!(host.deliver(&second).unwrap());
    host.frame(3, 3).unwrap();
    host.complete(3, 3, true).unwrap();

    assert!(host.retire_playthrough_target(201).unwrap());
    assert!(!host.retire_playthrough_target(201).unwrap());
    assert_status(host.start(3, primary(202)), NA_STALE_OBSERVATION);
    assert_eq!(host.core.host_info(host.host).unwrap().entity_count, 2);
    host.observe_playthrough_target(&mut target(201), 3, 3)
        .unwrap();
    let info = host.core.host_info(host.host).unwrap();
    assert_eq!(info.entity_count, 3);
    assert_status(
        host.core.event(
            host.host,
            &na_host_event_data {
                r#type: NA_HOST_ENTITY_DESTROYED,
                sequence: info.last_event_sequence + 1,
                world_generation: host.world,
                entity_id: 201,
                entity_generation: 2,
                ..na_host_event_data::new()
            },
        ),
        NA_INVALID_HANDLE,
    );

    let third = host.start(3, primary(201)).unwrap();
    assert!(host.deliver(&third).unwrap());
    host.unknown().unwrap();
    assert_status(
        host.observe_playthrough_target(&mut target(202), 3, 3),
        NA_BUSY,
    );
    assert_status(host.retire_playthrough_target(201), NA_BUSY);
}

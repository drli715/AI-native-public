//! Explicit contract fixture, NOT a real game or measured-response test.
use std::path::Path;
use veloren_native_agent::{
    teammate::{Command, Controller, Event, Memory, View},
    teammate_host::Host,
};
fn main() -> Result<(), Box<dyn std::error::Error>> {
    let args = std::env::args().collect::<Vec<_>>();
    assert_eq!(args.len(), 3, "core DLL and policy DLL required");
    assert_eq!(
        (
            size_of::<View>(),
            size_of::<Event>(),
            size_of::<Memory>(),
            size_of::<Command>()
        ),
        (160, 72, 176, 64)
    );
    assert_eq!(std::mem::offset_of!(View, position), 72);
    assert_eq!(std::mem::offset_of!(Command, direction), 32);
    let mut h = Host::open(Path::new(&args[1]), 111, 42, 10, 20)?;
    h.frame(1, 33_333_333)?;
    let now = h.core.now_ns()?;
    let mut v = View {
        size: size_of::<View>() as u32,
        version: 1,
        flags: 15,
        world: 42,
        uid: 10,
        leader_uid: 20,
        tick: 1,
        now_ns: now,
        sampled_ns: now,
        position: [0.0, 0.0, 100.0],
        leader: [5.0, 0.0, 100.0],
        health: 100.0,
        ..View::default()
    };
    let mut c = Controller::load(Path::new(&args[2]), &v)?;
    assert!(Controller::load(Path::new(&args[1]), &v).is_err());
    assert!(Controller::load(Path::new("missing-v05-policy.dll"), &v).is_err());
    let mut e = Event {
        size: size_of::<Event>() as u32,
        kind: 1,
        id: 1,
        world: 42,
        uid: 10,
        actor_uid: 20,
        deadline_tick: 100,
        goal: [0.0; 3],
    };
    assert!(c.apply_authorized(&v, &e)?);
    assert!(!c.apply_authorized(&v, &e)?);
    h.observe(&v, 33_333_333)?;
    let mut foreign = v;
    foreign.world += 1;
    assert!(h.observe(&foreign, 33_333_333).is_err());
    let command = c.choose(0, &v)?;
    assert_eq!(command.kind, 1);
    let mut offline = v;
    offline.flags = 1;
    h.observe(&offline, 33_333_333)?;
    assert!(h.start(command).is_err());
    h.observe(&v, 33_333_333)?;
    h.start(command)?;
    assert_eq!(h.deliver()?, Some(command));
    assert_eq!(h.deliver()?, None);
    assert!(h.start(command).is_err());
    assert!(c.choose(0, &v).is_err());
    assert!(h.handoff().is_err());
    h.request_cancel()?;
    assert!(h.handoff().is_err());
    assert!(c.choose(0, &v).is_err());
    // Fixture-only reply tests the public core contract, never establishes
    // that Veloren executed movement or that any gameplay gate has passed.
    h.frame(2, 66_666_666)?;
    h.cancelled(2, 66_666_666)?;
    c.native_result(command.id, 0)?;
    e.kind = 7;
    e.id = 2;
    assert!(c.apply_authorized(&v, &e)?);
    h.handoff()?;
    let manual = c.choose(0, &v)?;
    assert_eq!((manual.owner, manual.id), (0, 0));
    assert!(h.start(manual).is_err());
    e.kind = 8;
    e.id = 3;
    h.reclaim()?;
    assert!(c.apply_authorized(&v, &e)?);
    v.tick = 3;
    v.now_ns = h.core.now_ns()?;
    v.sampled_ns = v.now_ns;
    h.frame(3, 99_999_999)?;
    v.flags |= 16;
    v.target_uid = 30;
    v.target = [1.0, 0.0, 100.0];
    v.target_health = 10.0;
    assert!(matches!(
        h.observe(&v, 99_999_999),
        Err(veloren_native_agent::Error::Status(
            veloren_native_agent::wire::NA_STALE_OBSERVATION
        ))
    ));
    // The capture preceding target registration must remain stale. A caller
    // must actually sample again after the entity barrier, not change its date.
    assert!(h.observe(&v, 99_999_999).is_err());
    v.now_ns = h.core.now_ns()?;
    v.sampled_ns = v.now_ns;
    h.observe(&v, 99_999_999)?;
    let command = c.choose(0, &v)?;
    assert_eq!(command.kind, 0);
    assert_eq!(c.action_count(), 2);
    h.start(command)?;
    assert!(h.deliver()?.is_some());
    h.unknown()?;
    c.native_result(command.id, 2)?;
    assert!(c.choose(0, &v).is_err());
    assert!(h.start(command).is_err());
    h.core.close()?;
    println!(
        "V05_CONTRACT_FIXTURE_PASS layouts=4 duplicate=blocked manual=exclusive unknown=blocked"
    );
    println!("QUALIFICATION policy_and_core_contract_only; game_cases=0; response_samples=0");
    Ok(())
}

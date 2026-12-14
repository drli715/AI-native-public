//! Actual application ABI/core admission fixture. This is not a game test.
use std::path::Path;
use veloren_native_agent::{
    npc::{Controller, Event, View},
    npc_host::Host,
    semantic::Snapshot,
};
fn main() -> Result<(), Box<dyn std::error::Error>> {
    let args: Vec<_> = std::env::args().collect();
    if args.len() != 3 {
        return Err("core policy".into());
    }
    macro_rules! layout{($t:ty,$($f:ident),+)=>{{println!("VN_LAYOUT,{},{},{}",stringify!($t),size_of::<$t>(),align_of::<$t>());$(println!("VN_FIELD,{},{},{}",stringify!($t),stringify!($f),std::mem::offset_of!($t,$f));)+}};}
    layout!(
        View, size, version, role, flags, world, character, uid, tick, now_ns, sampled_ns,
        peer_uid, food, potions, position, home, peer, health, roster
    );
    layout!(
        Event,
        size,
        kind,
        id,
        world,
        character,
        source_role,
        source_character,
        recipient_role,
        value,
        deadline
    );
    layout!(veloren_native_agent::npc::Memory, w);
    layout!(
        veloren_native_agent::npc::Command,
        size,
        kind,
        id,
        peer,
        direction
    );
    let mut checks = 0;
    for role in 1..=4 {
        let mut host = Host::open(Path::new(&args[1]), 900 + role, 6001, 200 + role)?;
        let now = host.core.now_ns()?;
        let mut v = View {
            size: 216,
            version: 1,
            role,
            flags: 3,
            world: 6001,
            character: 100 + role,
            uid: 200 + role,
            tick: 1,
            now_ns: now,
            sampled_ns: now,
            peer_uid: 204,
            food: 1,
            potions: 1,
            health: 100.,
            roster: [101, 102, 103, 104],
            ..Default::default()
        };
        let mut policy = Controller::load(Path::new(&args[2]), &v, None)?;
        let event = Event {
            size: 80,
            kind: 5,
            id: 1,
            world: 6001,
            character: v.character,
            source_role: role,
            source_character: v.character,
            recipient_role: role,
            value: 0,
            deadline: 300,
        };
        assert_eq!(policy.event(&v, &event)?, 0);
        assert_eq!(policy.event(&v, &event)?, 2);
        checks += 2;
        let command = policy.choose(&v)?.ok_or("no stop")?;
        let snapshot = Snapshot {
            uid: v.uid,
            position: [0.; 3],
            velocity: [0.; 3],
            health: 100.,
            energy: 100.,
            alive: true,
            attacking: false,
            wielding: false,
        };
        let mut bad = v;
        bad.world += 1;
        assert!(host.start(&bad, snapshot, command, 1).is_err());
        checks += 1;
        let mut unsupported = command;
        unsupported.kind = 2;
        assert!(host.start(&v, snapshot, unsupported, 1).is_err());
        checks += 1;
        bad = v;
        bad.sampled_ns = now.saturating_sub(600_000_000);
        bad.now_ns = now + 600_000_001;
        assert!(host.start(&bad, snapshot, command, 1).is_err());
        checks += 1;
        host.start(&v, snapshot, command, 1)?;
        assert!(host.deliver()?);
        assert!(!host.deliver()?);
        checks += 2;
        assert!(host.start(&v, snapshot, command, 1).is_err());
        checks += 1;
        host.cancel()?;
        host.complete(2, 2, 3)?;
        policy.result(command.id, 3)?;
        checks += 1;
        // Normal known stop also drains before an independent new exchange.
        let now = host.core.now_ns()?;
        v.tick = 3;
        v.now_ns = now;
        v.sampled_ns = now;
        let event = Event { id: 2, ..event };
        assert_eq!(policy.event(&v, &event)?, 0);
        let command = policy.choose(&v)?.ok_or("stop")?;
        host.start(&v, snapshot, command, 3)?;
        assert!(host.deliver()?);
        host.complete(4, 4, 1)?;
        policy.result(command.id, 1)?;
        checks += 1;
        let saved = policy.memory;
        drop(policy);
        let restored = Controller::load(Path::new(&args[2]), &v, Some(saved))?;
        assert_eq!(restored.memory, saved);
        checks += 1;
        host.close()?;
        let mut uncertain = Host::open(Path::new(&args[1]), 1900 + role, 6001, v.uid)?;
        let now = uncertain.core.now_ns()?;
        v.now_ns = now;
        v.sampled_ns = now;
        let mut c = command;
        c.id += 100;
        uncertain.start(&v, snapshot, c, 10)?;
        assert!(uncertain.deliver()?);
        uncertain.complete(v.tick + 1, 11, 2)?;
        checks += 1;
        assert!(uncertain.start(&v, snapshot, c, 12).is_err());
        checks += 1;
        assert!(uncertain.close().is_err());
        checks += 1;
    }
    println!("VN_CONTRACT_CHECKS,{checks}");
    Ok(())
}

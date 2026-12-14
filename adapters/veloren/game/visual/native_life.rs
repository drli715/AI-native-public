//! Authorized life-only subscriptions, separate from evaluator/judge records.
//! The host grants a target only AFTER ordinary player observation admission.
//! Only subscribed deaths are retained; no position, damage actor or task result.
use std::{collections::BTreeMap, sync::Mutex};

#[derive(Clone, Copy, Debug)]
pub struct Receipt {
    pub health: f64,
    pub sequence: u64,
    pub grounded_captured_ns: u64,
}
struct Subscription {
    actor: u64,
    grounded_captured_ns: u64,
    death: Option<Receipt>,
}
struct State {
    world: u64,
    sequence: u64,
    targets: BTreeMap<u64, Subscription>,
}
static STATE: Mutex<State> = Mutex::new(State {
    world: 0, sequence: 0, targets: BTreeMap::new(),
});

pub fn begin(world: u64) {
    assert_ne!(world, 0);
    *STATE.lock().unwrap() = State { world, sequence: 0, targets: BTreeMap::new() };
}
pub fn grant(world: u64, actor: u64, target: u64, captured: u64) -> bool {
    let mut state=STATE.lock().unwrap();
    if state.world!=world || actor==0 || target==0 { return false; }
    if let Some(previous)=state.targets.get(&target) { return previous.actor==actor; }
    if state.targets.len()>=8 { return false; }
    state.targets.insert(target,Subscription { actor, grounded_captured_ns:captured, death:None });
    true
}
// Called only at the native Health.is_dead transition, never from evaluator data.
pub(crate) fn record_dead(target: u64, health: f64) {
    let mut state=STATE.lock().unwrap();
    if !health.is_finite() || health<0.0 || !state.targets.contains_key(&target) { return; }
    if state.targets[&target].death.is_some() { return; }
    state.sequence+=1;
    let sequence=state.sequence;
    let subscription=state.targets.get_mut(&target).unwrap();
    subscription.death=Some(Receipt { health, sequence,
        grounded_captured_ns:subscription.grounded_captured_ns });
}
pub fn read(world: u64, actor: u64, target: u64) -> Option<Receipt> {
    let state=STATE.lock().unwrap();
    if state.world!=world { return None; }
    let subscription=state.targets.get(&target)?;
    if subscription.actor!=actor { return None; }
    subscription.death
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn unknown_foreign_and_reset_fail_closed() {
        begin(700);
        record_dead(9,0.0); // An unobserved earlier death cannot be retrieved later.
        assert!(grant(700,1,9,123));
        assert!(read(700,1,9).is_none());
        assert!(!grant(701,1,9,123));
        assert!(!grant(700,2,9,123));
        record_dead(9,0.0);
        let receipt=read(700,1,9).unwrap();
        assert_eq!(receipt.grounded_captured_ns,123);
        assert!(read(701,1,9).is_none());
        assert!(read(700,2,9).is_none());
        record_dead(9,1.0);
        assert_eq!(read(700,1,9).unwrap().sequence,receipt.sequence);
        begin(701);
        assert!(read(701,1,9).is_none());
        for target in 1..=8 { assert!(grant(701,1,target,124)); }
        assert!(!grant(701,1,10,124));
    }
}

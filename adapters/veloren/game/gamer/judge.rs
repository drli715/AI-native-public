//! Overlay-only read-only observer of native health and death handlers.
//! No mutation of events or ECS; never imported by the policy DLL.
use std::sync::Mutex;
#[derive(Clone, Debug)]
pub struct Event {
    pub kind: &'static str,
    pub uid: u64,
    pub by: u64,
    pub amount: f32,
    pub health: f32,
    pub position: [f32; 3],
}
static EVENTS: Mutex<Vec<Event>> = Mutex::new(Vec::new());
pub fn record(kind: &'static str, uid: u64, by: u64, amount: f32, health: f32, position: [f32; 3]) {
    let mut events = EVENTS.lock().expect("native judge lock");
    assert!(
        events.len() < 512,
        "native judge overflow; cannot discard evidence"
    );
    events.push(Event {
        kind,
        uid,
        by,
        amount,
        health,
        position,
    });
}
pub fn drain() -> Vec<Event> {
    std::mem::take(&mut *EVENTS.lock().expect("native judge lock"))
}

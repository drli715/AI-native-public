use std::time::Duration;

pub(super) const BATCH_INTERVAL: Duration = Duration::from_secs(2);
pub(super) const DEADLINE: Duration = Duration::from_secs(60);
const QUIET: Duration = Duration::from_secs(6);
// Two move/stop pairs cover both directions of the locked workload. Observe
// the live world for this interval before qualifying an uninterrupted quiet span.
const OBSERVE: Duration = BATCH_INTERVAL.saturating_mul(4);

#[derive(Default)]
pub(super) struct ReleaseGate {
    quiet_since: Option<(Duration, u64)>,
    last_combat_tick: u64,
}

impl ReleaseGate {
    pub(super) fn ready(
        &mut self,
        elapsed: Duration,
        clear: bool,
        tick: u64,
        sim_ns: u64,
        last_combat_tick: u64,
    ) -> bool {
        let new_combat = last_combat_tick != self.last_combat_tick;
        self.last_combat_tick = last_combat_tick;
        if !clear
            || tick == 0
            || last_combat_tick == tick
            || new_combat
            || elapsed < OBSERVE
            || elapsed >= DEADLINE
        {
            self.quiet_since = None;
            return false;
        }
        let (wall_start, sim_start) = *self.quiet_since.get_or_insert((elapsed, sim_ns));
        elapsed.saturating_sub(wall_start) >= QUIET
            && Duration::from_nanos(sim_ns.saturating_sub(sim_start)) >= QUIET
    }
}

pub(super) fn confirm_handoff(
    observed_tick: u64,
    last_combat_tick: u64,
    roster_ready: bool,
) -> bool {
    roster_ready && last_combat_tick < observed_tick
}

#[cfg(test)]
mod tests {
    use super::*;

    fn sample(gate: &mut ReleaseGate, ms: u64, tick: u64, last: u64, clear: bool) -> bool {
        gate.ready(Duration::from_millis(ms), clear, tick, ms * 1_000_000, last)
    }

    #[test]
    fn formal_003_first_hit_stays_in_guarded_setup() {
        let mut gate = ReleaseGate::default();
        // From admission start: released at 6.0323821 s; authority tick 923
        // was another 4.3999763 s later. No AI-target trace exists for r2.
        for (ms, tick) in [(0, 610), (6032, 791), (8000, 850), (10431, 922)] {
            assert!(!sample(&mut gate, ms, tick, 0, true));
        }
        assert!(!sample(&mut gate, 10432, 923, 923, false));
        assert!(!sample(&mut gate, 10500, 925, 923, true));
        assert!(!sample(&mut gate, 16499, 1105, 923, true));
        assert!(sample(&mut gate, 16500, 1106, 923, true));
    }

    #[test]
    fn targeting_between_samples_and_non_neutral_roster_restart_quiet() {
        let mut gate = ReleaseGate::default();
        for (s, tick, last, clear) in [
            (8, 100, 0, true),
            (14, 280, 275, true),
            (15, 310, 310, true),
            (16, 340, 310, true),
            (22, 520, 310, false),
            (23, 550, 310, true),
            (28, 700, 310, true),
        ] {
            assert!(!sample(&mut gate, s * 1000, tick, last, clear));
        }
        assert!(sample(&mut gate, 29000, 730, 310, true));
    }

    #[test]
    fn clear_world_releases_and_deadline_cannot_release() {
        let mut gate = ReleaseGate::default();
        assert!(!sample(&mut gate, 8000, 200, 0, true));
        assert!(!gate.ready(Duration::from_secs(14), true, 200, 8_000_000_000, 0));
        assert!(sample(&mut gate, 14000, 380, 0, true));
        assert!(!sample(&mut gate, 60000, 1800, 0, true));
    }

    #[test]
    fn handoff_rejects_intervening_combat_or_unready_roster() {
        assert!(confirm_handoff(800, 780, true));
        assert!(!confirm_handoff(800, 800, true));
        assert!(!confirm_handoff(800, 801, true));
        assert!(!confirm_handoff(800, 780, false));
    }
}

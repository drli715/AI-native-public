/// Follow an observed path in order. The host supplies distance and hazard observations.
/// Use a different route key when the goal, world or recorded path changes.
pub struct RecordedRoute<Key> {
    key: Option<Key>,
    leg: Option<Leg>,
    first_candidate: usize,
    retry_at: u64,
}

struct Leg {
    index: usize,
    best: f32,
    last_progress: u64,
}

pub struct RouteLimits {
    pub join_distance: f32,
    pub arrival_distance: f32,
    pub abandon_distance: f32,
    pub minimum_progress: f32,
    pub stall_ticks: u64,
    pub retry_ticks: u64,
}

impl<Key> Default for RecordedRoute<Key> {
    fn default() -> Self {
        Self {
            key: None,
            leg: None,
            first_candidate: 0,
            retry_at: 0,
        }
    }
}

impl<Key: PartialEq> RecordedRoute<Key> {
    /// Returns the waypoint index and whether this tick began a new leg.
    pub fn step<Point>(
        &mut self,
        key: Key,
        tick: u64,
        path: &[Point],
        limits: &RouteLimits,
        distance: impl Fn(&Point) -> f32,
        safe: impl Fn(&Point) -> bool,
    ) -> Option<(usize, bool)> {
        if self.key.as_ref() != Some(&key) {
            *self = Self {
                key: Some(key),
                ..Self::default()
            };
        }
        let joining = self.leg.is_none();
        if joining && tick >= self.retry_at {
            self.leg = path
                .iter()
                .enumerate()
                .skip(self.first_candidate)
                .map(|(index, point)| (index, distance(point)))
                .filter(|(index, d)| *d <= limits.join_distance && safe(&path[*index]))
                .min_by(|left, right| left.1.total_cmp(&right.1))
                .map(|(index, best)| Leg {
                    index,
                    best,
                    last_progress: tick,
                });
        }
        let mut leg = self.leg.take()?;
        let before = leg.index;
        while let Some(point) = path.get(leg.index) {
            let remaining = distance(point);
            if remaining <= limits.arrival_distance {
                leg.index += 1;
                leg.best = f32::INFINITY;
                leg.last_progress = tick;
                continue;
            }
            if leg.best - remaining >= limits.minimum_progress {
                leg.best = remaining;
                leg.last_progress = tick;
            }
            if !remaining.is_finite()
                || remaining > limits.abandon_distance
                || tick.saturating_sub(leg.last_progress) >= limits.stall_ticks
                || !safe(point)
            {
                self.first_candidate = leg.index + 1;
                self.retry_at = tick.saturating_add(limits.retry_ticks);
                return None;
            }
            let index = leg.index;
            self.leg = Some(leg);
            return Some((index, joining || before != index));
        }
        self.first_candidate = path.len();
        None
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_new_route_key_discards_the_old_legs_and_retry_deadline() {
        let limits = RouteLimits {
            join_distance: 10.0,
            arrival_distance: 0.5,
            abandon_distance: 20.0,
            minimum_progress: 1.0,
            stall_ticks: 10,
            retry_ticks: 50,
        };
        let mut route = RecordedRoute::default();
        let path = [0.0_f32, 4.0, 8.0];
        assert_eq!(
            route.step(1, 0, &path, &limits, |p| p.abs(), |_| true),
            Some((1, true))
        );
        assert_eq!(
            route.step(1, 10, &path, &limits, |p| p.abs(), |_| true),
            None
        );
        assert_eq!(
            route.step(1, 11, &path, &limits, |p| p.abs(), |_| true),
            None
        );
        assert_eq!(
            route.step(2, 11, &path, &limits, |p| p.abs(), |p| *p != 0.0),
            Some((1, true))
        );
    }
}

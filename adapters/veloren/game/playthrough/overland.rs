use common::{
    astar::{Astar, PathResult},
    map::MarkerKind,
    terrain::CoordinateConversions,
};
use std::collections::{HashMap, HashSet, VecDeque, hash_map::RandomState};
use vek::Vec2;
use veloren_client::{Client, WorldData};
use crate::recorded_route::{RecordedRoute, RouteLimits};

const DIRECTIONS: [(i32, i32); 8] = [
    (1, 0),
    (0, 1),
    (-1, 0),
    (0, -1),
    (1, 1),
    (-1, 1),
    (1, -1),
    (-1, -1),
];
const SEARCH_LIMIT: usize = 60_000;
const HAZARD_RADIUS: f32 = 160.0;
const LOW_TERRAIN_HAZARD_RADIUS: f32 = 380.0;
const ROUTE_MEMORY_TICKS: u64 = 36_000;
const TERRAIN_REJECTION_TICKS: u64 = 90_000;

pub(super) fn settlement_checkpoint(
    client: &Client,
    start: Vec2<f32>,
    destination: Vec2<f32>,
) -> Option<Vec2<f32>> {
    let route = destination - start;
    let distance = route.magnitude();
    let heading = route.try_normalized()?;
    let maximum_detour = (distance * 0.45).min(3_600.0);
    client
        .sites()
        .values()
        .filter_map(|site| {
            let position = site.marker.wpos;
            let advance = (position - start).dot(heading);
            let added = position.distance(start) + position.distance(destination) - distance;
            if site.marker.kind != MarkerKind::Town
                || !(750.0..=distance - 500.0).contains(&advance)
                || added > maximum_detour
            {
                return None;
            }
            let score = added + 0.1 * (advance - 0.4 * distance).abs();
            Some((position, score))
        })
        .min_by(|(_, left), (_, right)| left.total_cmp(right))
        .map(|(position, _)| position)
}

pub(super) fn observed_rejoin(
    start: Vec2<f32>,
    goal: Vec2<f32>,
    observed: &[Vec2<i32>],
    hazards: &[Vec2<f32>],
) -> Option<(usize, Vec2<f32>)> {
    let remaining = start.distance(goal);
    observed
        .iter()
        .enumerate()
        .filter_map(|(index, cell)| {
            let point = cell.cpos_to_wpos_center().as_::<f32>();
            let approach = point.distance(start);
            let progress = remaining - point.distance(goal);
            if !(160.0..=1_500.0).contains(&approach)
                || progress < 100.0
                || hazards
                    .iter()
                    .any(|danger| point.distance_squared(*danger) < 200.0_f32.powi(2))
            {
                return None;
            }
            Some((index, point, approach - 0.2 * progress))
        })
        .min_by(|(_, _, left), (_, _, right)| left.total_cmp(right))
        .map(|(index, point, _)| (index, point))
}

pub(super) fn goal_flank(
    map: &WorldData,
    position: Vec2<f32>,
    goal: Vec2<f32>,
    observed: &[Vec2<i32>],
    hazards: &[Vec2<f32>],
) -> Option<Vec2<f32>> {
    let heading = (goal - position).try_normalized()?;
    let lateral = Vec2::new(-heading.y, heading.x);
    let goal_altitude = map.alt_at(chunk(goal))?;
    let mut best = None;
    for setback in [640.0, 800.0, 960.0] {
        for offset in [-960.0, -800.0, -640.0, 640.0, 800.0, 960.0] {
            let cell = chunk(goal - heading * setback + lateral * offset);
            let point = cell.cpos_to_wpos_center().as_::<f32>();
            let approach = position.distance(point);
            if !(200.0..=1_400.0).contains(&approach)
                || hazards
                    .iter()
                    .any(|danger| point.distance_squared(*danger) < 160.0_f32.powi(2))
            {
                continue;
            }
            let nearby_traversal = observed
                .iter()
                .map(|seen| (cell - *seen).as_::<f32>().magnitude_squared())
                .min_by(f32::total_cmp)
                .unwrap_or(f32::INFINITY);
            if nearby_traversal > 16.0_f32.powi(2) {
                continue;
            }
            let Some(altitude) = map.alt_at(cell) else {
                continue;
            };
            let slope = DIRECTIONS[..4]
                .iter()
                .filter_map(|(x, y)| {
                    map.alt_at(cell + Vec2::new(*x, *y))
                        .map(|height| (height - altitude).abs())
                })
                .fold(0.0_f32, f32::max);
            if altitude <= map.min_chunk_alt() + 3.0 || slope > 60.0 {
                continue;
            }
            let score = approach * 0.15
                + nearby_traversal.sqrt() * 5.0
                + (altitude - goal_altitude).abs() * 1.5
                + slope * 3.0;
            if best.is_none_or(|(_, previous)| score < previous) {
                best = Some((point, score));
            }
        }
    }
    best.map(|(point, _)| point)
}

#[derive(Default)]
pub(super) struct OverlandRoute {
    goal: Option<Vec2<f32>>,
    elevation: Option<f32>,
    chunks: VecDeque<Vec2<i32>>,
    leg_started: u64,
    blocked: Vec<(Vec2<i32>, u64, bool)>,
    current_since: Option<(Vec2<i32>, u64)>,
    last_stable: Option<Vec2<i32>>,
    visits: VecDeque<(Vec2<i32>, u64)>,
    recorded: RecordedRoute<Vec2<f32>>,
}

impl OverlandRoute {
    pub(super) fn recorded_step(
        &mut self,
        position: Vec2<f32>,
        goal: Vec2<f32>,
        tick: u64,
        path: &[Vec2<f32>],
        hazards: &[Vec2<f32>],
    ) -> Option<(Vec2<f32>, usize, bool)> {
        const LIMITS: RouteLimits = RouteLimits {
            join_distance: 36.0, arrival_distance: 6.0, abandon_distance: 64.0,
            minimum_progress: 1.0, stall_ticks: 900, retry_ticks: 240,
        };
        let (index, changed) = self.recorded.step(goal, tick, path, &LIMITS,
            |point| position.distance(*point),
            |point| !hazards.iter().any(|danger| danger.distance_squared(*point) < 24.0_f32.powi(2)),
        )?;
        Some((path[index], index, changed))
    }

    fn remember_blocked(&mut self, cell: Vec2<i32>, tick: u64, stationary: bool) {
        let already_stationary = self.blocked.iter().any(|(previous, _, was_stationary)| {
            *previous == cell && *was_stationary
        });
        self.blocked.retain(|(previous, _, _)| *previous != cell);
        if self.blocked.len() == 16 {
            self.blocked.remove(0);
        }
        let stationary = stationary || already_stationary;
        let duration = if stationary { TERRAIN_REJECTION_TICKS } else { ROUTE_MEMORY_TICKS };
        self.blocked.push((cell, tick + duration, stationary));
    }

    pub(super) fn reject_next_leg(&mut self, position: Vec2<f32>, tick: u64) -> Option<Vec2<i32>> {
        let next = self.chunks.front().copied().filter(|cell| *cell != chunk(position))?;
        self.avoid_cell(next, tick);
        Some(next)
    }

    pub(super) fn retry_oldest_terrain_cell(&mut self, tick: u64) -> Option<Vec2<i32>> {
        let (cell, expires, stationary) = self.blocked.iter_mut()
            .find(|(_, expires, stationary)| *stationary && *expires > tick)?;
        *stationary = false;
        *expires = tick + ROUTE_MEMORY_TICKS;
        self.leg_started = tick.saturating_sub(301);
        Some(*cell)
    }

    pub(super) fn avoid_cell(&mut self, cell: Vec2<i32>, tick: u64) {
        self.remember_blocked(cell, tick, true);
        self.chunks.clear();
        self.leg_started = tick.saturating_sub(301);
    }

    fn observe_revisit(&mut self, current: Vec2<i32>, tick: u64, changed_goal: bool) -> bool {
        if changed_goal {
            self.current_since = None;
            self.last_stable = None;
            self.visits.clear();
        }
        let Some((cell, since)) = self.current_since.filter(|(cell, _)| *cell == current) else {
            self.current_since = Some((current, tick));
            return false;
        };
        if self.last_stable == Some(cell) || tick.saturating_sub(since) < 45 {
            return false;
        }
        self.visits
            .retain(|(_, at)| tick.saturating_sub(*at) <= ROUTE_MEMORY_TICKS);
        let repeated = self.visits.iter().any(|(prior, _)| *prior == cell);
        if self.visits.len() == 192 {
            self.visits.pop_front();
        }
        self.visits.push_back((cell, tick));
        self.last_stable = Some(cell);
        repeated
    }

    pub(super) fn aim(
        &mut self,
        map: &WorldData,
        position: Vec2<f32>,
        goal: Vec2<f32>,
        tick: u64,
        hazards: &[Vec2<f32>],
        observed: &[Vec2<i32>],
        preferred_elevation: Option<f32>,
    ) -> (Vec2<f32>, Option<(usize, bool)>) {
        let current = chunk(position);
        let goal_chunk = chunk(goal);
        let changed_goal = self.goal != Some(goal) || self.elevation != preferred_elevation;
        let repeated = self.observe_revisit(current, tick, changed_goal);
        while self.chunks.front().is_some_and(|next| *next == current) {
            self.chunks.pop_front();
            self.leg_started = tick;
        }
        let age = tick.saturating_sub(self.leg_started);
        let mut planned = None;
        let blocked_leg = self
            .chunks
            .front()
            .copied()
            .filter(|_| !changed_goal && age > 900);
        if changed_goal
            || repeated
            || blocked_leg.is_some()
            || (self.chunks.is_empty() && current != goal_chunk && age > 300)
        {
            self.goal = Some(goal);
            self.elevation = preferred_elevation;
            self.blocked.retain(|(_, expires, _)| *expires > tick);
            if let Some(cell) = blocked_leg {
                // Replan from the observed current cell instead of skipping through the wall.
                self.remember_blocked(cell, tick, false);
            }
            self.visits
                .retain(|(_, at)| tick.saturating_sub(*at) <= ROUTE_MEMORY_TICKS);
            let mut visits = HashMap::new();
            for (cell, _) in &self.visits {
                let count = visits.entry(*cell).or_insert(0_u8);
                *count = count.saturating_add(1);
            }
            self.chunks = plan(
                map,
                current,
                goal_chunk,
                hazards,
                &self.blocked,
                observed,
                &visits,
                preferred_elevation,
            );
            self.leg_started = tick;
            planned = Some((self.chunks.len(), repeated));
        }
        let waypoint = self.chunks.front().map_or(goal, |next| {
            if *next == goal_chunk {
                goal
            } else {
                next.cpos_to_wpos_center().as_::<f32>()
            }
        });
        (waypoint, planned)
    }
}

pub(super) fn chunk(position: Vec2<f32>) -> Vec2<i32> {
    position.map(|value| value.floor() as i32).wpos_to_cpos()
}

fn plan(
    map: &WorldData,
    start: Vec2<i32>,
    goal: Vec2<i32>,
    hazards: &[Vec2<f32>],
    blocked: &[(Vec2<i32>, u64, bool)],
    observed: &[Vec2<i32>],
    visits: &HashMap<Vec2<i32>, u8>,
    preferred_elevation: Option<f32>,
) -> VecDeque<Vec2<i32>> {
    let sea_level = map.min_chunk_alt();
    let observed: HashSet<_> = observed.iter().copied().collect();
    let mapped_hazards: Vec<_> = hazards
        .iter()
        .map(|position| (*position, map.alt_at(chunk(*position))))
        .collect();
    let mut search = Astar::new(SEARCH_LIMIT, start, RandomState::new());
    let result = search.poll(
        SEARCH_LIMIT,
        |current| 2.5 * (*current - goal).as_::<f32>().magnitude(),
        |current| {
            let current = *current;
            let mapped_hazards = &mapped_hazards;
            let observed = &observed;
            DIRECTIONS.into_iter().filter_map(move |(dx, dy)| {
                let next = current + Vec2::new(dx, dy);
                if next != goal && blocked.iter().any(|(cell, _, stationary)| *stationary && *cell == next) {
                    return None;
                }
                let altitude = map.alt_at(next)?;
                let previous = map.alt_at(current)?;
                let slope = ((altitude - previous).abs() / 10.0).powi(2).min(16.0);
                let water = if altitude <= sea_level + 3.0 {
                    10.0
                } else {
                    0.0
                };
                let center = next.cpos_to_wpos_center().as_::<f32>();
                let danger = mapped_hazards
                    .iter()
                    .fold(0.0_f32, |cost, (hazard, height)| {
                        let distance = center.distance(*hazard);
                        let proximity = (1.0 - distance / HAZARD_RADIUS).max(0.0);
                        let low_terrain = if height.is_some_and(|value| altitude <= value + 24.0) {
                            36.0 * (1.0 - distance / LOW_TERRAIN_HAZARD_RADIUS).max(0.0)
                        } else {
                            0.0
                        };
                        cost.max(80.0 * proximity + low_terrain)
                    });
                let obstruction = blocked.iter().fold(0.0_f32, |cost, (cell, _, _)| {
                    let distance_squared = (next - *cell).magnitude_squared();
                    let penalty = match distance_squared {
                        0 => 120.0,
                        1 | 2 => 35.0,
                        4 | 5 => 12.0,
                        _ => 0.0,
                    };
                    cost.max(penalty)
                });
                let step = if dx == 0 || dy == 0 {
                    1.0
                } else {
                    std::f32::consts::SQRT_2
                };
                let known_ground = if observed.contains(&next) { 0.65 } else { 1.0 };
                let repeats = visits.get(&next).copied().unwrap_or(0).saturating_sub(1);
                let revisit_cost = f32::from(repeats.min(4)) * 12.0;
                let elevation_cost = preferred_elevation
                    .filter(|target| previous < *target - 8.0)
                    .map_or(0.0, |target| {
                        ((previous - altitude).max(0.0) / 8.0).min(10.0)
                            + ((target - altitude).max(0.0) / 120.0).min(3.0)
                    });
                Some((
                    next,
                    step * known_ground
                        + slope
                        + water
                        + danger
                        + obstruction
                        + revisit_cost
                        + elevation_cost,
                ))
            })
        },
        |current| *current == goal,
    );
    match result {
        PathResult::Path(path, _) | PathResult::Exhausted(path) | PathResult::None(path) => {
            path.into_iter().skip(1).collect()
        }
        PathResult::Pending => VecDeque::new(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn recorded_step_follows_local_anchors_and_expires_a_stalled_leg() {
        let mut route = OverlandRoute::default();
        let path = [Vec2::new(0.0, 0.0), Vec2::new(12.0, 0.0), Vec2::new(20.0, 9.0)];
        let goal = Vec2::new(40.0, 0.0);
        assert_eq!(route.recorded_step(path[0], goal, 10, &path, &[]), Some((path[1], 1, true)));
        assert_eq!(route.recorded_step(path[1], goal, 12, &path, &[]), Some((path[2], 2, true)));
        assert_eq!(route.recorded_step(path[1], goal, 912, &path, &[]), None);
        assert_eq!(route.recorded_step(path[1], goal, 913, &path, &[]), None);
    }

    #[test]
    fn recorded_step_leaves_hazardous_or_distant_ground_to_the_planner() {
        let path = [Vec2::new(0.0, 0.0), Vec2::new(20.0, 0.0)];
        let goal = Vec2::new(30.0, 0.0);
        let mut route = OverlandRoute::default();
        assert_eq!(route.recorded_step(Vec2::new(-50.0, 0.0), goal, 10, &path, &[]), None);
        let mut route = OverlandRoute::default();
        assert_eq!(route.recorded_step(path[0], goal, 10, &path, &[path[1]]), None);
    }

    #[test]
    fn recorded_step_can_rejoin_after_the_planner_bypasses_a_stall() {
        let mut route = OverlandRoute::default();
        let path = [Vec2::new(0.0, 0.0), Vec2::new(15.0, 0.0), Vec2::new(60.0, 0.0)];
        let goal = Vec2::new(80.0, 0.0);
        assert_eq!(route.recorded_step(path[0], goal, 10, &path, &[]), Some((path[1], 1, true)));
        assert_eq!(route.recorded_step(path[0], goal, 910, &path, &[]), None);
        assert_eq!(route.recorded_step(Vec2::new(40.0, 0.0), goal, 1_149, &path, &[]), None);
        assert_eq!(route.recorded_step(Vec2::new(40.0, 0.0), goal, 1_150, &path, &[]), Some((path[2], 2, true)));
    }
}

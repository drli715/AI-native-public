"""Run one foreground Veloren iteration with this round's persistent native world."""

import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import secrets
import shutil
import subprocess
import time

from playthrough_shutdown import TASK
from v09_shutdown import write_json


APPROACH_RADIUS = 320.0
APPROACH_SPACING = 6.0
MAX_APPROACH_POINTS = 128
ALTERNATIVE_PATH_GAP = 24.0
ALTERNATIVE_EAST_OFFSET = 24.0
ALTERNATIVE_END_RANGE = 96.0
GLIDE_PATH_GAP = 32.0
CAMP_APPROACH_RADIUS = 900.0
MAX_OBSERVED_ASCENT_JUMPS = 512
MAX_OBSERVED_ASCENT_MOVES = 800
DESCENT_SURVEY_RANGE = 24.0
DESCENT_FLOOR_TOLERANCE = 6.0
NATIVE_CHUNK_SIZE = 32
MAX_OBSERVED_PATH_POINTS = 1024
MAX_OBSERVED_PATHS = 32
WAYPOINT_HISTORY_RANGE = 1200.0
WAYPOINT_SPACING = 8.0
MAX_OBSERVED_WAYPOINTS = 16


def digest(path):
    result = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            result.update(block)
    return result.hexdigest()


def world_digests(world, phase):
    files = {"map": world / "map.bin", "database": world / "saves/db.sqlite",
             "wal": world / "saves/db.sqlite-wal"}
    return {f"{kind}_sha256_{phase}": digest(path) if path.is_file() and path.stat().st_size else None
            for kind, path in files.items()}


def native_point(event, field, dimensions=3):
    point = event.get(field)
    if isinstance(point, list) and len(point) == dimensions and all(
        type(value) in (int, float) and math.isfinite(value) for value in point
    ):
        return point
    return None


def native_chunk(point):
    return tuple(math.floor(coordinate / NATIVE_CHUNK_SIZE) for coordinate in point)


def camp_route_origin(point, waypoints):
    if point is not None and any(math.dist(point, waypoint) < WAYPOINT_SPACING for waypoint in waypoints):
        return point, {native_chunk(point[:2]): point[:2]}
    return None


def loaded_waypoint(point, pending):
    if point is None:
        return None
    return next((waypoint for waypoint in pending if math.dist(point, waypoint) < WAYPOINT_SPACING), None)


class ObservedChunkRoute:
    def __init__(self, destination):
        self.destination = destination
        self.points = {}
        self.best_remaining = math.inf
        self.best_length = 0

    def observe(self, horizontal):
        self.points.setdefault(native_chunk(horizontal), horizontal)
        remaining = math.dist(horizontal, self.destination)
        if remaining < self.best_remaining:
            self.best_remaining = remaining
            self.best_length = len(self.points)

    def prefix(self):
        return list(self.points.values())[:self.best_length]


def append_approach(path, point, goal, radius=APPROACH_RADIUS):
    if point is None or goal is None or math.dist(point[:2], goal) > radius:
        return
    if path and math.dist(path[-1], point) < APPROACH_SPACING:
        return
    # A physical revisit at the same elevation bounds a loop without inventing
    # an unobserved intermediate point or merging different dungeon levels.
    for index in range(len(path) - 2, -1, -1):
        if math.dist(path[index], point) < APPROACH_SPACING / 2:
            del path[index + 1:]
            return
    path.append(point)


def finish_approach(path, surveyed_point):
    if len(path) >= MAX_APPROACH_POINTS:
        last = len(path) - 1
        path = [path[index * last // (MAX_APPROACH_POINTS - 2)]
                for index in range(MAX_APPROACH_POINTS - 1)]
    spaced = []
    for point in path:
        if not spaced or math.dist(spaced[-1], point) >= APPROACH_SPACING:
            spaced.append(point)
    while spaced and math.dist(spaced[-1], surveyed_point) < APPROACH_SPACING:
        spaced.pop()
    return [*spaced, surveyed_point]


def descent_approach_at_request(survey, event):
    if survey is None:
        return None
    requested = native_point(event, "position")
    if requested is None:
        return None
    surveyed_at, point = survey
    age = event["server_tick"] - surveyed_at
    spacing = math.dist(point[:2], requested[:2])
    if (0 <= age <= 600 and spacing <= DESCENT_SURVEY_RANGE
            and abs(point[2] - requested[2]) <= DESCENT_FLOOR_TOLERANCE):
        return event["server_tick"], (math.dist(point, requested), age), point
    return None


def alternative_at_handoff(path, receipt, surface_height, event, target):
    if not path or receipt is None or surface_height is None:
        return None
    handoff = native_point(event, "position")
    tick, point = receipt
    elevation_error = abs(point[2] - surface_height)
    remaining = math.dist(point[:2], target)
    if (handoff is None or not 0 <= event["server_tick"] - tick <= 30
            or math.dist(handoff[:2], point[:2]) > 2.5 or abs(handoff[2] - point[2]) > 2.0
            or elevation_error > DESCENT_FLOOR_TOLERANCE or remaining > ALTERNATIVE_END_RANGE
            or min(path[0][0], point[0]) < target[0] + ALTERNATIVE_EAST_OFFSET):
        return None
    path = finish_approach(path, point)
    gaps = [math.dist(a, b) for a, b in zip(path, path[1:])]
    if gaps and max(gaps) <= ALTERNATIVE_PATH_GAP:
        return (elevation_error, remaining, sum(gaps)), path
    return None


def walking_segment(points, end):
    path = finish_approach(points, end)
    if len(path) >= 2 and all(math.dist(a, b) <= GLIDE_PATH_GAP for a, b in zip(path, path[1:])):
        return path
    return None


def approach_direction(path):
    x, y = path[-1][:2]
    for point in reversed(path[:-1]):
        dx, dy = point[0] - x, point[1] - y
        distance = math.hypot(dx, dy)
        if distance >= 64.0:
            return dx / distance, dy / distance
    return None


def distinct_approach(path, earlier_paths):
    direction = approach_direction(path)
    if direction is None:
        return False
    for earlier in earlier_paths:
        other = approach_direction(earlier)
        if other is not None and sum(a * b for a, b in zip(direction, other)) > 0.8:
            return False
    return True


def refine_camp_approach(path, receipts):
    # Points retain the receipt objects so revisiting a position keeps trace order.
    receipt_index = {id(point): index for index, point in enumerate(receipts)}
    max_gap = max(math.dist(a, b) for a, b in zip(path, path[1:]))
    sampled = []
    low_turns = set()

    def between(start, end):
        return receipts[receipt_index[id(start)] + 1:receipt_index[id(end)]]

    for index, (start, end) in enumerate(zip(path, path[1:])):
        sampled.append(start)
        if index > 0 and path[index - 1][2] - start[2] >= 3.0 and end[2] - start[2] >= 2.0:
            low_turns.add(id(start))
            last_low = next((point for point in reversed(between(start, end))
                             if abs(point[2] - start[2]) <= 0.75
                             and 1.0 <= math.dist(start, point) <= max_gap
                             and math.dist(point, end) <= max_gap
                             and math.dist(start, point) + math.dist(point, end)
                             <= math.dist(start, end) + 4.0), None)
            if last_low is not None:
                sampled.append(last_low)
                low_turns.update((id(last_low), id(end)))
                start = last_low
        rise = end[2] - start[2]
        if rise <= 3.0:
            continue
        previous = start
        for point in between(start, end):
            if point[2] - previous[2] < 1.0 or end[2] - point[2] < 1.0:
                continue
            fraction = (point[2] - start[2]) / rise
            expected = [a + (b - a) * fraction for a, b in zip(start[:2], end[:2])]
            if (math.dist(point[:2], expected) <= 4.0 and math.dist(previous, point) <= max_gap
                    and math.dist(point, end) <= max_gap):
                sampled.append(point)
                previous = point
    sampled.append(path[-1])

    def removal_cost(index):
        start, point, end = sampled[index - 1:index + 2]
        gap = math.dist(start, end)
        if gap > max_gap:
            return 2, math.inf, 0.0, 0
        lost_ascent = max(0.0, end[2] - start[2] - 3.0) if start[2] < point[2] < end[2] else 0.0
        detour = math.dist(start, point) + math.dist(point, end) - gap
        return int(id(point) in low_turns), round(lost_ascent, 1), detour, -index

    while len(sampled) > MAX_APPROACH_POINTS:
        index = min(range(1, len(sampled) - 1), key=removal_cost)
        if removal_cost(index)[0] == 2:
            return path
        sampled.pop(index)
    return sampled


def ascent_glide_at_landing(request, last_step, landed_at, landing, drop):
    if request is None:
        return None
    requested_at, launch = request
    if (0 < landed_at - requested_at <= 900 and 4.0 <= drop <= 160.0
            and math.dist(launch[:2], landing[:2]) <= 128.0
            and abs(launch[2] - landing[2] - drop) <= 2.0
            and math.dist(launch, last_step) <= 16.0):
        return launch, landing
    return None


def observed_ascent_move(start, receipt, destination, goal):
    if start is None or type(start.get("jump")) is not bool or start.get("action") != "move":
        return None
    if (receipt.get("action") != "move" or receipt.get("confirmed") is not True
            or receipt.get("alive") is not True):
        return None
    for field in ("action_id", "core_request_id"):
        identifier = start.get(field)
        received = receipt.get(field)
        if type(identifier) is not int or type(received) is not int or identifier <= 0 or identifier != received:
            return None
    first_tick = start.get("server_tick")
    last_tick = receipt.get("server_tick")
    if type(first_tick) is not int or type(last_tick) is not int:
        return None
    elapsed = last_tick - first_tick
    origin = native_point(start, "authoritative_position")
    direction = native_point(start, "direction")
    if origin is None or direction is None or not 4 <= elapsed <= 14:
        return None
    dx, dy, dz = (b - a for a, b in zip(origin, destination))
    forward = dx * direction[0] + dy * direction[1]
    recorded_forward = receipt.get("forward_distance")
    if (0.98 <= math.hypot(*direction[:2]) <= 1.02 and abs(direction[2]) <= 0.01
            and abs(dz) <= 8.0 and 0.05 <= math.hypot(dx, dy) <= 8.0 and forward >= 0.05
            and type(recorded_forward) in (int, float) and math.isfinite(recorded_forward)
            and recorded_forward >= 0.05
            and math.dist(origin[:2], goal) <= CAMP_APPROACH_RADIUS
            and math.dist(destination[:2], goal) <= CAMP_APPROACH_RADIUS):
        return origin, direction[:2], destination, elapsed, start["jump"]
    return None


def observed_ascent_jump(move, recorded_forward):
    origin, direction, destination, elapsed, jumped = move
    dx, dy, dz = (b - a for a, b in zip(origin, destination))
    if (jumped and elapsed >= 6 and dz >= 0.5 and math.hypot(dx, dy) >= 0.2
            and dx * direction[0] + dy * direction[1] >= 0.15 and recorded_forward >= 0.15):
        return origin, direction, destination, elapsed
    return None


class ObservedCampApproach:
    def __init__(self, origin, target):
        self.origin = origin
        self.target = target
        self.walk = []
        self.receipts = []
        self.latest = None
        self.pending = None
        self.before_glide = None
        self.glide_request = None
        self.ascent_glide = None
        self.move_start = None
        self.ascent_jumps = []
        self.ascent_moves = []
        self.after_glide = None
        self.after_glide_latest = None
        self.after_glide_paths = []

    def action_started(self, event):
        if self.walk is not None:
            self.move_start = event if event.get("action") == "move" else None

    def observe(self, point, event, in_stock_site, surface_height):
        if self.walk is not None:
            if math.dist(point[:2], self.target) > CAMP_APPROACH_RADIUS:
                self.walk = None
            else:
                append_approach(self.walk, point, self.target, radius=CAMP_APPROACH_RADIUS)
                self.receipts.append(point)
                self.latest = point
                move = observed_ascent_move(self.move_start, event, point, self.target)
                if move is not None:
                    if len(self.ascent_moves) < MAX_OBSERVED_ASCENT_MOVES:
                        self.ascent_moves.append(move)
                    if len(self.ascent_jumps) < MAX_OBSERVED_ASCENT_JUMPS:
                        jump = observed_ascent_jump(move, event["forward_distance"])
                        if jump is not None:
                            self.ascent_jumps.append(jump)
        self.move_start = None
        if self.after_glide is not None:
            if math.dist(point[:2], self.target) > CAMP_APPROACH_RADIUS:
                self.finish_after_glide()
                return
            if self.after_glide_latest is not None and math.dist(self.after_glide_latest, point) > GLIDE_PATH_GAP:
                self.finish_after_glide()
                self.after_glide = []
            append_approach(self.after_glide, point, self.target, radius=CAMP_APPROACH_RADIUS)
            self.after_glide_latest = point
            if in_stock_site and self.upper_surface(point, surface_height):
                self.finish_after_glide()

    def upper_surface(self, point, surface_height):
        return (point is not None and surface_height is not None
                and abs(point[2] - surface_height) <= DESCENT_FLOOR_TOLERANCE
                and math.dist(point[:2], self.target) <= ALTERNATIVE_END_RANGE)

    def finish_after_glide(self):
        if self.after_glide and self.after_glide_latest is not None:
            path = walking_segment(self.after_glide, self.after_glide_latest)
            if path is not None:
                self.after_glide_paths.append(path)
        self.after_glide = None
        self.after_glide_latest = None

    def glide_requested(self, event):
        self.move_start = None
        self.finish_after_glide()
        if self.walk is not None:
            self.pending = self.walk
            self.walk = None
        if self.pending is not None:
            launch = native_point(event, "position")
            self.glide_request = (
                (event["server_tick"], launch) if launch is not None
                and event["type"] in {"native_glide_requested", "native_glide_launch_requested"}
                else None
            )

    def glide_landed(self, event):
        if self.pending is None:
            return
        drop = event.get("drop")
        landing = native_point(event, "position")
        if (event.get("alive") is True and event.get("gliding_observed") is True
                and type(drop) in (int, float) and math.isfinite(drop) and drop > 0
                and landing is not None):
            if self.pending and self.latest is not None:
                path = walking_segment(self.pending, self.latest)
                if path is not None:
                    self.before_glide = refine_camp_approach(path, self.receipts)
                    self.ascent_glide = ascent_glide_at_landing(
                        self.glide_request, self.latest, event["server_tick"], landing, drop
                    )
                    if self.ascent_glide is not None:
                        self.after_glide = []
            self.receipts = []
        else:
            self.walk = self.pending
        self.pending = None
        self.glide_request = None

    def verified(self, position, surface_height):
        if not self.upper_surface(position, surface_height):
            return None
        approach = self.before_glide
        if approach is None:
            if self.walk is None or self.latest is None or math.dist(self.latest, position) > 12.0:
                return None
            walked = walking_segment(self.walk, self.latest)
            if walked is None:
                return None
            approach = refine_camp_approach(walked, self.receipts)
        self.finish_after_glide()
        elevation_error = abs(position[2] - surface_height)
        remaining = math.dist(position[:2], self.target)
        rise = approach[-1][2] - self.origin[2]
        if rise >= 80.0:
            return ((1, -rise, elevation_error, remaining), approach, self.ascent_glide,
                    self.ascent_jumps, self.ascent_moves, list(self.after_glide_paths))
        return None


def navigation_history(evidence, run_id):
    positions = []
    targets = {}
    routes = {}
    town_routes = {}
    return_routes = {}
    camp_routes = {}
    pending_camp_routes = {}
    surfaces = {}
    descent_surfaces = {}
    approaches = {}
    alternative_approaches = {}
    glide_approaches = {}
    camp_approaches = {}
    descent_approaches = {}
    waypoints = {}
    confirmed_waypoint_positions = []
    unconfirmed_waypoint_positions = []
    prepared_towns = set()
    world = None
    history_identity = None

    def retain_route(destination_routes, destination, remaining, path):
        if (destination is not None and path
                and remaining < destination_routes.get(destination, (math.inf, []))[0]):
            destination_routes[destination] = (remaining, path[:MAX_OBSERVED_PATH_POINTS])

    def retain_chunk_route(destination_routes, route):
        if route is not None:
            retain_route(destination_routes, route.destination, route.best_remaining, route.prefix())

    for iteration in sorted(evidence.glob("iteration-*")):
        exit_path = iteration / "exit.json"
        if not exit_path.is_file():
            continue
        exit_record = json.loads(exit_path.read_text(encoding="utf-8"))
        if exit_record.get("run_id") != run_id or exit_record.get("returncode") != 0:
            continue
        trace = iteration / "session/native-events.jsonl"
        controlled_uid = None
        target = None
        character_id = None
        path = []
        best_remaining = math.inf
        best_length = 0
        town_route = None
        return_route = None
        iteration_town_routes = {}
        iteration_return_routes = {}
        iteration_prepared_towns = set()
        iteration_camp_routes = {}
        iteration_pending_camp_routes = {}
        camp_route = None
        camp_approach = None
        candidate_camp_approaches = []
        direct_camp_entry = None
        in_stock_site = False
        grounded_survey = None
        approach = []
        approach_survey = None
        pending_approach = None
        observed_airborne = False
        candidate_approach = None
        alternative_path = []
        alternative_receipt = None
        alternative_airborne = False
        alternative_surface_height = None
        candidate_alternative = None
        walking = []
        surveyed_walk = None
        walk_before_glide = None
        completed_walks = []
        candidate_glide_approaches = []
        descent_survey = pending_descent_approach = None
        candidate_descent_approaches = []
        candidate_waypoints = []
        iteration_waypoint_positions = []
        iteration_unconfirmed_waypoints = []
        trace_world = None
        save_flushed = False
        with trace.open(encoding="utf-8") as stream:
            for line in stream:
                event = json.loads(line)
                kind = event["type"]
                if kind == "session_started" and event.get("run_id") == run_id:
                    if type(event.get("world_id")) is int:
                        trace_world = event["world_id"]
                elif kind == "native_start":
                    controlled_uid = event["authority_uid"]
                    character_id = event.get("character_id")
                    goal = event.get("selected_goal")
                    if isinstance(goal, list) and len(goal) == 2 and all(
                        type(value) in (int, float) and math.isfinite(value) for value in goal
                    ):
                        target = tuple(goal)
                    if event.get("alive") is True:
                        point = native_point(event, "character_position")
                        append_approach(approach, point, target)
                        if (trace_world, character_id) == history_identity:
                            restored_waypoint = loaded_waypoint(point, unconfirmed_waypoint_positions)
                            if restored_waypoint is not None:
                                iteration_waypoint_positions.append(restored_waypoint)
                                if target is not None and math.dist(restored_waypoint[:2], target) <= WAYPOINT_HISTORY_RANGE:
                                    candidate_waypoints.append(restored_waypoint)
                            camp_route = camp_route_origin(point, (*confirmed_waypoint_positions, *iteration_waypoint_positions))
                            if (camp_route is not None and target is not None
                                    and math.dist(point[:2], target) <= CAMP_APPROACH_RADIUS):
                                camp_approach = ObservedCampApproach(point, target)
                elif kind == "native_bow_preparation_selected" and controlled_uid is not None:
                    point = native_point(event, "town", dimensions=2)
                    if point is not None:
                        town_route = ObservedChunkRoute(tuple(point))
                elif kind == "native_bow_preparation_ended" and town_route is not None:
                    point = native_point(event, "town", dimensions=2)
                    if point is not None and tuple(point) == town_route.destination:
                        if event.get("reason") == "native_town_supplies_confirmed":
                            iteration_prepared_towns.add(tuple(point))
                        retain_chunk_route(iteration_town_routes, town_route)
                        town_route = None
                        if target is not None:
                            return_route = ObservedChunkRoute(target)
                elif kind == "native_prior_preparation_resumed" and controlled_uid is not None and target is not None:
                    return_route = ObservedChunkRoute(target)
                elif kind == "native_respawn_confirmed":
                    retain_route(routes, target, best_remaining, path[:best_length])
                    path, best_remaining, best_length = [], math.inf, 0
                    if event.get("uid") == controlled_uid:
                        if town_route is not None:
                            retain_chunk_route(iteration_town_routes, town_route)
                            town_route = ObservedChunkRoute(town_route.destination)
                        if return_route is not None:
                            retain_chunk_route(iteration_return_routes, return_route)
                            return_route = ObservedChunkRoute(return_route.destination)
                    in_stock_site = False
                    grounded_survey = None
                    approach = []
                    approach_survey = pending_approach = None
                    descent_survey = pending_descent_approach = None
                    observed_airborne = False
                    alternative_path = []
                    alternative_receipt = None
                    alternative_airborne = False
                    alternative_surface_height = None
                    walking, completed_walks = [], []
                    surveyed_walk = walk_before_glide = None
                    camp_approach = None
                    direct_camp_entry = None
                    if event.get("uid") == controlled_uid and event.get("alive") is True:
                        point = native_point(event, "position")
                        append_approach(approach, point, target)
                        if (trace_world, character_id) == history_identity:
                            restored_waypoint = loaded_waypoint(point, (*unconfirmed_waypoint_positions, *iteration_unconfirmed_waypoints))
                            if restored_waypoint is not None:
                                iteration_waypoint_positions.append(restored_waypoint)
                                if target is not None and math.dist(restored_waypoint[:2], target) <= WAYPOINT_HISTORY_RANGE:
                                    candidate_waypoints.append(restored_waypoint)
                            camp_route = camp_route_origin(
                                point, (*confirmed_waypoint_positions, *iteration_waypoint_positions)
                            )
                            if (camp_route is not None and target is not None
                                    and math.dist(point[:2], target) <= CAMP_APPROACH_RADIUS):
                                camp_approach = ObservedCampApproach(point, target)
                elif kind == "server_dungeon_site" and event.get("uid") == controlled_uid:
                    in_stock_site = event.get("kind") == "Cultist"
                elif kind == "native_cultist_boundary_left":
                    in_stock_site = False
                    grounded_survey = None
                    approach_survey = pending_approach = None
                    descent_survey = pending_descent_approach = None
                    observed_airborne = False
                    direct_camp_entry = None
                elif kind == "native_portal_transition" and event.get("uid") == controlled_uid:
                    descent_survey = pending_descent_approach = None
                    retain_chunk_route(iteration_return_routes, return_route)
                    return_route = None
                    camp_route = None
                    camp_approach = None
                    direct_camp_entry = None
                    alternative_path = []
                    alternative_receipt = None
                    walking, completed_walks = [], []
                    surveyed_walk = walk_before_glide = None
                elif (kind == "native_waypoint_updated" and target is not None
                      and controlled_uid is not None and event.get("uid") == controlled_uid):
                    point = native_point(event, "position")
                    if point is not None:
                        notified = event.get("stock_notification_observed") is True
                        remaining = math.dist(point[:2], target)
                        if notified:
                            iteration_waypoint_positions.append(point)
                            if remaining <= WAYPOINT_HISTORY_RANGE:
                                candidate_waypoints.append(point)
                        else:
                            iteration_unconfirmed_waypoints.append(point)
                        if camp_route is not None:
                            origin, chunks = camp_route
                            if math.dist(origin, point) >= WAYPOINT_SPACING and len(chunks) >= 2:
                                points = list(chunks.values())
                                if native_chunk(point[:2]) not in chunks:
                                    points.append(point[:2])
                                if len(points) > MAX_OBSERVED_PATH_POINTS:
                                    last = len(points) - 1
                                    points = [points[index * last // (MAX_OBSERVED_PATH_POINTS - 1)]
                                              for index in range(MAX_OBSERVED_PATH_POINTS)]
                                candidate_routes = iteration_camp_routes if notified else iteration_pending_camp_routes
                                retain_route(candidate_routes, tuple(point[:2]), remaining, points)
                elif kind == "native_cultist_surface_foothold" and target is not None:
                    point = native_point(event, "point")
                    if (point is not None and native_point(event, "goal", dimensions=2) == list(target)
                            and math.dist(point[:2], target) <= APPROACH_RADIUS):
                        alternative_surface_height = point[2]
                elif (kind == "native_cultist_local_handoff" and in_stock_site and target is not None
                      and not alternative_airborne):
                    alternative = alternative_at_handoff(
                        alternative_path, alternative_receipt, alternative_surface_height, event, target
                    )
                    if alternative is not None and (
                        candidate_alternative is None or alternative[0] < candidate_alternative[0]
                    ):
                        candidate_alternative = alternative
                    if camp_approach is not None:
                        candidate = camp_approach.verified(native_point(event, "position"), alternative_surface_height)
                        if candidate is not None:
                            candidate_camp_approaches.append(candidate)
                elif kind == "native_cultist_descent_survey" and in_stock_site and target is not None:
                    point = native_point(event, "position")
                    if point is not None:
                        observed_airborne = False
                        alternative_airborne = False
                        append_approach(approach, point, target)
                        if math.dist(target, point[:2]) <= 64.0:
                            grounded_survey = (event["server_tick"], point)
                            approach_survey = (event["server_tick"], point, list(approach))
                            descent_survey = grounded_survey
                            surveyed_walk = list(walking)
                        if camp_approach is not None:
                            candidate = camp_approach.verified(point, alternative_surface_height)
                            if candidate is not None:
                                candidate_camp_approaches.append(candidate)
                                if camp_approach.walk is not None:
                                    direct_camp_entry = (event["server_tick"], point, candidate)
                elif ((kind in {"native_glide_requested", "native_glide_launch_requested"}
                       and event.get("uid") == controlled_uid)
                      or kind == "native_cultist_descent_started"):
                    observed_airborne = True
                    alternative_airborne = True
                    alternative_path = []
                    alternative_receipt = None
                    walk_before_glide = walking_segment(walking[:-1], walking[-1]) if walking else None
                    walking = []
                    if camp_approach is not None:
                        camp_approach.glide_requested(event)
                    pending_approach = None
                    pending_descent_approach = None
                    if in_stock_site and approach_survey is not None and (
                        kind != "native_cultist_descent_started"
                        or event.get("requires_stock_glider") is True
                    ):
                        pending_approach = (event["server_tick"], approach_survey)
                        if controlled_uid is not None:
                            pending_descent_approach = descent_approach_at_request(descent_survey, event)
                    descent_survey = None
                elif kind == "native_glide_landing" and event.get("uid") == controlled_uid:
                    observed_airborne = False
                    alternative_airborne = False
                    if camp_approach is not None:
                        camp_approach.glide_landed(event)
                    if (in_stock_site and target is not None and event.get("alive") is True
                            and event.get("gliding_observed") is True):
                        landing = native_point(event, "position")
                        if direct_camp_entry is not None and landing is not None:
                            surveyed_at, point, candidate = direct_camp_entry
                            if (0 < event["server_tick"] - surveyed_at <= 1800
                                    and 70.0 <= point[2] - landing[2] <= 118.0
                                    and math.dist(target, landing[:2]) <= 64.0):
                                candidate_camp_approaches.append(((0, *candidate[0][1:]), *candidate[1:]))
                                direct_camp_entry = None
                        if grounded_survey is not None and landing is not None:
                            surveyed_at, point = grounded_survey
                            if (0 < event["server_tick"] - surveyed_at <= 1200
                                    and math.dist(point[:2], landing[:2]) <= 80.0):
                                explored_drop = point[2] - landing[2]
                                if explored_drop >= 40.0 and explored_drop > descent_surfaces.get(target, (0.0, []))[0]:
                                    descent_surfaces[target] = (explored_drop, point)
                        if pending_approach is not None and landing is not None:
                            requested_at, (surveyed_at, point, walked) = pending_approach
                            drop = point[2] - landing[2]
                            if (surveyed_at < requested_at < event["server_tick"] <= surveyed_at + 1200
                                    and drop >= 40.0 and math.dist(point[:2], landing[:2]) <= 80.0):
                                walked = finish_approach(walked, point)
                                length = sum(math.dist(a, b) for a, b in zip(walked, walked[1:]))
                                score = (drop, -length)
                                if len(walked) >= 2 and (candidate_approach is None or score > candidate_approach[0]):
                                    candidate_approach = (score, walked)
                        if pending_descent_approach is not None and landing is not None:
                            requested_at, rank, point = pending_descent_approach
                            drop = event.get("drop")
                            if (0 < event["server_tick"] - requested_at <= 900
                                    and type(drop) in (int, float) and math.isfinite(drop) and drop >= 40.0
                                    and math.dist(point[:2], landing[:2]) <= 80.0):
                                candidate_descent_approaches.append(((*rank, -drop), point))
                                if completed_walks and surveyed_walk is not None:
                                    segment = walking_segment(surveyed_walk, point)
                                    if segment is not None:
                                        candidate_glide_approaches.append((
                                            (-drop, *rank), [*completed_walks, segment],
                                        ))
                    if (event.get("alive") is True and event.get("gliding_observed") is True
                            and native_point(event, "position") is not None):
                        if walk_before_glide is not None:
                            completed_walks.append(walk_before_glide)
                    else:
                        completed_walks = []
                    surveyed_walk = walk_before_glide = None
                    pending_approach = None
                    descent_survey = pending_descent_approach = None
                elif kind == "native_action_started" and camp_approach is not None and not alternative_airborne:
                    camp_approach.action_started(event)
                elif (kind == "native_action_receipt" and event.get("action") == "move"
                      and event.get("confirmed") is True):
                    point = native_point(event, "authoritative_position")
                    chunk_route = town_route if town_route is not None else return_route
                    if (point is not None and chunk_route is not None and not observed_airborne
                            and event.get("alive") is True):
                        chunk_route.observe(point[:2])
                    if (point is not None and camp_route is not None and not observed_airborne
                            and event.get("alive") is True):
                        _, chunks = camp_route
                        chunks.setdefault(native_chunk(point[:2]), point[:2])
                    if point is not None and target is not None:
                        if not alternative_airborne and event.get("alive") is True:
                            if camp_approach is not None:
                                camp_approach.observe(point, event, in_stock_site, alternative_surface_height)
                            if math.dist(point[:2], target) <= APPROACH_RADIUS:
                                append_approach(walking, point, target)
                            else:
                                walking, completed_walks = [], []
                                surveyed_walk = None
                        if (not alternative_airborne and event.get("alive") is True
                                and point[0] >= target[0] and math.dist(point[:2], target) <= APPROACH_RADIUS):
                            if (alternative_receipt is not None
                                    and math.dist(alternative_receipt[1], point) > ALTERNATIVE_PATH_GAP):
                                alternative_path = []
                            append_approach(alternative_path, point, target)
                            alternative_receipt = (event["server_tick"], point)
                        else:
                            alternative_path = []
                            alternative_receipt = None
                        if not observed_airborne and event.get("alive") is True:
                            append_approach(approach, point, target)
                        remaining = math.dist(point[:2], target)
                        targets[target] = min(targets.get(target, math.inf), remaining)
                        if in_stock_site and remaining <= 64.0 and remaining < surfaces.get(target, (math.inf, []))[0]:
                            surfaces[target] = (remaining, point)
                        if not path or math.dist(point[:2], path[-1]) >= 16.0:
                            path.append(point[:2])
                        if remaining < best_remaining:
                            best_remaining, best_length = remaining, len(path)
                elif kind == "server_death" and controlled_uid is not None and event["uid"] == controlled_uid:
                    if town_route is not None:
                        retain_chunk_route(iteration_town_routes, town_route)
                        town_route = ObservedChunkRoute(town_route.destination)
                    if return_route is not None:
                        retain_chunk_route(iteration_return_routes, return_route)
                        return_route = ObservedChunkRoute(return_route.destination)
                    camp_route = None
                    camp_approach = None
                    direct_camp_entry = None
                    approach = []
                    approach_survey = pending_approach = None
                    descent_survey = pending_descent_approach = None
                    observed_airborne = False
                    alternative_path = []
                    alternative_receipt = None
                    alternative_airborne = False
                    alternative_surface_height = None
                    walking, completed_walks = [], []
                    surveyed_walk = walk_before_glide = None
                    if event.get("attacker") is None:
                        continue
                    coordinates = event.get("position")
                    if not isinstance(coordinates, list) or len(coordinates) != 3:
                        continue
                    point = coordinates[:2]
                    if all(type(value) in (int, float) and math.isfinite(value) for value in point):
                        positions = [earlier for earlier in positions if math.dist(point, earlier) >= 32]
                        positions.append(point)
                        del positions[:-64]
                elif kind == "native_server_closed":
                    save_flushed = (character_id is not None and event.get("character_id") == character_id
                                    and event.get("save_flushed") is True)
        retain_route(routes, target, best_remaining, path[:best_length])
        retain_chunk_route(iteration_town_routes, town_route)
        retain_chunk_route(iteration_return_routes, return_route)
        if trace_world is not None and save_flushed:
            if world is None:
                world = trace_world
            if trace_world == world and target is not None and candidate_approach is not None:
                if target not in approaches or candidate_approach[0] > approaches[target][0]:
                    approaches[target] = candidate_approach
            if type(character_id) is int:
                identity = (trace_world, character_id)
                if history_identity is None:
                    history_identity = identity
                if identity == history_identity:
                    confirmed_waypoint_positions.extend(iteration_waypoint_positions)
                    unconfirmed_waypoint_positions.extend(iteration_unconfirmed_waypoints)
                    for destination, (remaining, path) in iteration_pending_camp_routes.items():
                        retain_route(pending_camp_routes, destination, remaining, path)
                    for point in iteration_waypoint_positions:
                        destination = tuple(point[:2])
                        if destination in pending_camp_routes:
                            remaining, path = pending_camp_routes[destination]
                            retain_route(camp_routes, destination, remaining, path)
                    prepared_towns.update(iteration_prepared_towns)
                    if target is not None and candidate_descent_approaches:
                        descent_approaches.setdefault(target, []).extend(candidate_descent_approaches)
                    if target is not None and candidate_alternative is not None:
                        previous = alternative_approaches.get(target)
                        if previous is None or candidate_alternative[0] < previous[0]:
                            alternative_approaches[target] = candidate_alternative
                    if target is not None and candidate_glide_approaches:
                        glide_approaches.setdefault(target, []).extend(candidate_glide_approaches)
                    if target is not None and candidate_camp_approaches:
                        candidate = min(candidate_camp_approaches, key=lambda result: result[0])
                        previous = camp_approaches.get(target)
                        if previous is None or candidate[0] < previous[0]:
                            camp_approaches[target] = candidate
                    if target is not None and candidate_waypoints:
                        waypoints.setdefault(target, []).extend(candidate_waypoints)
                    for destination, (remaining, path) in iteration_town_routes.items():
                        retain_route(town_routes, destination, remaining, path)
                    for destination, (remaining, path) in iteration_return_routes.items():
                        retain_route(return_routes, destination, remaining, path)
                    for destination, (remaining, path) in iteration_camp_routes.items():
                        retain_route(camp_routes, destination, remaining, path)
    progress = sorted(targets.items(), key=lambda item: item[1])[:16]
    observed_paths = []
    for target, _ in progress:
        path = routes.get(target, (math.inf, []))[1]
        if target in return_routes:
            chunks = {}
            for point in (*path, *return_routes[target][1]):
                chunks.setdefault(native_chunk(point), point)
            path = list(chunks.values())[:MAX_OBSERVED_PATH_POINTS]
        if path:
            observed_paths.append((target, path))
    observed_town_paths = [(town, route) for town, (_, route) in sorted(
        town_routes.items(), key=lambda item: (item[1][0], item[0])
    ) if town not in targets]
    observed_paths.extend(observed_town_paths[:MAX_OBSERVED_PATHS - len(observed_paths)])
    existing_destinations = {*targets, *town_routes}
    observed_camp_paths = [(camp, route) for camp, (_, route) in sorted(
        camp_routes.items(), key=lambda item: (item[1][0], item[0])
    ) if camp not in existing_destinations]
    observed_paths.extend(observed_camp_paths[:MAX_OBSERVED_PATHS - len(observed_paths)])
    observed_surfaces = [(target, descent_surfaces[target][1] if target in descent_surfaces else surfaces[target][1])
                         for target, _ in progress if target in descent_surfaces or target in surfaces]
    observed_approaches = [(target, approaches[target][1]) for target, _ in progress if target in approaches]
    observed_alternative_approaches = [(target, alternative_approaches[target][1])
                                       for target, _ in progress if target in alternative_approaches]
    for target, _ in progress:
        remaining_slots = 16 - len(observed_alternative_approaches)
        if remaining_slots == 0:
            break
        reference_paths = [path for key, path in (*observed_approaches, *observed_alternative_approaches)
                           if key == target]
        for _, segments in sorted(glide_approaches.get(target, ()), key=lambda candidate: candidate[0]):
            if distinct_approach(segments[-1], reference_paths):
                observed_alternative_approaches.extend((target, path) for path in segments[-remaining_slots:])
                break
    observed_camp_approaches = [(target, camp_approaches[target][1])
                                for target, _ in progress if target in camp_approaches]
    observed_camp_approaches = observed_camp_approaches[:16 - len(observed_alternative_approaches)]
    observed_alternative_approaches.extend(observed_camp_approaches)
    observed_after_glide = [(target, path) for target, _ in observed_camp_approaches
                            for path in camp_approaches[target][5]]
    observed_alternative_approaches.extend(observed_after_glide[:16 - len(observed_alternative_approaches)])
    observed_ascent_glides = [(target, *camp_approaches[target][2]) for target, _ in observed_camp_approaches
                             if camp_approaches[target][2] is not None]
    observed_ascent_jumps = [(target, camp_approaches[target][3]) for target, _ in observed_camp_approaches
                            if camp_approaches[target][3]]
    observed_ascent_moves = [(target, camp_approaches[target][4]) for target, _ in observed_camp_approaches
                            if camp_approaches[target][4]]
    observed_descent_approaches = []
    for target, _ in progress:
        candidates = descent_approaches.get(target)
        if candidates:
            upper_floor = max(point[2] for _, point in candidates) - DESCENT_FLOOR_TOLERANCE
            _, point = min((candidate for candidate in candidates if candidate[1][2] >= upper_floor),
                           key=lambda candidate: candidate[0])
            observed_descent_approaches.append((target, point))
    observed_waypoints = []
    waypoint_targets = sorted(waypoints, key=lambda target: (targets.get(target, math.inf), target))
    for target in waypoint_targets[:MAX_OBSERVED_WAYPOINTS]:
        selected = []
        points = sorted(waypoints[target], key=lambda point: (-point[2], math.dist(point[:2], target)))
        for point in points:
            if all(math.dist(point, previous) >= WAYPOINT_SPACING for previous in selected):
                selected.append(point)
                if len(selected) == MAX_OBSERVED_WAYPOINTS:
                    break
        observed_waypoints.append((target, selected))
    return (positions, progress, observed_paths, observed_surfaces, observed_approaches,
            observed_descent_approaches, observed_waypoints, observed_alternative_approaches,
            observed_ascent_glides, observed_ascent_jumps, observed_ascent_moves,
            confirmed_waypoint_positions, prepared_towns)


def run(args):
    repo = Path(__file__).resolve().parents[2]
    folder = args.run_dir.resolve(strict=True)
    status = json.loads((folder / "status.json").read_text(encoding="utf-8"))
    if status["task"] != TASK or status["phase"] != "running":
        raise ValueError("The playthrough supervisor is not running")
    build = args.build.resolve(strict=True)
    target = "target-iteration" if args.iteration_build else "target"
    executable = (args.executable.resolve(strict=True) if args.executable
                  else build / target / "x86_64-pc-windows-msvc/release/veloren-agent-v11.exe")
    core = args.core_dll.resolve(strict=True)
    java = args.java.resolve(strict=True)
    classes = build / "route-recovery"
    taskpack = repo / "taskpacks/veloren/gamer-playthrough.json"
    module_class = classes / "org/ainative/strategy/modules/RouteRecovery.class"
    hashes = {"executable_sha256": digest(executable), "core_sha256": digest(core),
              "taskpack_sha256": digest(taskpack), "route_recovery_class_sha256": digest(module_class)}
    world = folder / "world"
    evidence = folder / "evidence"
    evidence.mkdir(exist_ok=True)
    active = evidence / "native-active"

    with active.open("x", encoding="ascii") as lock:
        lock.write(str(os.getpid()))
    try:
        manifest = folder / "seed.json"
        if manifest.exists():
            seed_data = json.loads(manifest.read_text(encoding="utf-8"))
            if seed_data.get("run_id") != status["run_id"]:
                raise ValueError("This world's seed belongs to another run")
        else:
            seed_data = {"run_id": status["run_id"], "seed": secrets.randbits(32)}
            write_json(manifest, seed_data)
        sequence = 1 + len(list(evidence.glob("iteration-*")))
        (hazards, target_progress, observed_paths, observed_surfaces, observed_approaches,
         observed_descent_approaches, observed_waypoints, observed_alternative_approaches,
         observed_ascent_glides, observed_ascent_jumps, observed_ascent_moves,
         confirmed_waypoints, prepared_towns) = (
            navigation_history(evidence, status["run_id"])
        )
        preparation_camps = []
        if args.prepare_bow_at is not None:
            for point in reversed(confirmed_waypoints):
                if all(math.dist(point, existing) >= WAYPOINT_SPACING for existing in preparation_camps):
                    preparation_camps.append(point)
                    if len(preparation_camps) == 64:
                        break
        iteration = evidence / f"iteration-{sequence:03}"
        iteration.mkdir()
        snapshot = iteration / "veloren-agent-v11.exe"
        shutil.copyfile(executable, snapshot)
        if digest(snapshot) != hashes["executable_sha256"]:
            raise ValueError("The native executable changed while taking its iteration snapshot")
        session = iteration / "session"
        resume = world.exists()
        before = world_digests(world, "before")
        write_json(iteration / "launch.json", {**seed_data, **hashes, "iteration": sequence,
                                               "resume": resume, "ticks": args.ticks, "wall_clock_rate": args.pace,
                                               "prepare_bow": args.prepare_bow or args.prepare_bow_at is not None,
                                               "prepare_bow_town": args.prepare_bow_at,
                                               "skip_town_restock": args.skip_town_restock})
        command = [str(snapshot), str(session), str(core), str(world),
                   str(seed_data["seed"]), str(args.ticks)]
        if resume:
            command.append("--resume")
        if args.prepare_bow_at is not None:
            command.extend(("--prepare-bow-at", *map(str, args.prepare_bow_at)))
        elif args.prepare_bow:
            command.append("--prepare-bow")
        if args.skip_town_restock:
            command.append("--skip-town-restock")
        if args.pace != 1:
            command.extend(("--pace", str(args.pace)))
        if hazards or target_progress or observed_waypoints:
            history = iteration / "hazards.json"
            write_json(history, {"run_id": status["run_id"], "positions": hazards,
                                 "target_progress": target_progress, "observed_paths": observed_paths,
                                 "observed_surfaces": observed_surfaces, "observed_approaches": observed_approaches,
                                 "observed_descent_approaches": observed_descent_approaches,
                                 "observed_waypoints": observed_waypoints,
                                 "observed_alternative_approaches": observed_alternative_approaches,
                                 "observed_ascent_glides": observed_ascent_glides,
                                 "observed_ascent_jumps": observed_ascent_jumps,
                                 "observed_ascent_moves": observed_ascent_moves,
                                 "preparation_camps": preparation_camps,
                                 "preparation_completed": args.prepare_bow_at is not None
                                 and tuple(args.prepare_bow_at) in prepared_towns})
            command.extend(("--hazards", str(history)))
        command.extend(("--route", str(java), str(classes), str(taskpack)))
        env = os.environ.copy()
        env[f"{TASK}_RUN_ID"] = status["run_id"]
        env["VELOREN_ASSETS"] = str(build / "upstream/assets")
        started = time.monotonic()
        with (iteration / "stdout.log").open("wb") as stdout, (iteration / "stderr.log").open("wb") as stderr:
            result = subprocess.run(command, cwd=build / "upstream", env=env, stdout=stdout, stderr=stderr)
        write_json(iteration / "exit.json", {"run_id": status["run_id"], "returncode": result.returncode,
                                             "elapsed_seconds": time.monotonic() - started,
                                             "core_sha256": hashes["core_sha256"], **before,
                                             **world_digests(world, "after")})
        print(f"{iteration.name}: Veloren exit code {result.returncode}", flush=True)
        return 0 if result.returncode == 0 else 1
    finally:
        active.unlink()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--run-dir", required=True, type=Path)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--iteration-build", action="store_true")
    parser.add_argument("--prepare-bow", action="store_true")
    parser.add_argument("--prepare-bow-at", type=float, nargs=2, metavar=("X", "Y"))
    parser.add_argument("--skip-town-restock", action="store_true")
    parser.add_argument("--executable", type=Path)
    parser.add_argument("--core-dll", required=True, type=Path)
    parser.add_argument("--java", required=True, type=Path)
    parser.add_argument("--ticks", required=True, type=int)
    parser.add_argument("--pace", type=int, default=1, choices=(1, 2, 3, 4, 5))
    args = parser.parse_args()
    if args.ticks < 0:
        parser.error("--ticks must be nonnegative")
    if args.prepare_bow_at is not None and not all(map(math.isfinite, args.prepare_bow_at)):
        parser.error("--prepare-bow-at requires finite map coordinates")
    return run(args)


if __name__ == "__main__":
    raise SystemExit(main())

use super::*;
use roles::Role;

#[derive(Clone, Copy)]
struct Pending {
    id: u64,
    dir: [f64; 3],
    origin: Actor,
    tick: u64,
    start: Instant,
}

pub fn run() -> Result<()> {
    let args = std::env::args().skip(1).collect::<Vec<_>>();
    if args.len() != 4 {
        return Err("expected stage folder core world-generation".into());
    }
    let stage = &args[0];
    let folder = PathBuf::from(&args[1]);
    let dll = PathBuf::from(&args[2]);
    let world: u64 = args[3].parse()?;
    let (warm, seconds) = match stage.as_str() {
        "prepare" => (0, 0),
        "baseline" | "performance" => (60, 1800),
        "soak" => (60, 28800),
        "faults" => (5, 30),
        _ => return Err("unknown stage".into()),
    };
    let epoch = Instant::now();
    let mut g = Game::connect(&folder, epoch)?;
    let ids = g.spawn(stage == "prepare")?;
    let homes: [Snapshot; N] = std::array::from_fn(|i| g.own(i).unwrap());
    let goal = [
        homes[0].position[0],
        homes[0].position[1] + 3.,
        homes[0].position[2],
    ];
    let mut gfx = visual::Graphics::new(
        &g.clients[0],
        &g.rt,
        &folder,
        world,
        false,
        false,
        Path::new(""),
    )?;
    gfx.require_terrain_for_capture();
    g.gfx = Some(gfx);
    admission::enter(&mut g, &folder, ids, goal)?;
    g.gfx.as_mut().unwrap().stop(); // Keep rendering after the startup GPU readback.
    let active = matches!(stage.as_str(), "performance" | "soak" | "faults");
    let mut roles = Vec::new();
    if active {
        for i in 0..N {
            roles.push(Role::open(i, &dll, world, &ids)?);
        }
    }
    let started = Instant::now();
    let begin_ns = epoch.elapsed().as_nanos() as u64;
    fs::write(
        folder.join("start.json"),
        serde_json::to_vec_pretty(&json!({
            "stage":stage,"world":world,"pid":std::process::id(),"ids":ids,"roles":NAMES,
            "begin_ns":begin_ns,"warm_seconds":warm,"measure_seconds":seconds,"agent":active,
            "model_requests":g.gfx.as_ref().unwrap().model_budget()["requests"]
        }))?,
    )?;
    let mut frames = BufWriter::new(File::create_new(folder.join("frames.csv"))?);
    let mut actions = BufWriter::new(File::create_new(folder.join("actions.csv"))?);
    writeln!(
        frames,
        "sequence,start_ns,end_ns,tick,agent_ns,query_ns,render_ns,rendered,pending"
    )?;
    writeln!(actions, "event,world,role,uid,id,tick,wall_ns,dx,dy,result")?;
    let mut pending: [Option<Pending>; N] = [None; N];
    let mut dirs = [[0.; 3]; N];
    let mut seq = 0u64;
    let mut id = 0u64;
    let mut last_tick = 0;
    let mut next = Duration::ZERO;
    let mut last_render = Instant::now();
    let mut last_truth = Instant::now();
    let mut prev_tick = 0;
    let limit = Duration::from_secs(warm + seconds);
    while started.elapsed() < limit || pending.iter().any(Option::is_some) {
        let frame = epoch.elapsed().as_nanos();
        let t = *g.truth.lock().unwrap();
        if t.tick != prev_tick {
            last_truth = Instant::now();
            prev_tick = t.tick;
        }
        if last_truth.elapsed().as_secs() > 10 {
            return Err("server heartbeat stopped".into());
        }
        for (i, (a, id)) in t.actors.iter().zip(ids).enumerate() {
            if a.uid != id {
                return Err(format!(
                    "{} missing from authority at tick {}, expected UID {id}, observed {}",
                    NAMES[i], t.tick, a.uid
                )
                .into());
            }
            if !a.alive {
                return Err(format!(
                    "{} died at authority tick {}, UID {id}; see native-health.jsonl",
                    NAMES[i], t.tick
                )
                .into());
            }
        }
        let q = Instant::now();
        let mut observations = Vec::with_capacity(N);
        for i in 0..N {
            observations.push(g.own(i).ok_or("client observation missing")?);
        }
        let party = g.clients[1]
            .group_members()
            .keys()
            .any(|u| u.0.get() == ids[0]);
        if !party {
            return Err("teammate left native party".into());
        }
        let query_ns = q.elapsed().as_nanos();
        let adapter_start = Instant::now();
        if last_tick != t.tick {
            for (i, role) in roles.iter_mut().enumerate() {
                role.observe(observations[i], &t, world, ids[0], party)?;
            }
            last_tick = t.tick;
        }
        for i in 0..N {
            if let Some(p) = pending[i] {
                let a = t.actors[i];
                let moved = (a.x - p.origin.x) * p.dir[0] + (a.y - p.origin.y) * p.dir[1] >= 0.15;
                let success =
                    t.tick >= p.tick + 3 && if p.dir == [0.; 3] { a.neutral } else { moved };
                if success || p.start.elapsed() >= Duration::from_millis(1500) {
                    if active {
                        roles[i].complete(&t, success)?;
                    }
                    writeln!(
                        actions,
                        "result,{world},{i},{},{},{},{},{},{},{}",
                        ids[i],
                        p.id,
                        t.tick,
                        epoch.elapsed().as_nanos(),
                        p.dir[0],
                        p.dir[1],
                        success as u8
                    )?;
                    dirs[i] = [0.; 3];
                    pending[i] = None;
                }
            }
        }
        if started.elapsed() >= next
            && started.elapsed() + readiness::BATCH_INTERVAL < limit
            && pending.iter().all(Option::is_none)
        {
            id += 1;
            next = started.elapsed() + readiness::BATCH_INTERVAL;
            for i in 0..N {
                let mut dir = [0.; 3];
                if id % 2 == 1 {
                    let angle =
                        (i as f64 + if id % 4 == 1 { 0. } else { 3. }) * std::f64::consts::TAU / 6.;
                    let dx = homes[i].position[0] + 2. * angle.cos() - observations[i].position[0];
                    let dy = homes[i].position[1] + 2. * angle.sin() - observations[i].position[1];
                    let len = dx.hypot(dy);
                    dir = if len > 0.01 {
                        [dx / len, dy / len, 0.]
                    } else {
                        [angle.cos(), angle.sin(), 0.]
                    };
                }
                if active {
                    roles[i].dispatch(i, id, dir, observations[i], &t, world, stage == "faults")?;
                }
                dirs[i] = dir;
                pending[i] = Some(Pending {
                    id,
                    dir,
                    origin: t.actors[i],
                    tick: t.tick,
                    start: Instant::now(),
                });
                writeln!(
                    actions,
                    "send,{world},{i},{},{id},{},{},{},{},",
                    ids[i],
                    t.tick,
                    epoch.elapsed().as_nanos(),
                    dir[0],
                    dir[1]
                )?;
                if stage == "faults" {
                    writeln!(
                        actions,
                        "duplicate_rejected,{world},{i},{},{id},{},{},{},{},",
                        ids[i],
                        t.tick,
                        epoch.elapsed().as_nanos(),
                        dir[0],
                        dir[1]
                    )?;
                    if i == 0 {
                        for event in ["world_rejected", "session_rejected"] {
                            writeln!(
                                actions,
                                "{event},{world},{i},{},{id},{},{},{},{},",
                                ids[i],
                                t.tick,
                                epoch.elapsed().as_nanos(),
                                dir[0],
                                dir[1]
                            )?;
                        }
                    }
                }
            }
        }
        let pending_count = pending.iter().flatten().count();
        let adapter_ns = adapter_start.elapsed().as_nanos();
        let conversion_ns = g.tick(&dirs)?;
        let agent_ns = if active {
            adapter_ns + conversion_ns
        } else {
            0
        };
        let render = Instant::now();
        let rendered = g.draw(goal)?;
        let render_ns = render.elapsed().as_nanos();
        if rendered {
            last_render = Instant::now();
        }
        if last_render.elapsed().as_secs() > 10 {
            return Err("render surface unavailable for 10s".into());
        }
        seq += 1;
        writeln!(
            frames,
            "{seq},{frame},{},{},{agent_ns},{query_ns},{render_ns},{},{pending_count}",
            epoch.elapsed().as_nanos(),
            t.tick,
            rendered as u8
        )?;
        if seq % 30 == 0 {
            frames.flush()?;
            actions.flush()?;
        }
    }
    frames.flush()?;
    actions.flush()?;
    let end_ns = epoch.elapsed().as_nanos();
    drop(roles);
    g.finish()?;
    fs::write(
        folder.join("finished.json"),
        serde_json::to_vec_pretty(&json!({
            "pid":std::process::id(),"stage":stage,"world":world,"end_ns":end_ns,"frames":seq,"batches":id,
            "pending":0,"native_closed":true
        }))?,
    )?;
    Ok(())
}

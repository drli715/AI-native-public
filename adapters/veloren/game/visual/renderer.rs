//! Actual Voxygen scene rendering and GPU readback; no judge/server data accepted.
use common::{comp, uid::Uid, vol::ReadVol};
use serde_json::{Value, json};
use specs::{Join, WorldExt};
use std::{
    cell::Cell,
    collections::HashSet,
    fs::{self, OpenOptions},
    io::{Cursor, Write},
    path::{Path, PathBuf},
    sync::mpsc,
    time::Duration,
};
use vek::{Vec2, Vec3, Vec4};
use veloren_client::Client;
use veloren_vision::{Class, Config, Frame, FrameId, Scene as ParsedScene, Worker, monotonic_ns};
use veloren_voxygen::{
    audio::AudioFrontend,
    scene::{Scene, SceneData, terrain::SpriteRenderContext},
    settings::Settings,
    window::{EventLoop, Window},
};
use winit::{
    event::{Event, WindowEvent},
    platform::pump_events::EventLoopExtPumpEvents,
};

type Result<T> = std::result::Result<T, Box<dyn std::error::Error>>;
#[derive(Clone)]
struct Visible {
    uid: u64,
    class: Option<Class>,
    bbox: [f64; 4],
    depth: f64,
    position: [f64; 3],
    render_position: [f64; 3],
    radius: f64,
    height: f64,
    alive: Option<bool>,
    health: Option<f64>,
    geometry_points: Vec<[f32; 3]>,
    geometry_source: &'static str,
}
struct Captured {
    id: FrameId,
    png: Vec<u8>,
    objects: Vec<Visible>,
    readback_ns: u64,
    previous_png: Option<Vec<u8>>,
}
pub struct Graphics {
    window: Window,
    event_loop: EventLoop,
    scene: Scene,
    audio: AudioFrontend,
    settings: Settings,
    folder: PathBuf,
    world: u64,
    sequence: u64,
    last_capture: u64,
    last_model_submit: u64,
    tx: mpsc::SyncSender<std::result::Result<Captured, String>>,
    rx: mpsc::Receiver<std::result::Result<Captured, String>>,
    capture_pending: bool,
    worker: Option<Worker>,
    context: Option<Captured>,
    selected: Vec<(u64, u64)>,
    visual: bool,
    closed: bool,
    closing: bool,
    armed: bool,
    completed_captures: u32,
    require_terrain: bool,
    scene_captured_ns: Option<u64>,
    previous_png: std::collections::VecDeque<Vec<u8>>,
    scope_uids: std::collections::BTreeSet<u64>,
    model_log: std::fs::File,
    last_gate: Cell<(u64, u64, u64, bool)>,
    gaze_hint: Cell<Option<([f64; 3], u64)>>,
    actor: u64,
    native_death: Cell<Option<(u64, f64, u64, u64, u64)>>,
}
impl Graphics {
    pub fn new(
        client: &Client,
        runtime: &tokio::runtime::Runtime,
        folder: &Path,
        world: u64,
        visual: bool,
        object_task: bool,
        credential_file: &Path,
    ) -> Result<Self> {
        server::native_agent_life::begin(world);
        let mut settings = Settings::default();
        settings.graphics.fullscreen.enabled = false;
        settings.graphics.window.size = [1280, 720];
        settings.graphics.window.maximised = false;
        settings.graphics.terrain_view_distance = 6;
        settings.graphics.entity_view_distance = 6;
        settings.graphics.exposure = 0.6;
        let (mut window, event_loop) =
            Window::new(&settings, runtime).map_err(|e| format!("native window: {e:?}"))?;
        let _ = window
            .window()
            .request_inner_size(winit::dpi::PhysicalSize::new(1280, 720));
        window.renderer_mut().on_resize(Vec2::new(1280, 720));
        let mut lazy = SpriteRenderContext::new(window.renderer_mut());
        let mut scene = Scene::new(window.renderer_mut(), &mut lazy, client, &settings);
        scene.camera_mut().set_fov_deg(70);
        scene.camera_mut().set_distance(7.0);
        let (tx, rx) = mpsc::sync_channel(1);
        let folder = folder.join("visual");
        fs::create_dir_all(folder.join("frames"))?;
        fs::create_dir_all(folder.join("inputs"))?;
        let model_log = OpenOptions::new()
            .create_new(true)
            .write(true)
            .open(folder.join("model.jsonl"))?;
        let worker = if visual && object_task {
            Some(Worker::new(
                Config {
                    max_requests: 16,
                    max_cost_micro_cny: 384_000,
                    ..Config::default()
                },
                Some(credential_file),
            )?)
        } else {
            None
        };
        Ok(Self {
            window,
            event_loop,
            scene,
            audio: AudioFrontend::no_audio(),
            settings,
            folder,
            world,
            sequence: 0,
            last_capture: 0,
            last_model_submit: 0,
            tx,
            rx,
            capture_pending: false,
            worker,
            context: None,
            selected: Vec::new(),
            visual,
            closed: false,
            closing: false,
            armed: false,
            completed_captures: 0,
            require_terrain: false,
            scene_captured_ns: None,
            previous_png: std::collections::VecDeque::new(),
            scope_uids: std::collections::BTreeSet::new(),
            model_log,
            last_gate: Cell::new((0, 0, 0, false)),
            gaze_hint: Cell::new(None),
            actor: 0,
            native_death: Cell::new(None),
        })
    }
    pub fn allows(&self, uid: u64) -> bool {
        let now = monotonic_ns();
        let source = self.selected.iter().find(|(selected, _)| *selected == uid);
        let allowed = (!self.visual && self.scope_uids.contains(&uid))
            || source.is_some_and(|(_, captured)| now.saturating_sub(*captured) <= 5_000_000_000);
        self.last_gate
            .set((uid, source.map_or(0, |p| p.1), now, allowed));
        allowed
    }
    pub fn stop(&mut self) {
        self.closing = true;
    }
    pub fn arm(&mut self) {
        self.armed = true;
    }
    pub fn observed_target_hint(&self, uid: u64, position: [f64; 3]) {
        if position.iter().all(|v| v.is_finite()) {
            self.gaze_hint.set(Some((position, monotonic_ns())));
            assert!(server::native_agent_life::grant(self.world,self.actor,uid,self.last_gate.get().1));
        }
    }
    // Separate native life subscription for a previously admitted target.
    // Missing subscription/receipt is unknown, including native entity removal.
    pub fn native_target_dead(&self, _client: &Client, uid: u64) -> bool {
        self.native_death.set(None);
        if let Some(receipt)=server::native_agent_life::read(self.world,self.actor,uid) {
            self.native_death.set(Some((uid,receipt.health,monotonic_ns(),
                receipt.grounded_captured_ns,receipt.sequence)));
            return true;
        }
        false
    }
    pub fn require_terrain_for_capture(&mut self) {
        self.require_terrain = true;
    }
    pub fn ready(&self) -> bool {
        self.window.renderer().pipeline_creation_status().is_none() && self.completed_captures > 0
    }
    pub fn needs_freshness_wait(&self) -> bool {
        self.visual
            && self
                .scene_captured_ns
                .is_none_or(|t| monotonic_ns().saturating_sub(t) > 5_000_000_000)
    }
    pub fn admission_metadata(&self) -> Value {
        let (uid, captured, checked, allowed) = self.last_gate.get();
        let native_life = self.native_death.get().map(|(uid, health, checked, grounded, sequence)|
            json!({"uid":uid,"dead":true,"health":health,"checked_ns":checked,
                "grounded_captured_ns":grounded,"receipt_sequence":sequence,
                "source":"authorized_native_death_subscription"}));
        json!({"mode":if self.visual {"visual"} else {"structured"},"world":self.world,
            "target_uid":uid,"source_captured_ns":captured,"checked_ns":checked,"allowed":allowed,
            "native_life":native_life})
    }
    pub fn model_budget(&self) -> Value {
        self.worker
            .as_ref()
            .map(|w| json!(w.budget()))
            .unwrap_or(json!({
            "requests":0,"reserved_micro_cny":0}))
    }
    pub fn draw(&mut self, client: &Client, goal: [f64; 3]) -> Result<()> {
        self.draw_counted(client, goal).map(|_| ())
    }
    /// True only when Voxygen actually acquired and rendered a surface frame.
    pub fn draw_counted(&mut self, client: &Client, goal: [f64; 3]) -> Result<bool> {
        let mut close = false;
        let mut resized = None;
        #[allow(deprecated)]
        self.event_loop
            .pump_events(Some(Duration::ZERO), |event, _| {
                if let Event::WindowEvent { event, .. } = event {
                    match event {
                        WindowEvent::CloseRequested => close = true,
                        WindowEvent::Resized(size) => resized = Some(size),
                        _ => {}
                    }
                }
            });
        self.closed |= close;
        if self.closed {
            return Err("native rendered window closed; case is incomplete".into());
        }
        if let Some(size) = resized {
            if size.width > 0 && size.height > 0 {
                if size.width != 1280 || size.height != 720 {
                    return Err("frozen1280x720viewport changed".into());
                }
                self.window
                    .renderer_mut()
                    .on_resize(Vec2::new(size.width, size.height));
                self.scene
                    .camera_mut()
                    .set_aspect_ratio(size.width as f32 / size.height as f32);
            }
        }
        let ecs = client.state().ecs();
        let Some(self_pos) = ecs
            .read_storage::<comp::Pos>()
            .get(client.entity())
            .copied()
        else {
            self.window.renderer().maintain();
            return Ok(false);
        };
        let actor = ecs
            .read_storage::<Uid>()
            .get(client.entity())
            .ok_or("client UID")?
            .0
            .get();
        self.actor=actor;
        self.receive(actor)?;
        let gaze = self.gaze_hint.get();
        let focus = gaze.map_or(goal, |g| g.0);
        let dx = focus[0] as f32 - self_pos.0.x;
        let dy = focus[1] as f32 - self_pos.0.y;
        let scan = gaze.map_or(0.0, |g| {
            if monotonic_ns().saturating_sub(g.1) > 5_000_000_000 {
                ((monotonic_ns().saturating_sub(g.1) as f64 / 1e9) * 0.5).sin() as f32 * 0.9
            } else {
                0.0
            }
        });
        self.scene.camera_mut().set_orientation_instant(Vec3::new(
            dx.atan2(dy) + 0.9 + scan,
            1.0,
            0.0,
        ));
        let targets = HashSet::new();
        let data = SceneData {
            client,
            state: client.state(),
            viewpoint_entity: client.entity(),
            mutable_viewpoint: true,
            target_entities: &targets,
            loaded_distance: client.loaded_distance(),
            terrain_view_distance: 6,
            entity_view_distance: 6,
            tick: client.get_tick(),
            gamma: self.settings.graphics.gamma,
            exposure: self.settings.graphics.exposure,
            ambiance: self.settings.graphics.ambiance,
            mouse_smoothing: false,
            sprite_render_distance: self.settings.graphics.sprite_render_distance as f32,
            particles_enabled: self.settings.graphics.particles_enabled,
            particles_chance: self.settings.graphics.particles_chance,
            weapon_trails_enabled: self.settings.graphics.weapon_trails_enabled,
            flashing_lights_enabled: self.settings.graphics.render_mode.flashing_lights_enabled,
            figure_lod_render_distance: self.settings.graphics.figure_lod_render_distance as f32,
            is_aiming: false,
            interpolated_time_of_day: self.scene.interpolated_time_of_day,
            wind_vel: self.scene.wind_vel,
        };
        self.scene.maintain(
            self.window.renderer_mut(),
            &mut self.audio,
            &data,
            client,
            &self.settings,
            false,
        );
        let now = monotonic_ns();
        if self.capture_pending && now.saturating_sub(self.last_capture) > 15_000_000_000 {
            return Err("native GPU readback deadline; no replacement sample".into());
        }
        if !self.closing
            && !self.capture_pending
            && self.window.renderer().pipeline_creation_status().is_none()
            && self.sequence < 512
            && (self.sequence == 0 || now.saturating_sub(self.last_capture) >= 250_000_000)
            && (!self.require_terrain || (self.sequence == 0 && self.scene.terrain().visible_chunk_count() > 0
                && self.scene.terrain().get(client.state().terrain().pos_key(self_pos.0.map(|v| v.floor() as i32))).is_some()))
        {
            self.sequence += 1;
            self.last_capture = now;
            let id = FrameId {
                world: self.world,
                actor,
                sequence: self.sequence,
                tick: client.get_tick(),
                captured_ns: now,
            };
            let camera = self.scene.camera();
            let deps = camera.dependents();
            let origin = camera.get_focus_pos().map(f32::trunc);
            let camera_pos = camera.get_pos_with_focus();
            let project = |p: Vec3<f32>| -> Option<[f64; 2]> {
                let p = deps.proj_mat * deps.view_mat * Vec4::from_point(p - origin);
                (p.w > 0.0).then(|| {
                    [
                        ((p.x / p.w + 1.0) * 500.0) as f64,
                        ((1.0 - p.y / p.w) * 500.0) as f64,
                    ]
                })
            };
            let positions = ecs.read_storage::<comp::Pos>();
            let bodies = ecs.read_storage::<comp::Body>();
            let uids = ecs.read_storage::<Uid>();
            let items = ecs.read_storage::<comp::PickupItem>();
            let scales = ecs.read_storage::<comp::Scale>();
            let healths = ecs.read_storage::<comp::Health>();
            let mut objects = Vec::new();
            let mut unknown_objects = Vec::new();
            for (entity, uid, pos) in (&ecs.entities(), &uids, &positions).join() {
                if (pos.0 - self_pos.0).magnitude() > 24.0 {
                    continue;
                }
                let class=if matches!(bodies.get(entity),
                    Some(comp::Body::QuadrupedSmall(body)) if body.species==comp::body::quadruped_small::Species::Rat) {
                    Some(Class::Rat)
                } else if items.get(entity).is_some_and(|item|matches!(item.item().item_definition_id(),
                    comp::item::ItemDefinitionId::Simple(id) if id.as_ref()=="common.items.food.apple")) {
                    Some(Class::AppleDrop)
                } else {None};
                let scale = scales.get(entity).map_or(1.0, |s| s.0);
                let height = bodies.get(entity).map_or(0.8, |b| b.height()) * scale;
                let radius = bodies.get(entity).map_or(0.5, |b| b.max_radius()) * scale;
                let render_pos = veloren_voxygen::native_agent_render_position(ecs, entity)
                    .map(Vec3::from)
                    .unwrap_or(pos.0);
                let (geometry_points, geometry_source) =
                    if matches!(bodies.get(entity), Some(comp::Body::Item(_))) {
                        let Some(points) = self.scene.figure_mgr().native_agent_item_corners(
                            ecs,
                            entity,
                            client.get_tick(),
                        ) else {
                            continue;
                        };
                        (points.to_vec(), "native_cached_item_mesh")
                    } else {
                        let mut points = Vec::with_capacity(8);
                        for x in [-radius, radius] {
                            for y in [-radius, radius] {
                                for z in [0.0, height] {
                                    let p = render_pos + Vec3::new(x, y, z);
                                    points.push([p.x, p.y, p.z]);
                                }
                            }
                        }
                        (points, "native_collision_envelope")
                    };
                let center = geometry_points
                    .iter()
                    .fold(Vec3::zero(), |sum, p| sum + Vec3::from(*p))
                    / 8.0;
                let visible = [camera_pos, self_pos.0 + Vec3::new(0.0, 0.0, 1.2)]
                    .iter()
                    .all(|from| {
                        matches!(
                            client
                                .state()
                                .terrain()
                                .ray(*from, center)
                                .until(|b| b.is_opaque())
                                .cast()
                                .1,
                            Ok(None)
                        )
                    });
                let mut bbox = [
                    f64::INFINITY,
                    f64::INFINITY,
                    f64::NEG_INFINITY,
                    f64::NEG_INFINITY,
                ];
                let mut count = 0;
                for point in &geometry_points {
                    if let Some(p) = project(Vec3::from(*point)) {
                        bbox[0] = bbox[0].min(p[0]);
                        bbox[1] = bbox[1].min(p[1]);
                        bbox[2] = bbox[2].max(p[0]);
                        bbox[3] = bbox[3].max(p[1]);
                        count += 1;
                    }
                }
                if count != 8
                    || bbox[2] <= 0.0
                    || bbox[3] <= 0.0
                    || bbox[0] >= 1000.0
                    || bbox[1] >= 1000.0
                {
                    continue;
                }
                for b in &mut bbox {
                    *b = b.clamp(0.0, 1000.0);
                }
                if !visible {
                    if class.is_some() {
                        if unknown_objects.len() >= 128 {
                            return Err("unknown-reference capacity".into());
                        }
                        unknown_objects.push(json!({"uid":uid.0.get(),"class":class,"bbox":bbox,
                            "expected":"unknown","reason":"native_camera_or_player_terrain_occlusion"}));
                    }
                    continue;
                }
                if objects.len() >= 128 {
                    return Err("authorized pixel-grounding capacity".into());
                }
                objects.push(Visible {
                    uid: uid.0.get(),
                    class,
                    bbox,
                    depth: (center - camera_pos).magnitude() as f64,
                    position: [pos.0.x as f64, pos.0.y as f64, pos.0.z as f64],
                    render_position: [
                        render_pos.x as f64,
                        render_pos.y as f64,
                        render_pos.z as f64,
                    ],
                    radius: radius as f64,
                    height: height as f64,
                    alive: healths.get(entity).map(|h| !h.is_dead),
                    health: healths.get(entity).map(|h| h.current() as f64),
                    geometry_points,
                    geometry_source,
                });
            }
            let metadata = json!({"frame":id,"permission":"NA_PLAYER","source":"native_voxygen_scene_gpu",
                "phase":if self.armed {"active"} else {"startup"},
                "native_resolution":[self.window.renderer().resolution().x,self.window.renderer().resolution().y],
                "meshed_terrain_chunks":self.scene.terrain().chunk_count(),
                "visible_terrain_chunks":self.scene.terrain().visible_chunk_count(),
                "self_position":[self_pos.0.x,self_pos.0.y,self_pos.0.z],
                "view":deps.view_mat.into_col_array(),"projection":deps.proj_mat.into_col_array(),
                "origin":[origin.x,origin.y,origin.z],"scene_hud":false,
                "parser_roi":[250,250,750,750],"parser_input":"current fixed center50percent Triangle crop; exact PNG retained under inputs; no state metadata",
                "unknown_objects":unknown_objects,
                "objects":objects.iter().map(|o|json!({"uid":o.uid,"class":o.class,"bbox":o.bbox,
                    "depth":o.depth,"position":o.position,"alive":o.alive,"health":o.health,
                    "render_position":o.render_position,"radius":o.radius,"height":o.height,
                    "geometry_points":o.geometry_points,"geometry_source":o.geometry_source,
                    "visibility":"client_camera_and_player_terrain_LOS"})).collect::<Vec<_>>()});
            let folder = self.folder.clone();
            let tx = self.tx.clone();
            self.capture_pending = true;
            self.window.renderer_mut().create_screenshot(move |image| {
                let outcome = (|| -> Result<Captured> {
                    let image = image.map_err(|_| "native GPU screenshot failed")?;
                    let readback_ns = monotonic_ns().saturating_sub(id.captured_ns);
                    let image = image::imageops::resize(
                        &image,
                        1280,
                        720,
                        image::imageops::FilterType::Triangle,
                    );
                    let mut png = Cursor::new(Vec::new());
                    image::DynamicImage::ImageRgb8(image.clone())
                        .write_to(&mut png, image::ImageFormat::Png)?;
                    let png = png.into_inner();
                    veloren_vision::validate_png(&png)
                        .map_err(|e| format!("PNG admission: {e:?}"))?;
                    let stem = format!("{:06}", id.sequence);
                    OpenOptions::new()
                        .create_new(true)
                        .write(true)
                        .open(folder.join("frames").join(format!("{stem}.png")))?
                        .write_all(&png)?;
                    let crop = image::imageops::crop_imm(&image, 320, 180, 640, 360).to_image();
                    let crop = image::imageops::resize(
                        &crop,
                        1280,
                        720,
                        image::imageops::FilterType::Triangle,
                    );
                    let mut encoded = Cursor::new(Vec::new());
                    image::DynamicImage::ImageRgb8(crop)
                        .write_to(&mut encoded, image::ImageFormat::Png)?;
                    let parser_png = encoded.into_inner();
                    OpenOptions::new().create_new(true).write(true)
                        .open(folder.join("inputs").join(format!("{stem}.png")))?
                        .write_all(&parser_png)?;
                    let mut metadata = metadata;
                    metadata["gpu_readback_ns"] = json!(readback_ns);
                    OpenOptions::new()
                        .create_new(true)
                        .write(true)
                        .open(folder.join("frames").join(format!("{stem}.json")))?
                        .write_all(&serde_json::to_vec(&metadata)?)?;
                    Ok(Captured {
                        id,
                        png: parser_png,
                        objects,
                        readback_ns,
                        previous_png: None,
                    })
                })();
                match outcome {
                    Ok(frame) => {
                        let _ = tx.try_send(Ok(frame));
                    }
                    Err(error) => {
                        let message = error.to_string();
                        let _ = fs::write(
                            folder.join(format!("capture-error-{}.txt", id.sequence)),
                            &message,
                        );
                        let _ = tx.try_send(Err(message));
                    }
                }
            });
        }
        let mut rendered = false;
        if let Some(mut drawer) = self
            .window
            .renderer_mut()
            .start_recording_frame(self.scene.global_bind_group())
            .map_err(|e| format!("native render: {e:?}"))?
        {
            self.scene.render(
                &mut drawer,
                client.state(),
                client.entity(),
                client.get_tick(),
                &data,
            );
            if let Some(mut pass) = drawer.volumetric_pass() {
                pass.draw_clouds();
            }
            if let Some(mut pass) = drawer.transparent_pass() {
                if let Some(mut trails) = pass.draw_trails() {
                    self.scene.trail_mgr().render(&mut trails, &data);
                }
            }
            drawer.run_bloom_passes();
            let mut pass = drawer.third_pass();
            pass.draw_postprocess();
            rendered = true;
        }
        self.window.renderer().maintain();
        Ok(rendered)
    }
    fn receive(&mut self, actor: u64) -> Result<()> {
        if let Some(worker) = &mut self.worker {
            if let Some(proposal) = worker
                .poll(self.world, actor)
                .map_err(|e| format!("vision poll: {e:?}"))?
            {
                self.selected.clear();
                self.scene_captured_ns = None;
                let context = self.context.take().ok_or("vision source context missing")?;
                if context.id != proposal.frame {
                    return Err("vision source-frame mismatch".into());
                }
                let result = match &proposal.result {
                    Ok((scene, usage)) => {
                        self.scene_captured_ns = Some(context.id.captured_ns);
                        let raw_scene = scene;
                        let mut scene = scene.clone();
                        let own = context
                            .objects
                            .iter()
                            .find(|o| o.uid == context.id.actor)
                            .map(|o| o.bbox);
                        let self_filter_count = veloren_vision::apply_self_context(&mut scene, own);
                        self.selected = ground(&scene, &context)
                            .into_iter()
                            .map(|uid| (uid, context.id.captured_ns))
                            .collect();
                        json!({"scene":scene,"raw_scene":raw_scene,"self_filter_count":self_filter_count,"usage":usage,"selected_uids":self.selected.iter().map(|p|p.0).collect::<Vec<_>>()})
                    }
                    Err(e) => json!({"error":format!("{e:?}")}),
                };
                writeln!(
                    self.model_log,
                    "{}",
                    json!({"frame":proposal.frame,
                    "inference_ns":proposal.inference_ns,"frame_age_ns":monotonic_ns().saturating_sub(proposal.frame.captured_ns),
                    "readback_ns":context.readback_ns,"result":result,"budget":worker.budget()})
                )?;
                self.model_log.flush()?;
            }
        }
        if let Ok(frame) = self.rx.try_recv() {
            self.capture_pending = false;
            let mut frame = frame.map_err(|e| format!("native capture: {e}"))?;
            self.completed_captures += 1;
            self.scope_uids = frame
                .objects
                .iter()
                .filter(|o| {
                    let b = o.bbox;
                    let area = (b[2] - b[0]) * (b[3] - b[1]);
                    let clipped = (b[2].min(750.0) - b[0].max(250.0)).max(0.0)
                        * (b[3].min(750.0) - b[1].max(250.0)).max(0.0);
                    area > 0.0 && clipped / area >= 0.8
                })
                .map(|o| o.uid)
                .collect();
            frame.previous_png = self
                .previous_png
                .front()
                .filter(|_| self.previous_png.len() == 4)
                .cloned();
            if self.previous_png.len() == 4 {
                self.previous_png.pop_front();
            }
            self.previous_png.push_back(frame.png.clone());
            if let Some(worker) = &mut self.worker {
                if self.armed && !self.closing && self.context.is_none()
                    && monotonic_ns().saturating_sub(self.last_model_submit)>=2_000_000_000 {
                    match worker.submit(Frame {
                        id: frame.id,
                        png: frame.png.clone(),
                        previous_png: frame.previous_png.clone(),
                    }) {
                        Ok(()) => {
                            self.last_model_submit=monotonic_ns();
                            self.context = Some(frame);
                        }
                        Err(error) => {
                            writeln!(
                                self.model_log,
                                "{}",
                                json!({"frame":frame.id,
                            "submit_error":format!("{error:?}"),"budget":worker.budget()})
                            )?;
                        }
                    }
                }
            }
        }
        Ok(())
    }
}
impl Drop for Graphics {
    fn drop(&mut self) {
        self.closing = true;
        let deadline = std::time::Instant::now() + Duration::from_secs(16);
        while (self.capture_pending || self.context.is_some())
            && std::time::Instant::now() < deadline
        {
            self.window.renderer().maintain();
            let actor = self.context.as_ref().map_or(0, |c| c.id.actor);
            if let Err(error) = self.receive(actor) {
                let _ = writeln!(
                    self.model_log,
                    "{}",
                    json!({"shutdown_error":error.to_string()})
                );
                break;
            }
            std::thread::sleep(Duration::from_millis(1));
        }
        let budget = self.model_budget();
        let _ = writeln!(self.model_log, "{}", json!({"final_budget":budget}));
        let _ = self.model_log.flush();
    }
}
fn ground(scene: &ParsedScene, frame: &Captured) -> Vec<u64> {
    let mut candidates = Vec::new();
    for object in &scene.objects {
        if object.score < 0.65 {
            continue;
        }
        // Native screen picking is applied only AFTER image classification. The model receives no boxes/UIDs.
        let mut votes = std::collections::BTreeMap::new();
        for fx in [0.25, 0.5, 0.75] {
            for fy in [0.25, 0.5, 0.75] {
                let x = object.bbox[0] + fx * (object.bbox[2] - object.bbox[0]);
                let y = object.bbox[1] + fy * (object.bbox[3] - object.bbox[1]);
                let nearest = frame
                    .objects
                    .iter()
                    .filter(|o| {
                        x >= o.bbox[0] && x <= o.bbox[2] && y >= o.bbox[1] && y <= o.bbox[3]
                    })
                    .min_by(|a, b| a.depth.total_cmp(&b.depth));
                if let Some(hit) = nearest {
                    *votes.entry(hit.uid).or_insert(0u32) += 1;
                }
            }
        }
        if let Some((uid, _)) = votes
            .into_iter()
            .max_by_key(|(uid, count)| (*count, std::cmp::Reverse(*uid)))
        {
            if frame
                .objects
                .iter()
                .any(|hit| hit.uid == uid && hit.class == Some(object.class))
            {
                candidates.push((object.score, uid));
            }
        }
    }
    candidates.sort_by(|a, b| b.0.total_cmp(&a.0));
    let mut result = Vec::new();
    for (_, uid) in candidates {
        if !result.contains(&uid) {
            result.push(uid);
        }
    }
    result
}

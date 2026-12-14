//! Bounded, asynchronous image-only scene proposals. No game/core pointers or truth input.
#[path = "http_curl.rs"]
mod http;

use serde::{Deserialize, Serialize};
use std::{
    fs,
    path::Path,
    sync::{OnceLock, mpsc},
    thread,
    time::Instant,
};

pub const MAX_IMAGE_BYTES: usize = 4 * 1024 * 1024;
pub const MAX_RESPONSE_BYTES: usize = 16384;
pub const MAX_OBJECTS: usize = 8;
pub const MODEL: &str = "qwen3.8-flash";
const PROMPT: &str = "Inspect this CURRENT top-down cropped Veloren voxel-game image. Detect only these two classes anywhere in the image. RAT: a small tan/gray/brown rodent-shaped voxel creature, pointed snout, paired ears and a long thin pale/pink tail when exposed. Its blocky fur can look ridged or spiky; do not reject that recognizable rodent merely for its voxel texture or a hidden tail tip. APPLE_DROP: a separate red/orange apple item lying on the ground, usually with a short brown stem and green leaf. The humanoid player, clothes, boots, weapons, helmets, bags, foliage and the larger green shelled tortoise are NOT targets. Inspect beside and around the player as well as open floor. Tight boxes should include the recognized object's visible body and visible tail/stem. Never invent a fully hidden object. Visibility visible means the main body is clearly recognizable; partial means its main body is materially covered or cut off; unknown if unresolved. Life/death/health are not observable and must not be inferred. ONLY JSON, max8objects: {\"objects\":[{\"class\":\"rat\",\"bbox\":[100,200,150,250],\"score\":0.95,\"visibility\":\"visible\"}]}. Classes rat/apple_drop; normalized0..1000 boxes; scores0..1. Empty objects only when neither target is visually recognizable. No state, health, IDs, world coordinates or explanations.";

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Error {
    Busy,
    Capacity,
    InvalidFrame,
    InvalidScene,
    Credentials,
    Transport,
    TransportConfig,
    HttpStatus(u16),
    ResponseLimit,
    Timeout,
    Expired,
    Foreign,
    OutOfOrder,
    Closed,
}

pub type Result<T> = std::result::Result<T, Error>;

impl std::fmt::Display for Error {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{self:?}")
    }
}
impl std::error::Error for Error {}

pub fn monotonic_ns() -> u64 {
    static EPOCH: OnceLock<Instant> = OnceLock::new();
    EPOCH
        .get_or_init(Instant::now)
        .elapsed()
        .as_nanos()
        .min(u64::MAX as u128) as u64
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct FrameId {
    pub world: u64,
    pub actor: u64,
    pub sequence: u64,
    pub tick: u64,
    pub captured_ns: u64,
}

pub struct Frame {
    pub id: FrameId,
    pub png: Vec<u8>,
    pub previous_png: Option<Vec<u8>>,
}

impl Frame {
    pub fn validate(&self, now: u64, max_age_ns: u64) -> Result<()> {
        if self.id.world == 0
            || self.id.actor == 0
            || self.id.sequence == 0
            || self.id.tick == 0
            || self.id.captured_ns > now
        {
            return Err(Error::InvalidFrame);
        }
        if now - self.id.captured_ns > max_age_ns {
            return Err(Error::Expired);
        }
        validate_png(&self.png)?;
        if let Some(previous) = &self.previous_png {
            validate_png(previous)?;
        }
        Ok(())
    }
}

fn crc32(bytes: &[u8]) -> u32 {
    let mut crc = !0u32;
    for byte in bytes {
        crc ^= *byte as u32;
        for _ in 0..8 {
            crc = (crc >> 1) ^ (0xedb88320u32 & 0u32.wrapping_sub(crc & 1));
        }
    }
    !crc
}

/// Reject metadata chunks: filenames, EXIF and text must never enter a request.
pub fn validate_png(bytes: &[u8]) -> Result<()> {
    if bytes.len() < 57 || bytes.len() > MAX_IMAGE_BYTES || &bytes[..8] != b"\x89PNG\r\n\x1a\n" {
        return Err(Error::InvalidFrame);
    }
    let mut at = 8usize;
    let mut header = false;
    let mut image = false;
    let mut end = false;
    while at < bytes.len() {
        if bytes.len() - at < 12 || end {
            return Err(Error::InvalidFrame);
        }
        let length = u32::from_be_bytes(bytes[at..at + 4].try_into().unwrap()) as usize;
        let last = at
            .checked_add(length)
            .and_then(|n| n.checked_add(12))
            .filter(|n| *n <= bytes.len())
            .ok_or(Error::InvalidFrame)?;
        let kind = &bytes[at + 4..at + 8];
        let data = &bytes[at + 8..last - 4];
        let expected = u32::from_be_bytes(bytes[last - 4..last].try_into().unwrap());
        if crc32(&bytes[at + 4..last - 4]) != expected {
            return Err(Error::InvalidFrame);
        }
        match kind {
            b"IHDR" if at == 8 && !header && length == 13 => {
                let width = u32::from_be_bytes(data[0..4].try_into().unwrap());
                let height = u32::from_be_bytes(data[4..8].try_into().unwrap());
                if width != 1280
                    || height != 720
                    || data[8] != 8
                    || !matches!(data[9], 2 | 6)
                    || data[10..13] != [0, 0, 0]
                {
                    return Err(Error::InvalidFrame);
                }
                header = true;
            }
            b"IDAT" if header && length > 0 => image = true,
            b"IEND" if header && image && length == 0 => end = true,
            _ => return Err(Error::InvalidFrame),
        }
        at = last;
    }
    if end {
        Ok(())
    } else {
        Err(Error::InvalidFrame)
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum Class {
    Rat,
    AppleDrop,
}
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum State {
    Unknown,
    Alive,
    Dead,
}
impl Default for State {
    fn default() -> Self {
        Self::Unknown
    }
}
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize, Default)]
#[serde(rename_all = "snake_case")]
pub enum Visibility {
    Visible,
    Partial,
    #[default]
    Unknown,
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Object {
    #[serde(rename = "class", alias = "label")]
    pub class: Class,
    #[serde(alias = "bbox_2d")]
    pub bbox: [f64; 4],
    #[serde(alias = "confidence")]
    pub score: f64,
    #[serde(default)]
    pub state: State,
    #[serde(default)]
    pub health_ratio: Option<f64>,
    #[serde(default)]
    pub visibility: Visibility,
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Scene {
    pub objects: Vec<Object>,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct WireScene {
    objects: Vec<Object>,
    #[serde(rename = "imageWidth", default)]
    image_width: Option<u32>,
    #[serde(rename = "imageHeight", default)]
    image_height: Option<u32>,
    #[serde(default)]
    image_quality: Option<WireImageQuality>,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct WireImageQuality {
    blur: f64,
    brightness: f64,
}

/// Known-self proprioception only. Never consumes target labels, IDs, or judge state.
pub fn apply_self_context(scene: &mut Scene, self_bbox: Option<[f64; 4]>) -> usize {
    let Some(s) = self_bbox else { return 0 };
    if !s.iter().all(|v| v.is_finite()) || s[0] >= s[2] || s[1] >= s[3] {
        return 0;
    }
    let before = scene.objects.len();
    let own_area = (s[2] - s[0]) * (s[3] - s[1]);
    scene.objects.retain(|o| {
        let b = o.bbox;
        let area = (b[2] - b[0]) * (b[3] - b[1]);
        let overlap =
            (b[2].min(s[2]) - b[0].max(s[0])).max(0.0) * (b[3].min(s[3]) - b[1].max(s[1])).max(0.0);
        let fraction = overlap / area;
        let centre_inside = own_point_inside(s, [(b[0] + b[2]) * 0.5, (b[1] + b[3]) * 0.5]);
        !(match o.class {
            Class::Rat => centre_inside || (fraction >= 0.85 && area / own_area >= 0.2),
            Class::AppleDrop => fraction >= 0.5,
        })
    });
    before - scene.objects.len()
}

fn own_point_inside(bounds: [f64; 4], point: [f64; 2]) -> bool {
    bounds[0] <= point[0] && point[0] <= bounds[2] && bounds[1] <= point[1] && point[1] <= bounds[3]
}

pub fn parse_scene(text: &str) -> Result<Scene> {
    if text.len() > MAX_RESPONSE_BYTES {
        return Err(Error::ResponseLimit);
    }
    let wrapped;
    let normalized = if text.trim_start().starts_with('[') {
        wrapped = format!("{{\"objects\":{text}}}");
        wrapped.as_str()
    } else {
        text
    };
    let wire: WireScene = serde_json::from_str(normalized).map_err(|_| Error::InvalidScene)?;
    if wire.image_width.is_some_and(|v| v != 1280) || wire.image_height.is_some_and(|v| v != 720) {
        return Err(Error::InvalidScene);
    }
    if wire.image_quality.is_some_and(|q| {
        !q.blur.is_finite()
            || !q.brightness.is_finite()
            || !(0.0..=1.0).contains(&q.blur)
            || !(0.0..=1.0).contains(&q.brightness)
    }) {
        return Err(Error::InvalidScene);
    }
    let scene = Scene {
        objects: wire.objects,
    };
    if scene.objects.len() > MAX_OBJECTS {
        return Err(Error::Capacity);
    }
    for object in &scene.objects {
        let b = object.bbox;
        if !b
            .iter()
            .all(|x| x.is_finite() && (0.0..=1000.0).contains(x))
            || b[0] >= b[2]
            || b[1] >= b[3]
            || !object.score.is_finite()
            || !(0.0..=1.0).contains(&object.score)
            || object
                .health_ratio
                .is_some_and(|v| !v.is_finite() || !(0.0..=1.0).contains(&v))
            || (object.state == State::Unknown && object.health_ratio.is_some())
            || (object.state == State::Dead && object.health_ratio.is_some_and(|v| v != 0.0))
        {
            return Err(Error::InvalidScene);
        }
    }
    Ok(scene)
}

#[derive(Clone, Copy, Debug)]
pub struct Config {
    pub max_requests: u32,
    pub max_cost_micro_cny: u64,
    pub reservation_micro_cny: u64,
    pub max_age_ns: u64,
    pub timeout_ms: u32,
}
impl Default for Config {
    fn default() -> Self {
        Self {
            max_requests: 1024,
            max_cost_micro_cny: 25_000_000,
            reservation_micro_cny: 24_000,
            max_age_ns: 5_000_000_000,
            timeout_ms: 15000,
        }
    }
}
impl Config {
    pub fn validate(self) -> Result<Self> {
        if self.max_requests == 0
            || self.max_requests > 1024
            || self.max_cost_micro_cny == 0
            || self.max_cost_micro_cny > 25_000_000
            || self.reservation_micro_cny < 24_000
            || self.max_age_ns == 0
            || self.max_age_ns > 5_000_000_000
            || !(100..=15000).contains(&self.timeout_ms)
        {
            Err(Error::Capacity)
        } else {
            Ok(self)
        }
    }
}

pub(crate) struct Secret(String);
impl Secret {
    pub(crate) fn value(&self) -> &str {
        &self.0
    }
    fn load(path: Option<&Path>) -> Result<Self> {
        let validate = |value: String| {
            if (8..=256).contains(&value.len()) && value.bytes().all(|b| b > 32 && b < 127) {
                Ok(Self(value))
            } else {
                Err(Error::Credentials)
            }
        };
        for name in ["QWEN_API_KEY", "DASHSCOPE_API_KEY"] {
            if let Ok(value) = std::env::var(name) {
                return validate(value);
            }
        }
        let path = path
            .filter(|p| p.is_absolute() && p.file_name().is_some_and(|n| n == ".env"))
            .ok_or(Error::Credentials)?;
        if fs::metadata(path).map_err(|_| Error::Credentials)?.len() > 16384 {
            return Err(Error::Credentials);
        }
        let data = Self(fs::read_to_string(path).map_err(|_| Error::Credentials)?);
        let mut alternate = None;
        for line in data
            .value()
            .trim_start_matches('\u{feff}')
            .lines()
            .take(128)
        {
            let Some((name, value)) = line.split_once('=') else {
                continue;
            };
            let value = value.trim().trim_matches(['\'', '"']);
            if name.trim() == "QWEN_API_KEY" {
                return validate(value.to_owned());
            }
            if name.trim() == "DASHSCOPE_API_KEY" {
                alternate = Some(value.to_owned());
            }
        }
        alternate.ok_or(Error::Credentials).and_then(validate)
    }
}
impl Drop for Secret {
    fn drop(&mut self) {
        // Secret buffers are never Debug/Serialize and are wiped before deallocation.
        unsafe {
            for byte in self.0.as_bytes_mut() {
                std::ptr::write_volatile(byte, 0);
            }
        }
    }
}

fn base64(bytes: &[u8]) -> String {
    const ABC: &[u8] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let mut out = String::with_capacity(bytes.len().div_ceil(3) * 4);
    for b in bytes.chunks(3) {
        let v = ((b[0] as u32) << 16)
            | ((b.get(1).copied().unwrap_or(0) as u32) << 8)
            | b.get(2).copied().unwrap_or(0) as u32;
        for shift in [18, 12] {
            out.push(ABC[((v >> shift) & 63) as usize] as char);
        }
        out.push(if b.len() > 1 {
            ABC[((v >> 6) & 63) as usize] as char
        } else {
            '='
        });
        out.push(if b.len() > 2 {
            ABC[(v & 63) as usize] as char
        } else {
            '='
        });
    }
    out
}
pub fn image_request(frame: &Frame) -> Result<Vec<u8>> {
    validate_png(&frame.png)?;
    let mut pictures = vec![
        serde_json::json!({"type":"text","text":"Report only visible target objects in this CURRENT game image. Coordinates0..1000 within this image. Vital state is not observable."}),
    ];
    pictures.push(serde_json::json!({"type":"image_url","image_url":{"url":format!("data:image/png;base64,{}",base64(&frame.png))}}));
    serde_json::to_vec(&serde_json::json!({
        "model": MODEL, "temperature":0, "max_tokens":768, "enable_thinking":false,
        "response_format":{"type":"json_object"},
        "messages":[{"role":"system","content":format!("{PROMPT} Output exactly one root key: objects. Do not add image dimensions, image_quality, captions, notes or metadata. If no target is recognizable, output exactly {{\"objects\":[]}}.")},
        {"role":"user","content":pictures}]
    }))
    .map_err(|_| Error::InvalidFrame)
}

#[derive(Clone, Debug, Serialize)]
pub struct Usage {
    pub input_tokens: u64,
    pub output_tokens: u64,
    pub estimated_micro_cny: u64,
}
pub(crate) fn parse_reply(bytes: &[u8]) -> Result<(Scene, Usage)> {
    if bytes.len() > MAX_RESPONSE_BYTES {
        return Err(Error::ResponseLimit);
    }
    let value: serde_json::Value =
        serde_json::from_slice(bytes).map_err(|_| Error::InvalidScene)?;
    let choices = value["choices"]
        .as_array()
        .filter(|c| c.len() == 1)
        .ok_or(Error::InvalidScene)?;
    if choices[0]["finish_reason"] != "stop" {
        return Err(Error::InvalidScene);
    }
    let mut scene = parse_scene(
        choices[0]["message"]["content"]
            .as_str()
            .ok_or(Error::InvalidScene)?,
    )?;
    scene.objects.retain(|o| {
        // A box cut by the crop edge cannot establish the whole object's
        // location/identity. Preserve uncertainty rather than extrapolating.
        if o.bbox[0] <= 0.0 || o.bbox[1] <= 0.0 || o.bbox[2] >= 1000.0 || o.bbox[3] >= 1000.0 {
            return false;
        }
        let w = (o.bbox[2] - o.bbox[0]) * 1.28;
        let h = (o.bbox[3] - o.bbox[1]) * 0.72;
        match o.class {
            Class::Rat => (24.0..=360.0).contains(&w) && (8.0..=360.0).contains(&h) && h / w <= 2.0,
            Class::AppleDrop => {
                (6.0..=150.0).contains(&w) && (6.0..=200.0).contains(&h) && h / w <= 2.0
            }
        }
    });
    for object in &mut scene.objects {
        object.state = State::Unknown;
        object.health_ratio = None;
        for value in &mut object.bbox {
            *value = 250.0 + *value * 0.5;
        }
    }
    let input = value["usage"]["prompt_tokens"]
        .as_u64()
        .filter(|v| *v <= 100_000)
        .ok_or(Error::InvalidScene)?;
    let output = value["usage"]["completion_tokens"]
        .as_u64()
        .filter(|v| *v <= 768)
        .ok_or(Error::InvalidScene)?;
    Ok((
        scene,
        Usage {
            input_tokens: input,
            output_tokens: output,
            estimated_micro_cny: input * 3 + output * 12,
        },
    ))
}

pub struct Proposal {
    pub frame: FrameId,
    pub result: Result<(Scene, Usage)>,
    pub inference_ns: u64,
}
#[derive(Clone, Copy, Debug, Serialize)]
pub struct Budget {
    pub requests: u32,
    pub reserved_micro_cny: u64,
}

pub struct Worker {
    tx: Option<mpsc::SyncSender<Frame>>,
    rx: mpsc::Receiver<Proposal>,
    thread: Option<thread::JoinHandle<()>>,
    config: Config,
    pending: bool,
    last_sequence: u64,
    budget: Budget,
}
impl Worker {
    pub fn new(config: Config, credential_file: Option<&Path>) -> Result<Self> {
        let secret = Secret::load(credential_file)?;
        http::validate_configuration()?;
        Self::with_transport(config, move |body, timeout| {
            let reply = http::post(secret.value(), body, timeout)?;
            // Opt-in development diagnostics: model content/finish/usage only,
            // never request headers, input, game state or credentials.
            if parse_reply(&reply).is_err() {
                if let Some(directory) = std::env::var_os("VV_VISION_REPLY_DIAGNOSTICS") {
                    let directory = std::path::PathBuf::from(directory);
                    if directory.is_absolute() && directory.is_dir() {
                        if let Ok(value) = serde_json::from_slice::<serde_json::Value>(&reply) {
                            let choice = &value["choices"][0];
                            let content = choice["message"]["content"].as_str().map(|text| {
                                if text.contains(secret.value()) {
                                    "[redacted]"
                                } else {
                                    text
                                }
                            });
                            let diagnostic = serde_json::json!({"finish_reason":choice["finish_reason"],
                                "content":content,"usage":value["usage"]});
                            if let Ok(bytes) = serde_json::to_vec(&diagnostic) {
                                use std::io::Write;
                                if let Ok(mut file) = fs::OpenOptions::new()
                                    .create_new(true)
                                    .write(true)
                                    .open(directory.join(format!("reply-{}.json", monotonic_ns())))
                                {
                                    let _ = file.write_all(&bytes);
                                }
                            }
                        }
                    }
                }
            }
            Ok(reply)
        })
    }
    fn with_transport<F>(config: Config, transport: F) -> Result<Self>
    where
        F: Fn(&[u8], u32) -> Result<Vec<u8>> + Send + 'static,
    {
        let config = config.validate()?;
        let (tx, requests) = mpsc::sync_channel::<Frame>(1);
        let (results, rx) = mpsc::sync_channel(1);
        let thread = thread::Builder::new()
            .name("veloren-vision".into())
            .spawn(move || {
                while let Ok(frame) = requests.recv() {
                    let start = monotonic_ns();
                    let result = frame
                        .validate(start, config.max_age_ns)
                        .and_then(|_| image_request(&frame))
                        .and_then(|body| transport(&body, config.timeout_ms))
                        .and_then(|body| parse_reply(&body));
                    let proposal = Proposal {
                        frame: frame.id,
                        result,
                        inference_ns: monotonic_ns().saturating_sub(start),
                    };
                    if results.send(proposal).is_err() {
                        break;
                    }
                }
            })
            .map_err(|_| Error::Closed)?;
        Ok(Self {
            tx: Some(tx),
            rx,
            thread: Some(thread),
            config,
            pending: false,
            last_sequence: 0,
            budget: Budget {
                requests: 0,
                reserved_micro_cny: 0,
            },
        })
    }
    pub fn budget(&self) -> Budget {
        self.budget
    }
    pub fn submit(&mut self, frame: Frame) -> Result<()> {
        frame.validate(monotonic_ns(), self.config.max_age_ns)?;
        if self.pending {
            return Err(Error::Busy);
        }
        if frame.id.sequence <= self.last_sequence {
            return Err(Error::OutOfOrder);
        }
        if self.budget.requests >= self.config.max_requests
            || self
                .budget
                .reserved_micro_cny
                .saturating_add(self.config.reservation_micro_cny)
                > self.config.max_cost_micro_cny
        {
            return Err(Error::Capacity);
        }
        let sequence = frame.id.sequence;
        self.tx
            .as_ref()
            .ok_or(Error::Closed)?
            .try_send(frame)
            .map_err(|e| match e {
                mpsc::TrySendError::Full(_) => Error::Busy,
                mpsc::TrySendError::Disconnected(_) => Error::Closed,
            })?;
        self.pending = true;
        self.last_sequence = sequence;
        self.budget.requests += 1;
        // Failed/unknown requests keep their reservation. No retries or refunds.
        self.budget.reserved_micro_cny += self.config.reservation_micro_cny;
        Ok(())
    }
    pub fn poll(&mut self, world: u64, actor: u64) -> Result<Option<Proposal>> {
        self.receive_result(world, actor, true)
    }
    /// Archived-image analysis only. This result is NEVER eligible for a game action.
    pub fn poll_offline(&mut self, world: u64, actor: u64) -> Result<Option<OfflineProposal>> {
        Ok(self
            .receive_result(world, actor, false)?
            .map(|p| OfflineProposal {
                would_expire_live: monotonic_ns().saturating_sub(p.frame.captured_ns)
                    > self.config.max_age_ns,
                frame: p.frame,
                result: p.result,
                inference_ns: p.inference_ns,
                live_action_eligible: false,
            }))
    }
    fn receive_result(
        &mut self,
        world: u64,
        actor: u64,
        enforce_age: bool,
    ) -> Result<Option<Proposal>> {
        let mut proposal = match self.rx.try_recv() {
            Ok(p) => p,
            Err(mpsc::TryRecvError::Empty) => return Ok(None),
            Err(_) => return Err(Error::Closed),
        };
        self.pending = false;
        if let Ok((_, usage)) = &proposal.result {
            self.budget.reserved_micro_cny = self.budget.reserved_micro_cny.saturating_add(
                usage
                    .estimated_micro_cny
                    .saturating_sub(self.config.reservation_micro_cny),
            );
        }
        if proposal.frame.world != world || proposal.frame.actor != actor {
            proposal.result = Err(Error::Foreign);
        } else if enforce_age
            && monotonic_ns().saturating_sub(proposal.frame.captured_ns) > self.config.max_age_ns
        {
            proposal.result = Err(Error::Expired);
        }
        Ok(Some(proposal))
    }
}
pub struct OfflineProposal {
    pub frame: FrameId,
    pub result: Result<(Scene, Usage)>,
    pub inference_ns: u64,
    pub would_expire_live: bool,
    pub live_action_eligible: bool,
}
impl Drop for Worker {
    fn drop(&mut self) {
        self.tx.take();
        // Unblock a completed result before joining the single bounded worker.
        while self.rx.try_recv().is_ok() {}
        if let Some(thread) = self.thread.take() {
            let _ = thread.join();
        }
    }
}

#[cfg(test)]
mod tests;

//! Bounded, conservative application memory. Never contains native handles or writes ECS.
use serde::{Deserialize, Serialize};
use std::{
    fs::{self, File, OpenOptions},
    io::{Read, Write},
    path::{Path, PathBuf},
};
type Result<T> = std::result::Result<T, Box<dyn std::error::Error>>;
pub const MAX_JOURNAL: u64 = 65536;
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Memory {
    pub version: u32,
    pub build: String,
    pub protocol: String,
    pub world: String,
    pub map: u64,
    pub character: i64,
    pub high_water: u64,
    pub used: u64,
    pub confirmed: u64,
    pub pending: bool,
    pub position: [f64; 3],
}
#[derive(Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Envelope {
    checksum: u64,
    payload: String,
}
pub fn hash(bytes: &[u8]) -> u64 {
    bytes.iter().fold(0xcbf29ce484222325, |h, b| {
        (h ^ *b as u64).wrapping_mul(0x100000001b3)
    })
}
pub fn file_hash(path: &Path) -> Result<u64> {
    let mut f = File::open(path)?;
    let mut buffer = [0u8; 65536];
    let mut h = 0xcbf29ce484222325u64;
    loop {
        let n = f.read(&mut buffer)?;
        if n == 0 {
            return Ok(h);
        }
        for b in &buffer[..n] {
            h = (h ^ *b as u64).wrapping_mul(0x100000001b3);
        }
    }
}
fn encode(m: &Memory) -> Result<Vec<u8>> {
    let payload = serde_json::to_string(m)?;
    let mut out = serde_json::to_vec(&Envelope {
        checksum: hash(payload.as_bytes()),
        payload,
    })?;
    out.push(b'\n');
    Ok(out)
}
fn decode(bytes: &[u8]) -> Result<Memory> {
    let e: Envelope = serde_json::from_slice(bytes)?;
    if e.checksum != hash(e.payload.as_bytes()) {
        return Err("corrupt checksum".into());
    }
    let v: serde_json::Value = serde_json::from_str(&e.payload)?;
    if v["version"].as_u64() != Some(1) {
        return Err("incompatible version".into());
    }
    let m: Memory = serde_json::from_value(v)?;
    if m.build != veloren_native_agent::semantic::BUILD || m.protocol != "veloren-v03-recovery-1" {
        return Err("foreign build/protocol".into());
    }
    if m.used > 128 || m.confirmed > m.used || !m.position.iter().all(|p| p.is_finite()) {
        return Err("invalid memory bounds".into());
    }
    Ok(m)
}
pub struct Store {
    pub directory: PathBuf,
    pub memory: Memory,
    _owner_lock: File,
}
impl Store {
    fn owner_lock(directory: &Path) -> Result<File> {
        use std::os::windows::fs::OpenOptionsExt;
        Ok(OpenOptions::new()
            .read(true)
            .write(true)
            .create(true)
            .truncate(false)
            .share_mode(0)
            .open(directory.join("owner.lock"))?)
    }
    pub fn create(directory: &Path, world: &Path, character: i64) -> Result<Self> {
        fs::create_dir_all(directory)?;
        let owner_lock = Self::owner_lock(directory)?;
        let m = Memory {
            version: 1,
            build: veloren_native_agent::semantic::BUILD.into(),
            protocol: "veloren-v03-recovery-1".into(),
            world: fs::read_to_string(world.join("agent-world-id"))?,
            map: file_hash(&world.join("map.bin"))?,
            character,
            high_water: 0,
            used: 0,
            confirmed: 0,
            pending: false,
            position: [0.0; 3],
        };
        let mut f = OpenOptions::new()
            .create_new(true)
            .write(true)
            .open(directory.join("journal.jsonl"))?;
        f.write_all(&encode(&m)?)?;
        f.sync_all()?;
        let s = Self {
            directory: directory.into(),
            memory: m,
            _owner_lock: owner_lock,
        };
        s.checkpoint()?;
        Ok(s)
    }
    pub fn load(directory: &Path, world: &Path, character: i64) -> Result<Self> {
        let owner_lock = Self::owner_lock(directory)?;
        if directory.join("checkpoint.pending").exists() {
            return Err("interrupted checkpoint".into());
        }
        let path = directory.join("journal.jsonl");
        if fs::metadata(&path)?.len() > MAX_JOURNAL {
            return Err("journal capacity".into());
        }
        let raw = fs::read(path)?;
        if raw.is_empty() || !raw.ends_with(b"\n") {
            return Err("truncated journal".into());
        }
        let mut history: Vec<Memory> = Vec::new();
        for line in raw.split(|b| *b == b'\n').filter(|v| !v.is_empty()) {
            let m = decode(line)?;
            if let Some(prev) = history.last() {
                let stable =
                    m.world == prev.world && m.map == prev.map && m.character == prev.character;
                let reserve = !prev.pending
                    && m.pending
                    && m.used == prev.used + 1
                    && m.high_water > prev.high_water
                    && m.confirmed == prev.confirmed
                    && m.position == prev.position;
                let confirm = prev.pending
                    && !m.pending
                    && m.used == prev.used
                    && m.high_water == prev.high_water
                    && m.confirmed == prev.confirmed + 1;
                if !stable || !(reserve || confirm) {
                    return Err("invalid journal transition".into());
                }
            } else if m.used != 0 || m.high_water != 0 || m.confirmed != 0 || m.pending {
                return Err("invalid initial memory".into());
            }
            history.push(m);
        }
        let checkpoint = directory.join("checkpoint.json");
        if fs::metadata(&checkpoint)?.len() > 4096 {
            return Err("checkpoint capacity".into());
        }
        let c = decode(&fs::read(checkpoint)?)?;
        if !history.contains(&c) {
            return Err("checkpoint/journal mismatch".into());
        }
        let m = history.pop().ok_or("empty journal")?;
        if m.world != fs::read_to_string(world.join("agent-world-id"))? {
            return Err("changed world ID".into());
        }
        if m.map != file_hash(&world.join("map.bin"))? {
            return Err("changed map".into());
        }
        if m.character != character {
            return Err("foreign persistent character".into());
        }
        Ok(Self {
            directory: directory.into(),
            memory: m,
            _owner_lock: owner_lock,
        })
    }
    pub fn admit(&self, id: u64) -> Result<()> {
        if self.memory.pending {
            return Err("unknown outcome: execute blocked; query required".into());
        }
        if id <= self.memory.high_water {
            return Err("replayed action ID".into());
        }
        if self.memory.used >= 128 {
            return Err("dispatch budget exhausted".into());
        }
        Ok(())
    }
    fn append(&mut self, next: Memory) -> Result<()> {
        let bytes = encode(&next)?;
        let path = self.directory.join("journal.jsonl");
        if fs::metadata(&path)?.len() + bytes.len() as u64 > MAX_JOURNAL {
            return Err("journal capacity".into());
        }
        let mut file = OpenOptions::new().append(true).open(path)?;
        file.write_all(&bytes)?;
        file.sync_all()?;
        self.memory = next;
        Ok(())
    }
    /// This reservation must be durable BEFORE calling core submit or native APIs.
    pub fn reserve(&mut self, id: u64) -> Result<()> {
        self.admit(id)?;
        let mut m = self.memory.clone();
        m.high_water = id;
        m.used += 1;
        m.pending = true;
        self.append(m)
    }
    pub fn confirm(&mut self, authorized_position: [f64; 3]) -> Result<()> {
        if !self.memory.pending {
            return Err("no pending intent".into());
        }
        let mut m = self.memory.clone();
        m.pending = false;
        m.confirmed += 1;
        m.position = authorized_position;
        self.append(m)
    }
    pub fn stage_checkpoint(&self) -> Result<()> {
        let mut file = OpenOptions::new()
            .create_new(true)
            .write(true)
            .open(self.directory.join("checkpoint.pending"))?;
        file.write_all(&encode(&self.memory)?)?;
        file.sync_all()?;
        Ok(())
    }
    pub fn checkpoint(&self) -> Result<()> {
        self.stage_checkpoint()?;
        // Windows atomic same-volume replacement; no remove/rename gap.
        use std::os::windows::ffi::OsStrExt;
        #[link(name = "kernel32")]
        unsafe extern "system" {
            fn MoveFileExW(old: *const u16, new: *const u16, flags: u32) -> i32;
        }
        let old: Vec<_> = self
            .directory
            .join("checkpoint.pending")
            .as_os_str()
            .encode_wide()
            .chain(Some(0))
            .collect();
        let new: Vec<_> = self
            .directory
            .join("checkpoint.json")
            .as_os_str()
            .encode_wide()
            .chain(Some(0))
            .collect();
        if unsafe { MoveFileExW(old.as_ptr(), new.as_ptr(), 1 | 8) } == 0 {
            return Err(std::io::Error::last_os_error().into());
        }
        Ok(())
    }
    /// Fault injector only: leave an actually torn record for the parent to kill.
    pub fn partial_memory_commit(&self) -> Result<()> {
        let mut m = self.memory.clone();
        m.pending = false;
        m.confirmed += 1;
        let bytes = encode(&m)?;
        let mut file = OpenOptions::new()
            .append(true)
            .open(self.directory.join("journal.jsonl"))?;
        file.write_all(&bytes[..bytes.len() / 2])?;
        file.sync_all()?;
        Ok(())
    }
}

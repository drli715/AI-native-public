//! Offline scene parsing. Rebinding an ingestion clock NEVER makes a stored image live-action eligible.
use serde_json::{Value, json};
use std::{
    fs::{self, OpenOptions},
    io::Write,
    path::{Path, PathBuf},
    thread,
    time::{Duration, Instant},
};
use veloren_vision::{Config, Frame, FrameId, Worker, monotonic_ns};

fn read(path: &Path) -> Result<Value, Box<dyn std::error::Error>> {
    Ok(serde_json::from_slice(&fs::read(path)?)?)
}
fn path(value: &Value, key: &str) -> Result<PathBuf, Box<dyn std::error::Error>> {
    Ok(PathBuf::from(
        value[key].as_str().ok_or("Missing input path")?,
    ))
}
fn main() -> Result<(), Box<dyn std::error::Error>> {
    let args: Vec<_> = std::env::args().collect();
    if args.len() != 4 {
        return Err("usage: parse_frames MANIFEST OUTDIR ABSOLUTE_ENV_FILE".into());
    }
    let manifest = read(Path::new(&args[1]))?;
    let rows = manifest["samples"].as_array().ok_or("Missing samples")?;
    if rows.is_empty() || rows.len() > 1024 {
        return Err("Invalid sample allocation".into());
    }
    if manifest["allocated_requests"].as_u64() != Some(rows.len() as u64)
        || manifest["allocated_micro_cny"].as_u64() != Some(rows.len() as u64 * 24000)
    {
        return Err("Missing exact conservative budget allocation".into());
    }
    let folder = Path::new(&args[2]);
    fs::create_dir_all(folder)?;
    let mut output = OpenOptions::new()
        .create_new(true)
        .write(true)
        .open(folder.join("scene-results.jsonl"))?;
    let count = rows.len() as u32;
    let mut worker = Worker::new(
        Config {
            max_requests: count,
            max_cost_micro_cny: count as u64 * 24000,
            ..Config::default()
        },
        Some(Path::new(&args[3])),
    )?;
    for (index, row) in rows.iter().enumerate() {
        let image = path(row, "image")?.canonicalize()?;
        let state_file = path(row, "state")?.canonicalize()?;
        if image.extension().is_none_or(|e| e != "png")
            || state_file.extension().is_none_or(|e| e != "json")
            || image.parent() != state_file.parent()
            || image.file_stem() != state_file.file_stem()
        {
            return Err("A native PNG and its same-stem state are required".into());
        }
        let state = read(&state_file)?;
        if state["source"] != "native_voxygen_scene_gpu" || state["permission"] != "NA_PLAYER" {
            return Err("Unapproved image origin".into());
        }
        let source: FrameId = serde_json::from_value(state["frame"].clone())?;
        let png = fs::read(&image)?;
        let byte_count = png.len();
        let frame = Frame {
            id: FrameId {
                sequence: index as u64 + 1,
                captured_ns: monotonic_ns(),
                ..source
            },
            png,
            previous_png: row["previous_image"].as_str().map(fs::read).transpose()?,
        };
        let ingested = frame.id;
        worker.submit(frame)?;
        let deadline = Instant::now() + Duration::from_secs(20);
        let proposal = loop {
            if let Some(proposal) = worker.poll_offline(source.world, source.actor)? {
                break proposal;
            }
            if Instant::now() > deadline {
                return Err("Bounded parser wait exceeded".into());
            }
            thread::sleep(Duration::from_millis(1));
        };
        let fatal = matches!(
            proposal.result,
            Err(veloren_vision::Error::Credentials | veloren_vision::Error::HttpStatus(_))
        );
        let result = match proposal.result {
            Ok((mut scene, usage)) => {
                let raw_scene = scene.clone();
                let own = state["objects"]
                    .as_array()
                    .and_then(|items| {
                        items
                            .iter()
                            .find(|o| o["uid"].as_u64() == Some(source.actor))
                    })
                    .and_then(|o| serde_json::from_value::<[f64; 4]>(o["bbox"].clone()).ok());
                let self_filter_count = veloren_vision::apply_self_context(&mut scene, own);
                json!({"scene":scene,"raw_scene":raw_scene,"self_filter_count":self_filter_count,"usage":usage})
            }
            Err(error) => json!({"error":format!("{error:?}")}),
        };
        let value = json!({"sample_id":row["id"],"split":row["split"],"scene_id":row["scene_id"],
            "source_frame":source,"ingestion_frame":ingested,"image_sha256":row["image_sha256"],
            "state_sha256":row["state_sha256"],"png_bytes":byte_count,"result":result,
            "inference_ns":proposal.inference_ns,"ingestion_age_ns":monotonic_ns().saturating_sub(ingested.captured_ns),
            "source_gpu_readback_ns":state["gpu_readback_ns"],"offline":true,"live_action_eligible":proposal.live_action_eligible,"would_expire_live":proposal.would_expire_live,
            "budget":worker.budget()});
        writeln!(output, "{value}")?;
        output.flush()?;
        println!(
            "scene {}/{}: parsed={}, reserved_micro_cny={}",
            index + 1,
            rows.len(),
            value["result"]["scene"].is_object(),
            worker.budget().reserved_micro_cny
        );
        if fatal {
            return Err(
                "Provider refused request; stop batch without retry; allocation retained".into(),
            );
        }
    }
    OpenOptions::new()
        .create_new(true)
        .write(true)
        .open(folder.join("budget-final.json"))?
        .write_all(&serde_json::to_vec_pretty(&worker.budget())?)?;
    Ok(())
}

use super::*;

#[test]
fn observed_dimension_metadata_preserves_strict_empty_scene_semantics() {
    assert!(
        parse_scene(r#"{"objects":[],"image_quality":{"blur":0.15,"brightness":0.85}}"#)
            .unwrap()
            .objects
            .is_empty()
    );
    assert_eq!(
        parse_scene(r#"{"objects":[],"image_quality":{"blur":-1,"brightness":0.85}}"#),
        Err(Error::InvalidScene)
    );
    assert_eq!(
        parse_scene(r#"{"objects":[],"image_quality":{"blur":0.15,"brightness":0.85,"uid":1}}"#),
        Err(Error::InvalidScene)
    );
    assert!(
        parse_scene(r#"{"objects":[],"imageWidth":1280,"imageHeight":720}"#)
            .unwrap()
            .objects
            .is_empty()
    );
    for invalid in [
        r#"{"objects":[],"imageWidth":640,"imageHeight":720}"#,
        r#"{"imageWidth":1280,"imageHeight":720}"#,
        r#"{"objects":[],"uid":1}"#,
        r#"{"objects":[],"imageWidth":1280,"imageWidth":1280}"#,
        r#"{"objects":[],"objects":[]}"#,
    ] {
        assert_eq!(parse_scene(invalid), Err(Error::InvalidScene));
    }
}
use std::{
    sync::{
        Arc,
        atomic::{AtomicUsize, Ordering},
    },
    time::Duration,
};

fn chunk(out: &mut Vec<u8>, kind: &[u8; 4], data: &[u8]) {
    out.extend_from_slice(&(data.len() as u32).to_be_bytes());
    let start = out.len();
    out.extend_from_slice(kind);
    out.extend_from_slice(data);
    out.extend_from_slice(&crc32(&out[start..]).to_be_bytes());
}
// Protocol fixture only. Never counted as a real rendered frame or scene sample.
fn frame(sequence: u64) -> Frame {
    let mut png = b"\x89PNG\r\n\x1a\n".to_vec();
    let mut header = Vec::new();
    header.extend_from_slice(&1280u32.to_be_bytes());
    header.extend_from_slice(&720u32.to_be_bytes());
    header.extend_from_slice(&[8, 2, 0, 0, 0]);
    chunk(&mut png, b"IHDR", &header);
    chunk(&mut png, b"IDAT", &[1]);
    chunk(&mut png, b"IEND", &[]);
    Frame {
        id: FrameId {
            world: 1,
            actor: 2,
            sequence,
            tick: 10,
            captured_ns: monotonic_ns(),
        },
        png,
        previous_png: None,
    }
}
fn object() -> serde_json::Value {
    serde_json::json!({"class":"rat","bbox":[100,200,300,400],"score":0.9,
        "state":"alive","health_ratio":0.5})
}
fn reply() -> Vec<u8> {
    serde_json::to_vec(
        &serde_json::json!({"choices":[{"finish_reason":"stop","message":{
        "content":serde_json::json!({"objects":[object()]}).to_string()}}],
        "usage":{"prompt_tokens":1000,"completion_tokens":100}}),
    )
    .unwrap()
}
fn wait(worker: &mut Worker, world: u64, actor: u64) -> Proposal {
    let deadline = Instant::now() + Duration::from_secs(2);
    loop {
        if let Some(p) = worker.poll(world, actor).unwrap() {
            return p;
        }
        assert!(Instant::now() < deadline);
        thread::sleep(Duration::from_millis(1));
    }
}
#[test]
fn strict_scene_rejects_unknown_duplicate_and_invalid_fields() {
    let good = serde_json::json!({"objects":[object()]}).to_string();
    assert_eq!(parse_scene(&good).unwrap().objects.len(), 1);
    assert_eq!(
        parse_scene(r#"{"objects":[],"objects":[]}"#),
        Err(Error::InvalidScene)
    );
    assert_eq!(
        parse_scene(r#"{"objects":[],"secret":"x"}"#),
        Err(Error::InvalidScene)
    );
    assert!(parse_scene(&(good.clone() + " trailing")).is_err());
    for (key, value) in [
        ("class", serde_json::json!("person")),
        ("bbox", serde_json::json!([400, 200, 100, 300])),
        ("bbox", serde_json::json!([-1, 200, 300, 400])),
        ("score", serde_json::json!(1.1)),
        ("state", serde_json::json!("invisible")),
        ("health_ratio", serde_json::json!(-0.1)),
    ] {
        let mut o = object();
        o[key] = value;
        assert!(
            parse_scene(&serde_json::json!({"objects":[o]}).to_string()).is_err(),
            "{key}"
        );
    }
    let mut o = object();
    o["state"] = serde_json::json!("unknown");
    assert!(parse_scene(&serde_json::json!({"objects":[o.clone()]}).to_string()).is_err());
    o["health_ratio"] = serde_json::Value::Null;
    assert!(parse_scene(&serde_json::json!({"objects":[o]}).to_string()).is_ok());
    let mut o = object();
    o["state"] = serde_json::json!("dead");
    assert!(parse_scene(&serde_json::json!({"objects":[o]}).to_string()).is_err());
    assert_eq!(
        parse_scene(&serde_json::json!({"objects":vec![object();9]}).to_string()),
        Err(Error::Capacity)
    );
}
#[test]
fn malformed_metadata_and_foreign_size_images_are_rejected() {
    let good = frame(1);
    assert!(good.validate(monotonic_ns(), 5_000_000_000).is_ok());
    let mut bad = good.png.clone();
    bad[35] ^= 1;
    assert_eq!(validate_png(&bad), Err(Error::InvalidFrame));
    let mut bad = good.png.clone();
    bad.extend_from_slice(b"extra");
    assert_eq!(validate_png(&bad), Err(Error::InvalidFrame));
    let mut bad = b"\x89PNG\r\n\x1a\n".to_vec();
    bad.extend_from_slice(&good.png[8..33]);
    chunk(&mut bad, b"tEXt", b"private local metadata");
    bad.extend_from_slice(&good.png[33..]);
    assert_eq!(validate_png(&bad), Err(Error::InvalidFrame));
    let mut bad = frame(2);
    bad.id.captured_ns = u64::MAX;
    assert_eq!(bad.validate(monotonic_ns(), 5000), Err(Error::InvalidFrame));
}
#[test]
fn model_request_has_no_world_actor_tick_or_truth_channel() {
    let a = frame(1);
    let mut b = Frame {
        id: a.id,
        png: a.png.clone(),
        previous_png: None,
    };
    b.id = FrameId {
        world: 999,
        actor: 888,
        sequence: 777,
        tick: 666,
        captured_ns: 555,
    };
    assert_eq!(image_request(&a).unwrap(), image_request(&b).unwrap());
    let request: serde_json::Value = serde_json::from_slice(&image_request(&a).unwrap()).unwrap();
    assert_eq!(
        request["messages"][1]["content"].as_array().unwrap().len(),
        2
    );
    assert_eq!(request["messages"][1]["content"][0]["type"], "text");
    assert_eq!(request["messages"][1]["content"][1]["type"], "image_url");
    assert_eq!(base64(b"abcde"), "YWJjZGU=");
    b.previous_png = Some(b.png.clone());
    let paired: serde_json::Value = serde_json::from_slice(&image_request(&b).unwrap()).unwrap();
    assert_eq!(
        paired["messages"][1]["content"].as_array().unwrap().len(),
        2
    );
}
#[test]
fn asynchronous_worker_limits_and_failure_reservations() {
    let calls = Arc::new(AtomicUsize::new(0));
    let copy = Arc::clone(&calls);
    let mut worker = Worker::with_transport(
        Config {
            max_requests: 2,
            ..Config::default()
        },
        move |_, _| {
            copy.fetch_add(1, Ordering::SeqCst);
            Err(Error::Timeout)
        },
    )
    .unwrap();
    worker.submit(frame(1)).unwrap();
    assert_eq!(worker.submit(frame(2)), Err(Error::Busy));
    assert_eq!(wait(&mut worker, 1, 2).result.unwrap_err(), Error::Timeout);
    assert_eq!(worker.submit(frame(1)), Err(Error::OutOfOrder));
    worker.submit(frame(2)).unwrap();
    assert_eq!(wait(&mut worker, 1, 2).result.unwrap_err(), Error::Timeout);
    assert_eq!(worker.submit(frame(3)), Err(Error::Capacity));
    assert_eq!(worker.budget().requests, 2);
    assert_eq!(worker.budget().reserved_micro_cny, 48000);
    assert_eq!(calls.load(Ordering::SeqCst), 2);
}
#[test]
fn stale_and_foreign_proposals_keep_metrics_but_expose_no_scene() {
    let mut worker = Worker::with_transport(Config::default(), |_, _| Ok(reply())).unwrap();
    worker.submit(frame(1)).unwrap();
    let rejected = wait(&mut worker, 3, 2);
    assert_eq!(rejected.result.unwrap_err(), Error::Foreign);
    assert_eq!(rejected.frame.sequence, 1);
    let mut worker = Worker::with_transport(
        Config {
            max_age_ns: 50_000_000,
            ..Config::default()
        },
        |_, _| {
            thread::sleep(Duration::from_millis(80));
            Ok(reply())
        },
    )
    .unwrap();
    worker.submit(frame(1)).unwrap();
    let rejected = wait(&mut worker, 1, 2);
    assert_eq!(rejected.result.unwrap_err(), Error::Expired);
    assert!(rejected.inference_ns > 0);
    assert_eq!(worker.budget().reserved_micro_cny, 24000);
}
#[test]
fn same_scene_replay_and_actual_usage_parsing() {
    let (scene, usage) = parse_reply(&reply()).unwrap();
    assert_eq!(
        scene,
        parse_scene(&serde_json::to_string(&scene).unwrap()).unwrap()
    );
    assert_eq!(usage.estimated_micro_cny, 4200);
    let mut worker = Worker::with_transport(Config::default(), |_, _| Ok(reply())).unwrap();
    worker.submit(frame(1)).unwrap();
    assert_eq!(wait(&mut worker, 1, 2).result.unwrap().0, scene);
    assert_eq!(worker.budget().reserved_micro_cny, 24000);
}

#[test]
fn temporal_aliases_and_fixed_crop_mapping_are_explicit() {
    let body=serde_json::to_vec(&serde_json::json!({"choices":[{"finish_reason":"stop",
        "message":{"content":r#"[{"label":"rat","bbox_2d":[100,200,160,260],"score":0.95,"state":"alive","health_ratio":null}]"#}}],
        "usage":{"prompt_tokens":2000,"completion_tokens":60}})).unwrap();
    let (scene, _) = parse_reply(&body).unwrap();
    assert_eq!(scene.objects.len(), 1);
    assert_eq!(scene.objects[0].bbox, [300.0, 350.0, 330.0, 380.0]);
    assert_eq!(scene.objects[0].state, State::Unknown);
    assert!(parse_scene(r#"[{"class":"rat","label":"rat","bbox":[0,0,1,1],"score":1,"state":"unknown","health_ratio":null}]"#).is_err());
}

#[test]
fn archived_slow_inference_cannot_become_a_live_observation() {
    let mut worker = Worker::with_transport(
        Config {
            max_age_ns: 50_000_000,
            ..Config::default()
        },
        |_, _| {
            thread::sleep(Duration::from_millis(80));
            Ok(reply())
        },
    )
    .unwrap();
    worker.submit(frame(1)).unwrap();
    let deadline = Instant::now() + Duration::from_secs(2);
    let result = loop {
        if let Some(p) = worker.poll_offline(1, 2).unwrap() {
            break p;
        }
        assert!(Instant::now() < deadline);
        thread::sleep(Duration::from_millis(1));
    };
    assert!(result.would_expire_live);
    assert!(!result.live_action_eligible);
    assert!(result.result.is_ok());
}

#[test]
fn self_context_excludes_self_equipment_without_target_truth() {
    let mut scene = parse_scene(
        r#"{"objects":[
      {"class":"rat","bbox":[470,540,540,660],"score":0.95,"visibility":"visible"},
      {"class":"rat","bbox":[300,450,330,480],"score":0.95,"visibility":"visible"}]}"#,
    )
    .unwrap();
    assert_eq!(
        apply_self_context(&mut scene, Some([450.0, 440.0, 550.0, 680.0])),
        1
    );
    assert_eq!(scene.objects.len(), 1);
    assert_eq!(scene.objects[0].bbox, [300.0, 450.0, 330.0, 480.0]);
}

#[test]
fn small_self_footwear_and_crop_cut_identity_are_not_admitted() {
    let mut scene=parse_scene(r#"{"objects":[{"class":"rat","bbox":[453,535,469,569],"score":0.95,"visibility":"visible"}]}"#).unwrap();
    assert_eq!(
        apply_self_context(&mut scene, Some([448.0, 408.0, 541.0, 628.0])),
        1
    );
    let value = serde_json::json!({"choices":[{"finish_reason":"stop","message":{"content":
        "{\"objects\":[{\"class\":\"rat\",\"bbox\":[0,100,50,150],\"score\":0.95,\"visibility\":\"partial\"}]}"}}],
        "usage":{"prompt_tokens":100,"completion_tokens":50}});
    let (scene, _) = parse_reply(&serde_json::to_vec(&value).unwrap()).unwrap();
    assert!(scene.objects.is_empty());
}

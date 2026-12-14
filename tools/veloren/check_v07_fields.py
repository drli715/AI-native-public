"""Score frozen scene-only detections against independently read native camera records."""
import argparse
import hashlib
import json
import math
from pathlib import Path
from collections import Counter


def load(path):
    return json.loads(Path(path).read_text("utf-8-sig"))


def box_center(box):
    return ((box[0]+box[2])*0.5,(box[1]+box[3])*0.5)


def center_error(a,b):
    ax,ay=box_center(a);bx,by=box_center(b)
    return math.hypot((ax-bx)*1.28,(ay-by)*0.72)


def tolerance(box):
    return max(12,0.6*math.hypot((box[2]-box[0])*1.28,(box[3]-box[1])*0.72))


def reference(state):
    known=[];hidden=[];ambiguous=[]
    geometry=state["objects"]
    for obj in geometry:
        if obj["class"] not in ["rat","apple_drop"]:
            continue
        b=obj["bbox"];visible=0
        roi=state.get("parser_roi",[0,0,1000,1000])
        area=(b[2]-b[0])*(b[3]-b[1])
        overlap=max(0,min(b[2],roi[2])-max(b[0],roi[0]))*max(0,min(b[3],roi[3])-max(b[1],roi[1]))
        if area<=0 or overlap==0:
            hidden.append(obj)
            continue
        # A physical box crossing the crop edge can include empty space while
        # its actual visible mesh is entirely in view. It proves neither full
        # visibility nor complete invisibility; do not label it hidden.
        if overlap/area<0.8:
            ambiguous.append(obj)
            continue
        for fx in [0.1,0.3,0.5,0.7,0.9]:
            for fy in [0.1,0.3,0.5,0.7,0.9]:
                x=b[0]+fx*(b[2]-b[0]);y=b[1]+fy*(b[3]-b[1])
                hits=[g for g in geometry if g["bbox"][0]<=x<=g["bbox"][2] and g["bbox"][1]<=y<=g["bbox"][3]]
                visible+=bool(hits and min(hits,key=lambda g:g["depth"])["uid"]==obj["uid"])
        if visible>=20:
            known.append(obj)
        elif visible==0:
            hidden.append(obj)
        else:
            ambiguous.append(obj)
    # Centre-ray terrain occlusion alone cannot prove the whole rendered mesh is hidden.
    ambiguous.extend(state.get("unknown_objects",[]))
    return known,hidden,ambiguous


def score_sample(state,result):
    known,hidden,ambiguous=reference(state)
    scene=(result or {}).get("result",{}).get("scene")
    parsed=isinstance(scene,dict)
    predictions=[p for p in (scene or {}).get("objects",[]) if p["score"]>=0.65]
    candidates=sorted((center_error(p["bbox"],r["bbox"]),i,j)
        for i,p in enumerate(predictions) for j,r in enumerate(known)
        if center_error(p["bbox"],r["bbox"])<=max(100,2*tolerance(r["bbox"])))
    used_p=set();used_r=set();matched=[]
    for error,i,j in candidates:
        if i not in used_p and j not in used_r:
            used_p.add(i);used_r.add(j);matched.append((i,j,error))
    tp=sum(predictions[i]["class"]==known[j]["class"] and error<=tolerance(known[j]["bbox"]) for i,j,error in matched)
    class_correct=sum(predictions[i]["class"]==known[j]["class"] for i,j,_ in matched)
    localization_total=sum(predictions[i]["class"]==known[j]["class"] for i,j,_ in matched)
    localization_good=sum(predictions[i]["class"]==known[j]["class"] and error<=tolerance(known[j]["bbox"]) for i,j,error in matched)
    state_total=sum(predictions[i]["class"]==known[j]["class"] and error<=tolerance(known[j]["bbox"]) for i,j,error in matched)
    state_correct=0;false_dead=0
    for i,j,_ in matched:
        p,r=predictions[i],known[j]
        if p["class"]==r["class"] and center_error(p["bbox"],r["bbox"])<=tolerance(r["bbox"]):
            state_correct+=p.get("visibility")=="visible"
        false_dead+=p.get("state","unknown")=="dead"
    ambiguous_predictions=sum(i not in used_p and any(center_error(p["bbox"],a["bbox"])<=tolerance(a["bbox"])
        for a in ambiguous) for i,p in enumerate(predictions))
    hidden_assertions=sum(any(center_error(p["bbox"],h["bbox"])<=tolerance(h["bbox"])
        for p in predictions) for h in hidden)
    return {"parsed":parsed,"tp":tp,"prediction_count":len(predictions)-ambiguous_predictions,
        "reference_count":len(known),"matched_geometry":len(matched),"class_correct":class_correct,
        "localization_total":localization_total,"localization_good":localization_good,
        "state_total":state_total,"state_correct":state_correct,"false_dead":false_dead,
        "hidden_total":len(hidden),"hidden_assertions":hidden_assertions,
        "unobservable_health_assertions":sum(p.get("health_ratio") is not None for p in predictions),
        "ambiguous_reference_count":len(ambiguous),"unscored_ambiguous_predictions":ambiguous_predictions,
        "rat_references":sum(r["class"]=="rat" for r in known),
        "drop_references":sum(r["class"]=="apple_drop" for r in known),
        "negative":not known and not hidden and not ambiguous,
        "negative_correct":parsed and not predictions and not known and not hidden and not ambiguous,
        "localization_errors_pixels":[e for _,_,e in matched]}


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("--manifest",type=Path,required=True)
    parser.add_argument("--results",type=Path,required=True)
    parser.add_argument("--lock",type=Path,required=True)
    parser.add_argument("--output",type=Path,required=True)
    parser.add_argument("--development",action="store_true")
    args=parser.parse_args()
    manifest=load(args.manifest);lock=load(args.lock)
    responses=[json.loads(line) for line in args.results.read_text().splitlines() if line]
    by_id={r["sample_id"]:r for r in responses}
    assert len(by_id)==len(responses)
    samples=manifest["samples"];assert len({s["id"] for s in samples})==len(samples)
    assert {s["split"] for s in samples}==({"development"} if args.development else {"evaluation"})
    expected_seeds={9001} if args.development else set(range(701,709))
    assert all(s.get("seed") in expected_seeds for s in samples),"Scene split leaked development/evaluation layouts"
    assert len({s["scene_id"] for s in samples})>=3
    hashes=set();scores=[];inference=[];readback=[];errors=Counter()
    for sample in samples:
        image=Path(sample["image"]);state_path=Path(sample["state"])
        sha=hashlib.sha256(image.read_bytes()).hexdigest()
        assert sha==sample["image_sha256"] and sha not in hashes,"Duplicate or changed source image"
        hashes.add(sha)
        assert hashlib.sha256(state_path.read_bytes()).hexdigest()==sample["state_sha256"]
        state=load(state_path);response=by_id.get(sample["id"])
        assert state["source"]=="native_voxygen_scene_gpu" and state["permission"]=="NA_PLAYER"
        if response:
            assert response["offline"] and not response["live_action_eligible"]
            assert response["source_frame"]==state["frame"]
            assert response["image_sha256"]==sha and response["state_sha256"]==sample["state_sha256"]
            inference.append(response["inference_ns"]);readback.append(response["source_gpu_readback_ns"])
            if "error" in response["result"]:
                errors[response["result"]["error"]]+=1
        score=score_sample(state,response);score["id"]=sample["id"];scores.append(score)
    total=lambda key:sum(s[key] for s in scores)
    ratio=lambda a,b:a/b if b else None
    metrics={"samples":len(samples),"parsed_fraction":total("parsed")/len(samples),
        "object_precision":ratio(total("tp"),total("prediction_count")),
        "object_recall":ratio(total("tp"),total("reference_count")),
        "class_accuracy":ratio(total("class_correct"),total("matched_geometry")),
        "localization_within_threshold_fraction":ratio(total("localization_good"),total("localization_total")),
        "known_state_accuracy":ratio(total("state_correct"),total("state_total")),
        "occluded_unknown_fraction":ratio(total("hidden_total")-total("hidden_assertions"),total("hidden_total")),
        "false_dead_assertions":total("false_dead"),
        "unobservable_health_assertions":total("unobservable_health_assertions"),
        "rat_references":total("rat_references"),"drop_references":total("drop_references"),
        "negative_samples":total("negative"),"occluded_samples":sum(s["hidden_total"]>0 for s in scores),
        "negative_accuracy":ratio(total("negative_correct"),total("negative")),
        "unknown_or_ambiguous_references":total("ambiguous_reference_count"),
        "misses":total("reference_count")-total("tp"),
        "false_positives":total("prediction_count")-total("tp"),
        "inference_ns":inference,"gpu_readback_ns":readback,"errors":dict(errors),
        "image_health_qualification":False,"image_life_qualification":False,
        "state_definition":"Visibility accuracy among correctly localized/classified detections; misses remain in recall denominator; unknown visibility is incorrect",
        "image_health_reason":"User selected observable scope. No HUD; life/health remain unknown and are not qualified."}
    t=lock["field_thresholds"]
    passed=len(samples)>=(40 if args.development else 200) and metrics["parsed_fraction"]>=0.95
    for key,threshold in [("object_precision",t["object_precision_min"]),("object_recall",t["object_recall_min"]),
        ("class_accuracy",t["class_accuracy_min"]),("known_state_accuracy",t["known_state_accuracy_min"]),
        ("localization_within_threshold_fraction",t["bbox_center_within_threshold_fraction_min"]),
        ("occluded_unknown_fraction",t["occluded_unknown_fraction_min"]),("negative_accuracy",0.95)]:
        if key=="occluded_unknown_fraction" and args.development and total("hidden_total")==0:
            continue
        passed=passed and metrics[key] is not None and metrics[key]>=threshold
    passed=bool(passed and metrics["rat_references"]>=(10 if args.development else 40) and metrics["drop_references"]>=(10 if args.development else 40)
        and metrics["negative_samples"]>=(10 if args.development else 40) and (args.development or metrics["occluded_samples"]>=20)
        and metrics["false_dead_assertions"]==0 and metrics["unobservable_health_assertions"]==0)
    assert not args.output.exists()
    args.output.write_text(json.dumps({"field_thresholds_passed":passed,"metrics":metrics,"samples":scores},indent=2),encoding="utf-8")
    print(json.dumps({"field_thresholds_passed":passed,**{k:v for k,v in metrics.items() if not isinstance(v,list)}},indent=2))
    if not passed:
        raise SystemExit(2)


if __name__=="__main__":
    main()

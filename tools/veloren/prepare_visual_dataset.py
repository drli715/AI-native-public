"""Freeze samples using native geometry and hashes only, before seeing parser outputs."""
import argparse
import hashlib
import json
import shutil
from pathlib import Path
from check_v07_fields import reference
from visual_budget import reserve,claim_dataset


def collect_candidates(source,manifest,args,seen,prefix,excluded):
    candidates=[]
    for case in manifest["cases"]:
        if args.split=="evaluation" and case["perception"]!="structured_selection":
            continue
        if args.split=="evaluation":
            summary=source/"cases"/case["id"]/"summary.json"
            if not summary.is_file():continue
            assert json.loads(summary.read_text())["model_requests"]==0
        for state_path in sorted((source/"cases"/case["id"]/"visual/frames").glob("*.json")):
            state=json.loads(state_path.read_text())
            if args.temporal_crop:state["parser_roi"]=[250,250,750,750]
            if state.get("phase")!="active":continue
            if args.temporal_crop:
                previous_state=state_path.with_name(str(int(state_path.stem)-4).zfill(6)+".json")
                if not previous_state.exists() or json.loads(previous_state.read_text()).get("phase")!="active":continue
            image=state_path.with_suffix(".png")
            selector_image=(image.parent.parent/"inputs"/image.name) if args.temporal_crop else image
            selector_sha=hashlib.sha256(selector_image.read_bytes()).hexdigest()
            if selector_sha in seen or selector_sha in excluded:continue
            seen.add(selector_sha)
            known,hidden,ambiguous=reference(state)
            if ambiguous:continue
            categories={r["class"] for r in known}
            if hidden:categories.add("occluded")
            if not known and not hidden:categories.add("negative")
            candidates.append({"id":prefix+case["id"]+"-"+state_path.stem,"split":args.split,
                "scene_id":case["family"]+"-"+str(case["seed"]),"seed":case["seed"],
                "source_evidence":str(source),"source_case_id":case["id"],
                "image":str(image.resolve()),"state":str(state_path.resolve()),
                "image_sha256":hashlib.sha256(image.read_bytes()).hexdigest(),
                "state_sha256":hashlib.sha256(state_path.read_bytes()).hexdigest(),
                "runtime_input_sha256":selector_sha,"categories":sorted(categories)})
    return candidates


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("--source",type=Path,required=True)
    parser.add_argument("--additional-source",type=Path,action="append",default=[])
    parser.add_argument("--output",type=Path,required=True)
    parser.add_argument("--split",choices=["development","evaluation"],required=True)
    parser.add_argument("--count",type=int,required=True)
    parser.add_argument("--allocation",required=True)
    parser.add_argument("--temporal-crop",action="store_true")
    parser.add_argument("--reserved-allocation",action="store_true")
    parser.add_argument("--plan-only",action="store_true")
    args=parser.parse_args()
    root=Path(__file__).resolve().parents[2]
    assert not args.output.exists()
    candidates=[];seen=set()
    excluded=set()
    if args.split=="evaluation":
        taskroot=root/"runs/veloren/V07"
        # Conservative metadata-only exclusion: every gameplay visual-arm PNG,
        # including unsubmitted ones, plus all previously allocated field inputs.
        for path in taskroot.glob("local-*/cases/*-visual_selection/visual/inputs/*.png"):
            excluded.add(hashlib.sha256(path.read_bytes()).hexdigest())
        for path in taskroot.glob("local-*/samples.json"):
            prior=json.loads(path.read_text("utf-8-sig"))
            if prior.get("allocated_requests",0)>0:
                excluded.update(row["image_sha256"] for row in prior["samples"])
    sources=[path.resolve() for path in [args.source,*args.additional_source]]
    profile=None;core=None;map_sha=None
    for index,source in enumerate(sources):
        manifest=json.loads((source/"case-manifest.json").read_text())
        lock=json.loads((source/"acceptance-lock.json").read_text("utf-8-sig"))
        assert manifest["development"]==(args.split=="development")
        compatibility={"input":lock["input"],"scene":lock["scene"]}
        if profile is None:profile=compatibility;core=manifest["core_sha256"];map_sha=manifest["initial_map_sha256"]
        assert compatibility==profile and manifest["core_sha256"]==core and manifest["initial_map_sha256"]==map_sha
        candidates.extend(collect_candidates(source,manifest,args,seen,f"s{index}-" if len(sources)>1 else "",excluded))
    selected=[];selected_ids=set()
    targets={"rat":40,"apple_drop":40,"negative":40,"occluded":20} if args.split=="evaluation" else {"rat":10,"apple_drop":10,"negative":10}
    for category,count in targets.items():
        available=[r for r in candidates if category in r["categories"]]
        # Even spacing is fixed by metadata and does not inspect any model response.
        assert len(available)>=count,f"Insufficient {category}: {len(available)} < {count}"
        for i in range(count):
            row=available[i*len(available)//count]
            if row["id"] not in selected_ids:
                selected.append(row);selected_ids.add(row["id"])
    for row in candidates:
        if len(selected)>=args.count:
            break
        if row["id"] not in selected_ids:
            selected.append(row);selected_ids.add(row["id"])
    assert len(selected)==args.count
    ledger=root/"runs/veloren/V07/model-budget.json"
    assert not (args.plan_only and args.reserved_allocation)
    allocation=({"requests":0,"micro_cny":0} if args.plan_only else
        claim_dataset(ledger,args.allocation,len(selected),args.output) if args.reserved_allocation
        else reserve(ledger,args.allocation,len(selected)))
    if args.temporal_crop:
        for row in selected:
            original=Path(row["image"]);original_state=Path(row["state"])
            destination=args.output.parent/"inputs"/row["id"]
            destination.mkdir(parents=True,exist_ok=False)
            def cropped(source):
                target=destination/source.name
                native_input=source.parent.parent/"inputs"/source.name
                assert native_input.is_file(),"Exact runtime Triangle-preprocessed input required; no substitute resize"
                shutil.copyfile(native_input,target)
                return target
            current=cropped(original)
            state=json.loads(original_state.read_text())
            state.update({"parser_roi":[250,250,750,750],
                "pixel_preprocess":"exact runtime fixed center50percent Triangle crop PNG; no re-encoding",
                "native_image_sha256":row["image_sha256"],"native_state_sha256":row["state_sha256"]})
            target_state=current.with_suffix(".json")
            target_state.write_text(json.dumps(state),encoding="utf-8")
            previous=original.with_name(str(max(1,int(original.stem)-4)).zfill(6)+".png")
            if previous.exists():
                row["previous_image"]=str(cropped(previous).resolve())
            row["image"]=str(current.resolve());row["state"]=str(target_state.resolve())
            row["image_sha256"]=hashlib.sha256(current.read_bytes()).hexdigest()
            assert row["image_sha256"]==row["runtime_input_sha256"]
            row["state_sha256"]=hashlib.sha256(target_state.read_bytes()).hexdigest()
    result={"selection":"native geometry/categories and unique PNG hashes only; no model response read; evaluation uses model-zero structured arm only",
        "allocated_requests":allocation["requests"],"allocated_micro_cny":allocation["micro_cny"],
        "allocation_id":args.allocation,"samples":selected}
    result.update({"planned_requests":len(selected),"not_authorized_to_execute":args.plan_only})
    result["source_evidence"]=[str(source) for source in sources]
    result["prior_visual_or_allocated_input_hash_exclusions"]=len(excluded)
    args.output.parent.mkdir(parents=True,exist_ok=True)
    args.output.write_text(json.dumps(result,indent=2),encoding="utf-8")
    print(json.dumps({"samples":len(selected),"available":len(candidates),
        "categories":{c:sum(c in r["categories"] for r in selected) for c in targets}}))


if __name__=="__main__":
    main()

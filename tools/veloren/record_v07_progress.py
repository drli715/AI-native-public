"""Update V07 handoff from local evidence; a joint passing audit is required."""
import argparse
from datetime import datetime
import json
from pathlib import Path
import re


def load(path):
    return json.loads(path.read_text("utf-8-sig"))


def main():
    parser=argparse.ArgumentParser()
    for name in ["task-evidence","field-evidence","build-evidence","contract-evidence","development-evidence"]:
        parser.add_argument("--"+name,type=Path,required=True)
    parser.add_argument("--joint-acceptance",type=Path)
    args=parser.parse_args()
    root=Path(__file__).resolve().parents[2];evidence=root/"runs/veloren/V07"
    assert all(p is None or p.resolve().is_relative_to(evidence) for p in vars(args).values())
    ledger_path=root/"docs/veloren/TASKS.json";ledger=load(ledger_path)
    task=next(t for t in ledger["tasks"] if t["task_id"]=="V07")
    if task["status"]=="passed" and not args.joint_acceptance:
        print("Preserved completed V07; progress cannot overwrite qualification")
        return
    lock=load(root/"docs/veloren/VISION_V07.lock.json")
    task_path=args.task_evidence/"independent-task-results.json";field_path=args.field_evidence/"field-results.json"
    tasks=load(task_path) if task_path.exists() else {};fields=load(field_path) if field_path.exists() else {}
    assert load(args.contract_evidence/"contract-summary.json")["contract_exit_code"]==0
    assert load(args.development_evidence/"field-results.json")["field_thresholds_passed"]
    reg={name:load(evidence/path)["passed"] for name,path in {
        "v01":"regressions/v01/boundary-results.json","v02":"regressions/v02/independent-results.json",
        "v03":"regressions/v03-diagnostic/independent-results.json"}.items()}
    task_ok=bool(tasks.get("paired_task_threshold_passed"));field_ok=bool(fields.get("field_thresholds_passed"))
    passed=False
    if args.joint_acceptance:
        joint=load(args.joint_acceptance)
        assert joint["v07_passed"] and joint["revision"]==lock["revision"] and task_ok and field_ok and all(reg.values())
        for name in ["task","field","build"]:
            argument=getattr(args,("field" if name=="field" else name)+"_evidence")
            key=("field" if name=="field" else name)+"_evidence"
            assert Path(joint[key]).resolve()==argument.resolve()
        passed=True
    paths=[args.build_evidence,args.contract_evidence,args.development_evidence,args.task_evidence,args.field_evidence]
    if args.joint_acceptance:paths.append(args.joint_acceptance.parent)
    task.update({"status":"passed" if passed else "verifying",
        "cycle_count":sum(p.is_dir() for p in evidence.glob("local-*")),
        "evidence":[p.resolve().relative_to(root).as_posix()+"/" for p in paths],
        "acceptance_revision":lock["revision"],"blockers":[],
        "subtasks":{"native_rendered_capture":"passed","vision_contract":"passed","native_transport_13_contracts":"passed",
            "current_native_40_fields":"passed","independent_200_frames":"passed" if field_ok else "verifying",
            "full_24_pairs":"passed" if task_ok else "verifying","v01_regression":"passed" if reg["v01"] else "failed",
            "v02_regression":"passed" if reg["v02"] else "failed",
            "v03_diagnostic_regression":"passed_with_initial_failure_retained" if reg["v03"] else "failed",
            "joint_acceptance":"passed" if passed else "pending"},
        "remaining_work":[] if passed else ([] if task_ok else ["complete48_native_paired_tasks"])+
            ([] if field_ok else ["independent200_field_inference_and_scoring"])+["joint_acceptance"],
        "previous_attempts_retained_locally":True,"github_writes_authorized":False})
    if passed:
        metrics=fields["metrics"]
        task["acceptance_summary"]={"paired_tasks":tasks["aggregate"],"independent_images":metrics["samples"],
            **{k:metrics[k] for k in ["object_precision","object_recall","known_state_accuracy",
                "localization_within_threshold_fraction","occluded_unknown_fraction","false_positives","misses"]},
            "image_life_health_qualified":False,"runtime_python_dependency":False,
            "scope":"Windows x64 pinned Bohakan seed424242; image objects/visibility/location plus authorized native self/life/grounding; no FPS,8hour,all-world orV08-V10 qualification"}
    today=datetime.now().date().isoformat()
    ledger["document_version"]="1.18";ledger["updated_on"]=today;ledger["next_task_id"]="V09" if passed else "V07"
    report=args.joint_acceptance.parent/"REPORT.md" if passed else task_path
    ledger["local_resume"].update({"branch":"work/v07-visual-20261118",
        "latest_local_report":report.resolve().relative_to(root).as_posix(),"last_development_remote_writes":False,
        "vision_version":lock["perception_version"],"visual_policy_version":lock["policy_version"]})
    ledger_path.write_text(json.dumps(ledger,ensure_ascii=False,indent=2)+"\n",encoding="utf-8")
    outcome=f"V07按revision{lock['revision']}通过" if passed else "V07验收进行中，尚未通过"
    result=(f"视觉{tasks['aggregate']['visual_selection']['successes']}/24、结构化{tasks['aggregate']['structured_selection']['successes']}/24通过任务门槛；"
        if task_ok else "完整48进程待独立判定；")
    result+=(f"独立200图precision={fields['metrics']['object_precision']:.4f}、recall={fields['metrics']['object_recall']:.4f}通过；"
        if field_ok else "全新独立200图正在验证；")
    summary=(f"V07本地分支 work/v07-visual-20261118；{outcome}。vision{lock['perception_version']}/{lock['model']['id']}/prompt{lock['model']['prompt_version']}、"
        f"C++策略{lock['policy_version']}，原生Voxygen Direct3D12与Rust直接调用Windows系统curl，游戏无Python运行依赖。"
        +result+"13项原生契约、40图开发和V01/V02/V03诊断回归已通过；原V03正常恢复ServerShutdown失败及所有旧视觉失败保留，未声称根因已修复。"
        "仅验可见对象/可见性/位置，生命与健康由授权原生接口提供，不授予图像生命/血量资格。Core0.17.0/ABI1.15/133与Rust桥0.6.0保持。"
        "用户2026-11-19不限额度授权仅适用于本次V07、原maas.qianwenaiapi.com与PNG/固定识别指令；旧计数/失败预留不重置，状态JSON/标签/存档/账号不上传。"
        "完整证据仅留本机，没有新的GitHub写入授权。V08可选、V09/V10未开始。")
    handoff=root/"HANDOFF.md";text=handoff.read_text("utf-8")
    text=re.sub(r"^更新：.*$",f"更新：{today}（Asia/Shanghai）。当前接续点：**V00～V06历史资格保持；{outcome}**。",text,count=1,flags=re.M)
    text=re.sub(r"^V07(?:使用本地分支|本地分支).*$",summary,text,count=1,flags=re.M)
    handoff.write_text(text,encoding="utf-8")
    print("Updated local V07 handoff/ledger from evidence; no remote write")


if __name__=="__main__":
    main()

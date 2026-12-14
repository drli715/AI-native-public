"""Offline numeric trace export, integrity verification, observational replay/view."""
import argparse,hashlib,json
from pathlib import Path
from .debug import TraceEvent,DebugAgentState,TraceStats,TraceMetric,Identity
STAGES=('queue','perception','inference','submit','persistence','policy','lifecycle')
LIMITATIONS=['observational replay only; no game commands or policy re-execution','host state, randomness, external services and wall/monotonic timing cannot be reproduced','payloads and credentials intentionally excluded; overwritten/filtered history cannot be recovered']
def canonical(value):return json.dumps(value,sort_keys=True,separators=(',',':'),ensure_ascii=True).encode('ascii')
def _numeric(value,depth=0):
    if depth>8:raise ValueError('nesting')
    if type(value) is int:
        if not 0<=value<2**64:raise ValueError('numeric range')
    elif type(value) is list:
        if len(value)>65536:raise ValueError('array bound')
        for x in value:_numeric(x,depth+1)
    elif type(value) is dict:
        for x in value.values():_numeric(x,depth+1)
    else:raise ValueError('numeric records only')
def _fields(row,t):
    if type(row) is not dict or set(row)!={n for n,_ in t._fields_}:raise ValueError('record fields')
    if 'struct_size' in row and row['struct_size']!=__import__('ctypes').sizeof(t):raise ValueError('layout')
    _numeric(row)
    if 'identity' in row:
        if set(row['identity'])!={n for n,_ in Identity._fields_}:raise ValueError('identity fields')
    if t is TraceStats:
        if len(row['stages'])!=7:raise ValueError('stage count')
        for metric in row['stages']:
            _fields(metric,TraceMetric)
            if len(metric['buckets'])!=16:raise ValueError('bucket count')
def validate_payload(p):
    if set(p)!={'schema','events','agents','stats','lost_events','replay_limitations'} or p['schema']!='native-agent-trace-v1' or p['replay_limitations']!=LIMITATIONS:raise ValueError('schema')
    if type(p['events']) is not list or len(p['events'])>65536 or len(p['agents'])>65536:raise ValueError('capacity')
    previous=0;gaps=0
    for e in p['events']:
        _fields(e,TraceEvent)
        if not 1<=e['stage']<=7 or not e['sequence'] or e['sequence']<=previous:raise ValueError('sequence/stage')
        if previous:gaps+=e['sequence']-previous-1
        previous=e['sequence']
    for a in p['agents']:_fields(a,DebugAgentState)
    _fields(p['stats'],TraceStats);_numeric(p['lost_events'])
    return gaps
def write_bundle(path,events,agents,stats,lost_events):
    p={'schema':'native-agent-trace-v1','events':events,'agents':agents,'stats':stats,'lost_events':lost_events,'replay_limitations':LIMITATIONS}
    validate_payload(p);digest=hashlib.sha256(canonical(p)).hexdigest();bundle={'sha256':digest,'payload':p};path=Path(path)
    with path.open('x',encoding='utf-8') as f:json.dump(bundle,f,ensure_ascii=True,indent=2);f.write('\n')
    return {'path':str(path),'sha256':digest,'events':len(events),'lost_events':lost_events}
def load_bundle(path):
    path=Path(path)
    if path.stat().st_size>64*1024*1024:raise ValueError('file bound')
    def unique(pairs):
        d={}
        for k,v in pairs:
            if k in d:raise ValueError('duplicate field')
            d[k]=v
        return d
    b=json.loads(path.read_text(encoding='utf-8'),object_pairs_hook=unique)
    if type(b) is not dict or set(b)!={'sha256','payload'} or b['sha256']!=hashlib.sha256(canonical(b['payload'])).hexdigest():raise ValueError('integrity')
    validate_payload(b['payload']);return b
def replay(bundle,until=None):
    p=bundle['payload'];last={};failures=[];external=0
    for e in p['events']:
        if until is not None and e['sequence']>until:break
        if e['agent']:last[str(e['agent'])]=e
        if e['status']:failures.append({'sequence':e['sequence'],'operation':e['operation'],'agent':e['agent'],'status':e['status']})
        external+=bool(e['flags']&1)
    return {'kind':'observational','deterministic':False,'last_observed_events':last,'failures':failures,'external_samples':external,'lost_events':p['lost_events'],'internal_sequence_gaps':validate_payload(p),'limitations':LIMITATIONS}
def html_view(bundle,path):
    # All numeric values become decimal strings so JS never rounds uint64 IDs.
    def strings(v):
        if type(v) is int:return str(v)
        if type(v) is list:return [strings(x) for x in v]
        if type(v) is dict:return {k:strings(x) for k,x in v.items()}
        return v
    data=json.dumps(strings(bundle['payload']),ensure_ascii=True).replace('<','\\u003c')
    template='''<!doctype html><html lang="zh"><meta charset="utf-8"><meta name="viewport" content="width=device-width"><title>Native Agent Trace</title>
<style>body{font:15px system-ui;background:#101820;color:#e9f0f5;margin:28px}h1{font-size:24px}select,input,button{background:#243541;color:inherit;padding:8px;border:1px solid #536674;margin:4px}table{border-collapse:collapse;width:100%;font-size:12px}td,th{padding:8px;text-align:left;border-bottom:1px solid #314350}.bad{color:#ff997f}.cards{display:flex;gap:18px;flex-wrap:wrap}.card{background:#1c2c38;padding:16px;border-radius:8px}p{max-width:1100px;line-height:1.6}.muted{color:#a6bdca}#position{width:55%}</style>
<h1>Native Agent · 轨迹查看器</h1><p class="muted">只读观察性回放。不会连接宿主、发出动作或重建游戏。随机状态、外部模型响应和时钟无法确定重放；参数及文本未导出。</p><div class="cards" id="cards"></div>
<p>Agent <select id="agent"><option value="">全部</option></select> 阶段 <select id="stage"><option value="">全部</option></select><label><input id="errors" type="checkbox">仅错误</label></p>
<p><button id="play">播放</button><input id="position" type="range" min="0"><span id="frame"></span></p><div id="snapshot"></div><p id="summary"></p><table><thead><tr><th>序号</th><th>Agent / 观察</th><th>操作 / 阶段</th><th>对象 / 关联</th><th>状态 / 错误</th><th>耗时 μs</th></tr></thead><tbody id="rows"></tbody></table>
<script>const d=DATA, names=['queue','perception','inference','submit','persistence','policy','lifecycle'];const $=id=>document.getElementById(id);let timer;
for(const a of [...new Set(d.events.map(e=>e.agent).filter(x=>x!=='0'))]){let o=document.createElement('option');o.value=a;o.textContent=a;$('agent').append(o)}
names.forEach((s,i)=>{let o=document.createElement('option');o.value=String(i+1);o.textContent=s;$('stage').append(o)});
$('cards').innerHTML=`<div class="card">事件 ${d.events.length}</div><div class="card">覆盖 ${d.stats.overwritten}</div><div class="card">游标丢失 ${d.lost_events}</div><div class="card">关联缺失 ${d.stats.correlation_misses}</div>`;
$('position').max=d.events.length;$('position').value=d.events.length;
function render(){let n=Number($('position').value);$('frame').textContent=n+' / '+d.events.length;let events=d.events.slice(0,n).filter(e=>(!$('agent').value||e.agent===$('agent').value)&&(!$('stage').value||e.stage===$('stage').value)&&(!$('errors').checked||e.status!=='0'));$('summary').textContent='匹配 '+events.length+'；显示最近 200 条。快照是导出时状态。';$('rows').replaceChildren();for(const e of events.slice(-200)){let tr=document.createElement('tr');if(e.status!=='0')tr.className='bad';for(const value of [e.sequence,e.agent+' / '+e.observation_sequence,e.operation+' / '+names[Number(e.stage)-1],e.object+' / '+e.related,e.state+' / '+e.status,(Number(e.duration_ns)/1000).toFixed(2)]){let td=document.createElement('td');td.textContent=value;tr.append(td)}$('rows').append(tr)}let a=d.agents.filter(a=>!$('agent').value||a.agent===$('agent').value);$('snapshot').textContent=a.map(a=>'Agent '+a.agent+' · 目标引用 '+a.goal_id+' · 策略版本/节点 '+a.policy_revision+'/'+a.policy_node+' · 等待位 '+a.wait_flags+' · 动作 '+a.action_id+' · 预算(动作/请求/费用) '+a.action_used+'/'+a.action_limit+' · '+a.model_requests_used+'/'+a.model_request_limit+' · '+a.cost_used_micro_cny+'/'+a.cost_limit_micro_cny+' · 失败位置 '+a.failure_operation+'@'+a.failure_sequence).join(' | ')}
['agent','stage','errors','position'].forEach(id=>$(id).addEventListener('input',render));$('play').onclick=()=>{if(timer){clearInterval(timer);timer=null;$('play').textContent='播放';return}if(Number($('position').value)>=d.events.length)$('position').value=0;$('play').textContent='暂停';timer=setInterval(()=>{$('position').value=Number($('position').value)+1;render();if(Number($('position').value)>=d.events.length){clearInterval(timer);timer=null;$('play').textContent='播放'}},100)};render();</script></html>'''
    with Path(path).open('x',encoding='utf-8') as f:f.write(template.replace('DATA',data))
def main():
    p=argparse.ArgumentParser();p.add_argument('operation',choices=['validate','replay','view']);p.add_argument('bundle',type=Path);p.add_argument('--output',type=Path);p.add_argument('--until',type=int);a=p.parse_args();b=load_bundle(a.bundle)
    if a.operation=='validate':print(json.dumps({'status':'passed','sha256':b['sha256'],'events':len(b['payload']['events'])}));return
    if not a.output:p.error('--output required')
    if a.operation=='view':html_view(b,a.output)
    else:
        with a.output.open('x',encoding='utf-8') as f:json.dump(replay(b,a.until),f,indent=2)
    print(json.dumps({'status':'passed','output':str(a.output)},ensure_ascii=True))
if __name__=='__main__':main()

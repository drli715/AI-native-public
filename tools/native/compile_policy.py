"""Compile a strict JSON tree into the fixed ABI graph (no native library loaded)."""
import argparse
import ctypes as C
import json
from pathlib import Path
import sys
ROOT=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT/'bindings/python'))
# Installed layout: share/NativeAgent/tools -> share/NativeAgent/python.
sys.path.insert(0,str(Path(__file__).resolve().parent.parent/'python'))
from native_agent.policy import PolicyGraph
KINDS={'sequence':1,'selector':2,'condition':3,'action':4,'external':5}
COMPARISONS={'equal':0,'not_equal':1,'at_least':2,'has_bits':3}
def integer(value,low,high):
    if type(value) is not int or not low<=value<=high: raise ValueError('integer out of range')
    return value
def text(value):
    if not isinstance(value,str) or not value or '\0' in value: raise ValueError('nonempty string required')
    raw=value.encode('utf-8')
    if len(raw)>63: raise ValueError('name exceeds 63 UTF-8 bytes')
    return raw
def compile_graph(data):
    if not isinstance(data,dict) or set(data)!={'version','root','nodes'} or data['version']!=1 or type(data['version']) is not int: raise ValueError('graph schema/version')
    nodes=data['nodes']
    if not isinstance(nodes,list) or not 1<=len(nodes)<=32: raise ValueError('1..32 nodes required')
    g=PolicyGraph(); g.struct_size=C.sizeof(g); g.version=1; g.node_count=len(nodes); g.root=integer(data['root'],0,len(nodes)-1)
    parents=[0]*len(nodes)
    for i,config in enumerate(nodes):
        if not isinstance(config,dict) or config.get('kind') not in KINDS: raise ValueError('node kind')
        n=g.nodes[i]; n.kind=KINDS[config['kind']]
        if n.kind in (1,2):
            if set(config)!={'kind','children'} or not isinstance(config['children'],list) or not 1<=len(config['children'])<=8: raise ValueError('composite schema')
            n.child_count=len(config['children'])
            for j,child in enumerate(config['children']):
                n.children[j]=integer(child,0,len(nodes)-1); parents[child]+=1
        elif n.kind==3:
            if set(config)!={'kind','key','value','comparison'} or config['comparison'] not in COMPARISONS: raise ValueError('condition schema')
            n.key=text(config['key']); n.comparison=COMPARISONS[config['comparison']]
            if type(config['value']) is bool:
                n.expected_kind=1; n.expected=int(config['value'])
                if n.comparison>1: raise ValueError('bool comparison')
            else: n.expected_kind=2; n.expected=integer(config['value'],-2**63,2**63-1)
        else:
            if set(config)!={'kind','key','timeout_ns','parameters'}: raise ValueError('leaf schema')
            n.key=text(config['key']); n.timeout_ns=integer(config['timeout_ns'],1,60000000000)
            parameters=config['parameters']
            if not isinstance(parameters,dict) or len(parameters)>2: raise ValueError('max 2 parameters')
            n.parameter_count=len(parameters)
            for j,(key,value) in enumerate(parameters.items()):
                n.parameters[j].name=text(key); v=n.parameters[j].value
                if type(value) is bool: v.kind=1; v.integer=int(value)
                elif type(value) is int: v.kind=2; v.integer=integer(value,-2**63,2**63-1)
                elif isinstance(value,str): v.kind=4; v.text=text(value)
                else: raise ValueError('JSON parameters support bool/int/text; typed ABI supports all 6 types')
    if parents[g.root] or any(parents[i]!=1 for i in range(len(nodes)) if i!=g.root): raise ValueError('nodes must form a tree')
    seen=set(); stack=[g.root]
    while stack:
        node=stack.pop()
        if node in seen: raise ValueError('cycle')
        seen.add(node); stack.extend(g.nodes[node].children[:g.nodes[node].child_count])
    if len(seen)!=len(nodes): raise ValueError('unreachable nodes')
    return g
def main():
    p=argparse.ArgumentParser(); p.add_argument('config',type=Path); p.add_argument('--output',type=Path,required=True); p.add_argument('--machine',action='store_true'); p.add_argument('--runtime',type=int); p.add_argument('--agent',type=int); a=p.parse_args()
    graph=compile_graph(json.loads(a.config.read_text(encoding='utf-8')))
    if a.output.exists(): raise SystemExit('output exists; choose a new path')
    if a.machine:
        if not a.runtime or not a.agent: raise SystemExit('--runtime and --agent required for machine command')
        a.output.write_text('1 na_policy_load '+str(a.runtime)+' '+str(a.agent)+' '+bytes(graph).hex()+'\n',encoding='ascii')
    else: a.output.write_bytes(bytes(graph))
    print(json.dumps({'nodes':graph.node_count,'bytes':C.sizeof(graph),'output':str(a.output)}))
if __name__=='__main__': main()

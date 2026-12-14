"""Fetch only reviewed public source inputs; never execute downloaded files."""
from datetime import datetime,timezone
import hashlib
import json
from pathlib import Path
import urllib.request
ROOT=Path(__file__).resolve().parents[2]
REPO='mevdschee/2048.c'
def fetch(url):
    request=urllib.request.Request(url,headers={'User-Agent':'NativeAgent-N07-source-evidence','Accept':'application/vnd.github+json'})
    with urllib.request.urlopen(request,timeout=30) as response: return response.read()
def main():
    info=json.loads(fetch('https://api.github.com/repos/'+REPO+'/commits/main'))
    commit=info['sha']; assert len(commit)==40 and all(c in '0123456789abcdef' for c in commit)
    target=(ROOT/'.tools/oss-games/2048.c'/commit).resolve()
    assert target.is_relative_to((ROOT/'.tools/oss-games').resolve())
    target.mkdir(parents=True,exist_ok=False)
    listing=json.loads(fetch('https://api.github.com/repos/'+REPO+'/contents?ref='+commit))
    names={row['name'] for row in listing if row['type']=='file'}
    license_name=next(n for n in ('LICENSE','LICENSE.txt','LICENSE.md') if n in names)
    records=[]
    for name in ['2048.c','README.md',license_name]:
        url='https://raw.githubusercontent.com/'+REPO+'/'+commit+'/'+name
        data=fetch(url); (target/name).write_bytes(data)
        records.append({'name':name,'url':url,'bytes':len(data),'sha256':hashlib.sha256(data).hexdigest()})
    provenance={'repository':'https://github.com/'+REPO,'commit':commit,'source_url':'https://github.com/'+REPO+'/blob/'+commit+'/2048.c','fetched_at':datetime.now(timezone.utc).isoformat(),'files':records,'executed':False}
    (target/'provenance.json').write_text(json.dumps(provenance,indent=2)+'\n',encoding='utf-8')
    print(json.dumps({'source_directory':str(target),'commit':commit,'files':records}))
if __name__=='__main__': main()

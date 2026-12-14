import json
import urllib.request
import urllib.error

class Client:
    def __init__(self, url="http://127.0.0.1:8765", timeout=300):
        self.url=url.rstrip("/")
        self.timeout=timeout
    def request(self, path, data=None, timeout=None):
        req=urllib.request.Request(self.url+path, data=json.dumps(data).encode() if data is not None else None,
                                   headers={"Content-Type":"application/json"})
        try:
            with urllib.request.urlopen(req,timeout=self.timeout if timeout is None else timeout) as response:
                return json.load(response)
        except urllib.error.HTTPError as error:
            text=error.read().decode()
            try: code=json.loads(text).get('code')
            except ValueError: code=None
            failure=RuntimeError(text); failure.code=code
            raise failure from error
    def tool(self, name, _timeout=None, **arguments):
        return self.request("/v1/tools/"+name,arguments,timeout=_timeout)
    def world(self): return self.request("/v1/world")

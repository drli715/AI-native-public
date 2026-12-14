"""Single-consumer persistent stdio client; direct ctypes remains available."""
from collections import deque
import ctypes
import json
from pathlib import Path
import subprocess


def pack(value):
    if not isinstance(value, ctypes.Structure):
        raise TypeError("expected a ctypes contract structure")
    return bytes(value).hex()


class CommandClient:
    def __init__(self, executable, role="player"):
        self.process = subprocess.Popen([str(Path(executable).resolve(strict=True)), "--stdio", "--role", role], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, encoding="ascii", shell=False)
        self.sequence = 0
        self.events = deque(maxlen=128)
        self.dropped_notifications = 0

    def _record_event(self, message):
        if len(self.events) == self.events.maxlen:
            self.dropped_notifications += 1
        self.events.append(message)

    def call(self, operation, *arguments):
        tokens = [str(operation), *(str(value) for value in arguments)]
        if any(not token or any(c.isspace() for c in token) for token in tokens):
            raise ValueError("command tokens cannot contain whitespace")
        self.sequence += 1
        line = f"{self.sequence} " + " ".join(tokens)
        limit=2*4194304+16384 if operation=="na_perception_publish" else 65536
        if len(line.encode("ascii")) > limit:
            raise ValueError("command frame exceeds %d bytes" % limit)
        self.process.stdin.write(line + "\n")
        self.process.stdin.flush()
        while True:
            raw = self.process.stdout.readline()
            if not raw:
                raise RuntimeError("native command host closed its output")
            message = json.loads(raw)
            if message.get("event") is True:
                self._record_event(message)
            elif message.get("id") == self.sequence:
                return message
            else:
                raise RuntimeError("unexpected response identity")

    def read_event(self):
        if self.events:
            return self.events.popleft()
        message = json.loads(self.process.stdout.readline())
        if message.get("event") is not True:
            raise RuntimeError("expected an event notification")
        return message

    def batch(self, requests):
        frames = []
        for operation, arguments in requests:
            tokens = [str(operation), *(str(value) for value in arguments)]
            if any(not token or any(c.isspace() for c in token) for token in tokens):
                raise ValueError("batch tokens cannot contain whitespace")
            self.sequence += 1
            frames.append(f"{self.sequence} " + " ".join(tokens))
        return self.call("batch", "\n".join(frames).encode("ascii").hex())

    def close(self):
        if self.process.stdin:
            self.process.stdin.close()
        try:
            self.process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.process.terminate()
            self.process.wait(timeout=5)
        self.process.stdout.close()
        self.process.stderr.close()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()

"""Local voice load test. Requires Python 3, psutil and release binaries."""
import json
import os
from pathlib import Path
import secrets
import socket
import subprocess as sp
import tempfile
import time
import psutil

root = Path(__file__).resolve().parents[1]
client = root / 'build/windows/x64/release/svc-load.exe'
relay = root / 'dist/relay/BeFM-Relay.exe'


def sample(proc):
    t = proc.cpu_times()
    return t.user + t.system, proc.memory_info().rss


def run(mode, speakers, zone, seconds, dtx=True):
    with tempfile.TemporaryDirectory(dir=root/'build') as tmp:
        key = secrets.token_hex(32)
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
            sock.bind(('127.0.0.1', 0))
            port = sock.getsockname()[1]
        config = Path(tmp)/'relay_config.json'
        config.write_text(json.dumps(dict(masterSecret=key, bindPort=port)))
        server = None
        try:
            if mode == 'relay':
                server = sp.Popen([relay, config], cwd=tmp, creationflags=sp.CREATE_NO_WINDOW)
                time.sleep(.35)
                if server.poll() is not None:
                    raise RuntimeError('Relay failed to start')
                monitor = psutil.Process(server.pid)
            with sp.Popen([client], stdin=sp.PIPE, stdout=sp.PIPE, text=True,
                          creationflags=sp.CREATE_NO_WINDOW) as p:
                p.stdin.write(json.dumps(dict(mode=mode, key=key, port=port,
                              speakers=speakers, zone=zone, seconds=seconds, dtx=dtx))+'\n')
                p.stdin.close()
                if p.stdout.readline().strip() != 'READY':
                    raise RuntimeError('Client initialization failed')
                if server:
                    start = sample(monitor)
                if p.stdout.readline().strip() != 'END':
                    raise RuntimeError('Client run failed')
                if server:
                    end = sample(monitor)
                row = json.loads(p.stdout.readline())
                if p.wait() != 0:
                    raise RuntimeError('Client exit error')
                if server:
                    row.update(relay_cpu_pct=round(100*(end[0]-start[0])/os.cpu_count()/row['seconds'], 3),
                               relay_end_rss_MiB=round(end[1]/2**20, 2))
                if row['invalid'] or row['send_errors'] or (speakers and not row['sent']):
                    raise RuntimeError(row)
                if mode == 'relay' and row['bds_audio_B']:
                    raise RuntimeError('Unexpected BDS audio')
                return row
        finally:
            if server:
                server.terminate()
                server.wait()


if __name__ == '__main__':
    import sys
    if '--extended' in sys.argv:
        with (root/'build/voice-extended.jsonl').open('w') as log:
            for speakers, duration, dtx in [(40, 15, False), (10, 60, True)]:
                row = run('relay', speakers, 40, duration, dtx)
                print(json.dumps(row), flush=True)
                print(json.dumps(row), file=log, flush=True)
        sys.exit()
    with (root/'build/voice-load.jsonl').open('w') as log:
        for mode in ['relay', 'raknet']:
            for speakers, zone in [(0,40),(1,40),(5,40),(10,40),(20,40),(40,40),(10,10)]:
                row = run(mode, speakers, zone, 10 if mode == 'relay' else 4)
                print(json.dumps(row), flush=True)
                print(json.dumps(row), file=log, flush=True)

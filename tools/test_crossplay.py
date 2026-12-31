#!/usr/bin/env python3
"""Plays real online matches between a Windows and a Linux build, for a Windows machine with WSL.

    python tools/test_crossplay.py --windows build/dojo.exe --windows-disc DISC.bin --linux /home/me/dojo/build/dojo
                                   --linux-disc /home/me/DISC.bin [--mode direct|quick|koth] [--seconds 60]

The games run hidden, with random inputs from different seeds, against a matchmaker of their own in WSL (never the
real one). Each settled field's hash (src/sharedstate.c) is compared between the players, as the game does itself; it
fails on a difference, on a desync either game reports, or when too few fields were compared. koth: a third player
(Windows) waits on the hill and watches. The Linux paths are WSL's own.
"""
import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parent.parent


def wsl(command, **kwargs):
    return subprocess.Popen(['wsl.exe', '-e', 'bash', '-c', command], stdin=subprocess.PIPE, **kwargs)


def wsl_output(command):
    return subprocess.run(['wsl.exe', '-e', 'bash', '-c', command], capture_output=True, text=True).stdout


def matches(text):
    """match -> field -> the hash there, of the matches in a log: played (each settled field) or watched."""
    found = {}
    for part in re.split(r'online: match (?=\d+ against)', text)[1:]:
        found.setdefault(part.split()[0], {}).update(re.findall(r'netplay: settled field (\d+) hash ([0-9a-f]+)', part))
    for match, field, value in re.findall(r'watch: match (\d+) field (\d+) hash ([0-9a-f]+)', text):
        found.setdefault(match, {})[field] = value
    return found


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--windows', required=True)
    p.add_argument('--windows-disc', required=True)
    p.add_argument('--linux', required=True)
    p.add_argument('--linux-disc', required=True)
    p.add_argument('--mode', choices=('direct', 'quick', 'koth'), default='direct')
    p.add_argument('--seconds', type=int, default=60)
    p.add_argument('--port', type=int, default=17777)
    p.add_argument('--seed', type=int, default=1)
    p.add_argument('--rules', type=int, default=0, help='the rules and mods both players have on (DOJO_RULES)')
    p.add_argument('--keep', type=Path, help='a folder to leave the logs in')
    args = p.parse_args()

    address = wsl_output('hostname -I').split()[0]
    folder = args.keep or Path(tempfile.mkdtemp(prefix='dojo-crossplay-'))
    folder.mkdir(parents=True, exist_ok=True)
    common = dict(DOJO_HIDDEN='1', DOJO_RULES=str(args.rules), DOJO_RENDERER='software', DOJO_HASH_EVERY='60', DOJO_DUMP_DESYNC='1',
                  DOJO_QUICK_MAX_PING='1000', DOJO_EXIT_FIELD='1000000',
                  DOJO_PRESS=','.join('%d:x' % f for f in range(60, 40000, 70)), DOJO_SERVER='%s:%d' % (address, args.port), SDL_AUDIODRIVER='dummy')
    online = {'direct': ('host', 'connect:%s' % address), 'quick': ('quick', 'quick'),
              'koth': ('koth', 'koth', 'koth')}[args.mode]
    linux_dir = wsl_output('mktemp -d /tmp/dojo-crossplay-XXXXXX').strip()
    processes, logs = [], []

    def start_linux(name, command, env):
        # (it ends when this end closes its standard input: ending wsl.exe alone would leave it running)
        line = '%s %s & game=$!; read -r _; kill $game; wait $game 2>/dev/null' % (
            ' '.join('%s=%s' % (k, shlex.quote(v)) for k, v in env.items()), command)
        log = folder / (name + '.log')
        logs.append(log)
        with log.open('wb') as f:
            processes.append(wsl('cd %s && %s' % (linux_dir, line), stdout=f, stderr=subprocess.STDOUT))

    try:
        server = '$(wslpath %s)' % shlex.quote(str(ROOT / 'server/matchmaker.py'))
        start_linux('server', 'python3 ' + server, {'PORT': str(args.port)})
        logs.pop()
        time.sleep(1)
        for i, action in enumerate(online):
            env = dict(common, DOJO_ONLINE=action, DOJO_PRESS_TICKS=str(args.seed * 100 + i))
            if i == 0:
                start_linux('linux', '%s %s' % (shlex.quote(args.linux), shlex.quote(args.linux_disc)),
                            dict(env, SDL_VIDEODRIVER='dummy'))
            else:
                work = folder / ('windows%d' % i)
                work.mkdir(exist_ok=True)
                logs.append(folder / ('windows%d.log' % i))
                with logs[-1].open('wb') as f:
                    command = [os.path.abspath(args.windows), os.path.abspath(args.windows_disc)]
                    processes.append(subprocess.Popen(command, cwd=work, env=dict(os.environ, **env),
                                                      stdin=subprocess.PIPE, stdout=f, stderr=subprocess.STDOUT))
        end = time.monotonic() + args.seconds
        while time.monotonic() < end and all(q.poll() is None for q in processes):
            time.sleep(.5)
        stopped = [i for i, q in enumerate(processes) if q.poll() is not None]
    finally:
        for q in processes[2:]:
            if q.poll() is None:
                q.terminate()
        for q in processes[:2]:
            try:
                q.stdin.close()
                q.wait(timeout=10)
            except (OSError, subprocess.TimeoutExpired):
                q.kill()
        # The states it dumped, for tools/statediff.py.
        wsl_output('cp %s/*.bin "$(wslpath %s)" 2>/dev/null; rm -rf %s' % (
            linux_dir, shlex.quote(str(folder)), linux_dir))

    texts = [log.read_text(errors='replace') for log in logs]
    failures = ['process %s stopped early' % stopped] if stopped else []
    for log, text in zip(logs, texts):
        for line in text.splitlines():
            if re.search(r'desync|differs|wants another', line, re.I):
                failures.append('%s: %s' % (log.name, line))
    compared, differ = {}, 0
    played = [matches(t) for t in texts]
    for i, log in enumerate(logs[1:], 1):
        compared[log.stem] = 0
        for match in set(played[0]) & set(played[i]):
            a, b = played[0][match], played[i][match]
            both = set(a) & set(b)
            compared[log.stem] += len(both)
            differ += sum(a[f] != b[f] for f in both)
    start = [re.findall(r'starting state is ready \(\d+ fields, hash ([0-9a-f]+)\)', t)[:1] for t in texts]
    print('starting states:', start)
    # (the game's states, main.h's GS_ names: 10 and on is a bout)
    print('phases:', ' '.join(dict.fromkeys(re.findall(r'game state (\d+)', texts[0]))))
    print('matches: %s; fields compared with the Linux game: %s, different: %d' % (
        [len(m) for m in played], compared, differ))
    if differ:
        failures.append('%d settled fields differ' % differ)
    if min(compared.values()) < 5:
        failures.append('too few fields compared to tell')
    print('logs in', folder)
    print('\n'.join(['FAIL'] + failures) if failures else 'PASS: a Windows and a Linux player stayed in step')
    sys.exit(1 if failures else 0)


if __name__ == '__main__':
    main()

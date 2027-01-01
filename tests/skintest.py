#!/usr/bin/env python3
"""skintest: regression and Winamp-fidelity tests for foo_winamp_skins over a selected list of skins.

Runs the same from WSL (python3) and Windows (py -3). The skin list and accepted numbers are in
../skintest/skins.txt, next to the skin art (goldens, captures), outside the repo. See BUILD.md ("Skin tests") for the
workflow. Exit codes: 0 everything passed, 1 a check failed, 2 a setup problem.

  skintest.py check [skin ...] [--fb2k x64|x86|both] [--no-batch] [--reuse] [-v]
  skintest.py fb2k [x64|x86|both] [skin ...]       foobar2000 checks only
  skintest.py add <skin> ... [--wait secs]          capture in Winamp, add as pending, check
  skintest.py recapture [skin ...] [--wait secs]    capture again in Winamp, check
  skintest.py remask [skin ...] [--fb2k x64|x86|both]  new default masks applied to the last captures (no capture)
  skintest.py accept <skin ...|--all> [--gate golden,winamp,batch,fb2k] [--note text]
  skintest.py show <skin> [window] [--gate g]       zoomed crops of the differences of the last run
  skintest.py list
  skintest.py stabilize [skin ...] [--arch x64] [--runs 3]  mask what changes between foobar2000 runs by itself
  skintest.py fb2k-setup [x64|x86|both] [--from <profile dir>]
"""
import argparse
import json
import math
import ntpath
import os
import re
import shutil
import sqlite3
import struct
import subprocess
import sys
import time
import uuid
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import pngimg  # noqa: E402

TESTS = Path(__file__).resolve().parent
REPO = TESTS.parent
WS = REPO.parent  # the workspace: skins, captures, Winamp, foobar2000 test installs
DATA = Path(os.environ.get('SKINTEST_DATA', WS / 'skintest'))  # goldens, test installs, runs (skin art: not in git)
CAPTURES = DATA / 'winamp_captures'
SKIN_DIRS = {'modern': WS / 'skins_modern', 'classic': WS / 'skins_classic'}
WINAMP = WS / 'winamp-portable'
# the first four .mp3 files: the "tracks" state. vis-test's first four, the Tones cut to 22.1 s (from 22.5): Winamp
# truncates each length to whole seconds and adds those, foobar2000 rounds each and the exact sum: both show 0:22 and
# a 1:26 playlist total (a Tones track at 22.0 to 22.16 s)
TRACKS = Path(os.environ.get('SKINTEST_TRACKS', DATA / 'tracks'))
BUILD = REPO / 'unix' / 'build-x64'
MANIFEST = DATA / 'skins.txt'
BATCH_DIR = DATA / 'batch'  # accepted harness reports (they quote skin text: kept out of the repo)
GOLDENS = DATA / 'goldens'
FB2K_GOLDENS = DATA / 'fb2k_goldens'
RUNS = DATA / 'runs'
LAST = RUNS / 'last.json'
DIFFS = RUNS / 'diffs'  # [<skin>]_<window>_<src>_<dst>.png: current | reference | difference, only where they differ

IS_WIN = os.name == 'nt'
GATES = ('golden', 'winamp', 'batch', 'fb2k')
PARTS_ZIP = 'foo_winamp_skins-parts.zip'
ARCHS = {'x64': ('foobar2000_x64', 'user-components-x64', 'x64'), 'x86': ('foobar2000_x32', 'user-components', 'Win32')}
# foobar2000's core setting for the selected user interface (a GUID blob)
FB2K_UI_VAR = 'cfg_var.094A28DA-C6E8-4392-BAF1-AD0F29E5B303'
# cfg_modern_store (src/common/guids.h): per-skin state of the modern UI - open windows, positions, layouts, the
# skins' own script data (e.g. "first start done"). Left out of test profiles: every skin starts as on its first
# use, as Winamp's captures do (winamp_capture restores clean Settings).
MODERN_STORE_VAR = 'cfg_var.754669DE-96CF-4CE6-AE24-F91D478EC1D6'
AUTOSCROLL_VAR = 'cfg_var.5B0E7C2A-9D41-4F3B-8E62-1A7C9D30B4E5'  # cfg_autoscroll
# Our settings that match a Winamp.ini [Winamp] value (src/common/config.cpp <- guids.h), set in the test profiles
# from Winamp's Settings.clean so both programs show the same: (our cfg_var, Winamp key, Winamp value -> ours)
WINAMP_SETTINGS = [
    ('cfg_var.1F6EB506-B51F-47E3-800E-3DE1BB3195D4', 'bifont', int),                        # title in the skin's bitmap font
    ('cfg_var.1E770573-31BE-477E-8008-186C79850F2B', 'bifont_alt', int),
    ('cfg_var.2F94C1D7-8B3E-4A60-B1C2-D58E7A0346F9', 'custom_plfont', lambda x: 1 - int(x)),     # playlist font: the skin's or the custom one
    ('cfg_var.B7E2093A-4C61-4D8E-9F05-6A1D3E8C27B1', 'pe_fontsize', int),
    ('cfg_var.DA40491A-0478-4424-B50B-DA6FF05BF627', 'pe_width', lambda x: int(x) - 275),            # playlist size beyond 275x116
    ('cfg_var.D758F65C-82CA-4EBA-BD1E-8010E719323A', 'pe_height', lambda x: int(x) - 116),
    ('cfg_var.E78B1856-403C-44AD-8DFA-640B013663CE', 'timeleftmode', int),
    ('cfg_var.7F8A4DEC-A90E-468F-80C2-C959E61BBC45', 'dsize', int),
]
PL_FONT_VAR = 'cfg_var.E05A7B42-1D9C-4F36-8E7B-3C2A61F9D850'  # playlist_custom_font
EQ_VALUES_VAR = 'cfg_var.99DB8825-5EC7-4740-B293-CF0643FF38FF'  # eq_values: "preamp,b1..b10", 0..100 (50 = 0 dB)
# pl_font_smooth: on, as Winamp always draws the classic playlist (draw.cpp: DRAFT_QUALITY, the system's smoothing)
PL_FONT_SMOOTH_VAR = 'cfg_var.6D1F84B3-A25C-4E97-8B10-F43C2E7D5A68'


def eq_values(ini):
    """Winamp's EQ (preamp, eq_data: levels 0..63, 0 = +12 dB) as our eq_values (modern_ui.cpp from_wa_level)."""
    levels = [ini.get('preamp', '31')] + ini.get('eq_data', ','.join(['31'] * 10)).split(',')[:10]
    return ','.join(str(100 - (int(l) * 100 + 62) // 63) for l in levels)
FORMAT_VARS = ('cfg_var.85F29194-3EA4-434A-8835-D5395C4EA5F7', 'cfg_var.D64347C5-8AC9-4054-BA28-A0AA4F2BF3E0')  # main, playlist
# The title as Winamp shows it: classic main window "<n>. <artist> - <title> (<length>)  ***  " (our default format,
# None), modern skins' song title "<artist> - <title>"
MAIN_TITLE_FORMAT = {'classic': None, 'modern': '[%artist% - ]%title%'}
# Our user interface (src/common/guids.h ui_module), for both engines; the engine it starts with (cfg_modern_engine)
UI_GUID = 'd9066571-6646-4cff-be8d-7a01998ab531'
ENGINE_VAR = 'cfg_var.741A3BD2-859F-4553-93C6-24ECD24BA866'
KINDS = ('classic', 'modern')
# what a test profile keeps of the profile it's made from (settings only: no playlists, library, other components)
PROFILE_KEEP = ('config.sqlite', 'configuration', 'theme.fth', 'version.txt', 'config.fb2k-dsp')


class SetupError(Exception):
    pass


# --- paths and running the Windows tools ------------------------------------------------------------

_winpaths = {}


def winpath(p):
    """A path as the Windows tools take it."""
    p = str(p)
    if IS_WIN:
        return p
    if p not in _winpaths:
        # under the workspace (one mount): from its own Windows path, without a wslpath process each
        ws, rel = str(WS), os.path.relpath(p, WS) if p.startswith(str(WS) + '/') else None
        if rel and not rel.startswith('..'):
            _winpaths[p] = winpath(ws).rstrip('\\') + '\\' + rel.replace('/', '\\')
        else:
            _winpaths[p] = subprocess.run(['wslpath', '-w', p], capture_output=True, text=True, check=True).stdout.strip()
    return _winpaths[p]


# what each tool is built from (src/modern is compiled into modern_harness)
TOOL_SOURCES = {
    'modern_harness': [REPO / 'unix' / 'harness' / 'modern_harness.cpp', REPO / 'src' / 'modern'],
    'winamp_capture': [REPO / 'unix' / 'harness' / 'winamp_capture.cpp', REPO / 'unix' / 'harness' / 'capture_util.h'],
    'fb2k_capture': [REPO / 'unix' / 'harness' / 'fb2k_capture.cpp', REPO / 'unix' / 'harness' / 'capture_util.h'],
    'sandbox_window': [REPO / 'unix' / 'harness' / 'sandbox_window.cpp'],
}


def newest_source(paths, skip=()):
    t = 0.0
    for p in paths:
        files = [p] if p.is_file() else [f for f in p.rglob('*') if f.suffix in ('.cpp', '.h', '.inc', '.rc') and not any(x in f.parts for x in skip)]
        for f in files:
            t = max(t, f.stat().st_mtime)
    return t


def build(target, build_dir=BUILD):
    """Rebuilds a target in WSL; on Windows the tools come from the WSL build, so a stale one is a setup error."""
    if IS_WIN:
        raise SetupError(f'{target} is older than its sources: rebuild in WSL (cmake --build {build_dir.relative_to(REPO).as_posix()} --target {target})')
    print(f'building {target} ({build_dir.name})...', file=sys.stderr)
    r = subprocess.run(['cmake', '--build', str(build_dir), '--target', target], capture_output=True, text=True)
    if r.returncode != 0:
        raise SetupError(f'build of {target} failed:\n' + '\n'.join(l for l in r.stdout.splitlines() if 'error' in l)[:1500])


_fresh = set()


def parts_differ(z):
    """What differs between the parts zip z and parts/ (by name and CRC, so added, removed, renamed and edited files
    all count, whatever their times); '' when they match."""
    import zipfile
    import zlib
    if not z.exists():
        return 'missing'
    want = {f.relative_to(REPO / 'parts').as_posix(): zlib.crc32(f.read_bytes())
            for f in (REPO / 'parts').rglob('*') if f.is_file()}
    try:
        with zipfile.ZipFile(z) as zf:
            have = {i.filename: i.CRC for i in zf.infolist() if not i.is_dir()}
    except zipfile.BadZipFile:
        return 'not a zip'
    diff = sorted(n for n in want.keys() | have.keys() if want.get(n) != have.get(n))
    return ', '.join(diff[:5]) + (f' (+{len(diff) - 5})' if len(diff) > 5 else '')


def ensure_parts(build_dir):
    """The parts zip next to a build's DLL and harness (unix/CMakeLists.txt parts_zip) rebuilt when it doesn't hold
    what parts/ does; the C++ freshness checks don't see those files."""
    z = build_dir / PARTS_ZIP
    diff = parts_differ(z)
    if not diff:
        return
    if IS_WIN or not (build_dir / 'build.ninja').exists():
        raise SetupError(f'{z} differs from parts/ ({diff}): rebuild it')
    z.unlink(missing_ok=True)  # ninja goes by times: a file restored with an old time wouldn't rebuild it
    build('parts_zip', build_dir)
    diff = parts_differ(z)
    if diff:
        raise SetupError(f'{z} still differs from parts/ after building parts_zip ({diff})')
    print(f'{PARTS_ZIP}: rebuilt in {build_dir.name}', file=sys.stderr)


def tool(name):
    exe = BUILD / (name + '.exe')
    if name not in _fresh:
        if not exe.exists() or exe.stat().st_mtime < newest_source(TOOL_SOURCES[name], skip=('ui',)):
            build(name)
        if name == 'modern_harness':
            ensure_parts(BUILD)
        _fresh.add(name)
    return exe


# Windows Sandbox: the tools that take over the desktop run there while its agent (sandbox/agent.ps1, started by the
# .wsb "skintest.py sandbox" writes) is alive, so the user's desktop stays free. SKINTEST_SANDBOX=0: never,
# =1: required (a setup error without it).
SANDBOX = DATA / 'sandbox'
SANDBOX_TOOLS = ('fb2k_capture', 'winamp_capture')
_sandbox_said = set()


def capture_work_area(skin):
    """The work area ("l,t,r,b") the skin's captures run in, for its plan (modern_harness --modes --workarea): skins
    size their windows to it (Bento_patched's main window: 0.85 of its height), so the click points and masks are made
    for the windows at that size. The sandbox's (skintest.wsb -WorkArea) when it runs, else the skin's last Winamp
    capture's ("#workarea" in windows.txt); None: the harness's default (1920x1080)."""
    wsb = SANDBOX / 'skintest.wsb'
    if sandbox_on() and wsb.exists():
        if w := re.search(r'-WorkArea (\d+,\d+,\d+,\d+)', wsb.read_text(encoding='utf-8', errors='replace')):
            return w.group(1)
    wf = CAPTURES / skin / 'windows.txt'
    if wf.exists():
        for ln in wf.read_text(encoding='utf-8', errors='replace').splitlines():
            f = ln.split('\t')
            if f[0] == '#workarea' and len(f) > 1 and re.fullmatch(r'-?\d+,-?\d+,\d+,\d+', f[1]):
                return f[1]
    return None


def sandbox_on():
    want = os.environ.get('SKINTEST_SANDBOX', '')
    if want == '0':
        return False
    alive = SANDBOX / 'agent.alive'
    on = alive.exists() and abs(time.time() - alive.stat().st_mtime) < 5
    if want == '1' and not on:
        raise SetupError('SKINTEST_SANDBOX=1 but no sandbox agent: start the sandbox (skintest.py sandbox)')
    return on


# One capture run at a time (foobar2000 or Winamp): they share the profile templates (runs/fb2k-<arch>-template*,
# rebuilt by each run) and the sandbox's single job file, so a second run started meanwhile changes what the first
# one's later starts load (a run's template with only its own skins' windows saved open: the first run's other skins
# then opened only their default windows). The lock file names its holder and is touched while it runs; a run started
# meanwhile waits for it (queued: the next to find it free goes on), and one left by a stopped run is taken over once
# it's stale.
CAPTURE_LOCK = RUNS / 'capture.lock'
CAPTURE_LOCK_STALE = 60  # s without a touch
_capture_lock_depth = [0]


def capture_lock(fn):
    """Decorator: fn runs holding CAPTURE_LOCK (nested calls in this process share it), waiting while another live
    run holds it."""
    import functools
    import threading

    @functools.wraps(fn)
    def wrapped(*a, **kw):
        if _capture_lock_depth[0]:
            return fn(*a, **kw)
        RUNS.mkdir(parents=True, exist_ok=True)
        me = f'{os.getpid()} {" ".join(sys.argv[1:])[:200]}'
        said = ''
        while True:
            try:
                fd = os.open(CAPTURE_LOCK, os.O_CREAT | os.O_EXCL | os.O_WRONLY)
                break
            except FileExistsError:
                pass
            try:
                age = time.time() - CAPTURE_LOCK.stat().st_mtime
                holder = CAPTURE_LOCK.read_text(encoding='utf-8', errors='replace').strip()
            except OSError:
                continue  # released meanwhile: try again
            if age > CAPTURE_LOCK_STALE:
                CAPTURE_LOCK.unlink(missing_ok=True)  # left by a stopped run
                continue
            if holder != said:
                said = holder
                print(f'waiting for another capture run (skintest {holder})', file=sys.stderr, flush=True)
            time.sleep(2)
        os.write(fd, me.encode('utf-8'))
        os.close(fd)
        stop = threading.Event()

        def touch():
            while not stop.wait(10):
                try:
                    os.utime(CAPTURE_LOCK)
                except OSError:
                    pass
        threading.Thread(target=touch, daemon=True).start()
        _capture_lock_depth[0] += 1
        try:
            return fn(*a, **kw)
        finally:
            _capture_lock_depth[0] -= 1
            stop.set()
            CAPTURE_LOCK.unlink(missing_ok=True)
    return wrapped


def run_in_sandbox(name, exe, args, timeout, env):
    """run_tool in the sandbox: a job for its agent, waited for; a CompletedProcess, None on timeout."""
    if name not in _sandbox_said:
        _sandbox_said.add(name)
        print(f'{name}: running in Windows Sandbox', file=sys.stderr)
    # a minimized sandbox doesn't draw (no foreground window there: the captures stall): restored first, and
    # again whenever it's minimized while the job runs
    def keep_shown():
        r = run_tool('sandbox_window', [], timeout=30)
        if r is not None and r.returncode == 1:
            print(f'{name}: {r.stdout.strip()}', file=sys.stderr)
            time.sleep(2)  # its desktop drawn again
    keep_shown()
    jobs = SANDBOX / 'jobs'
    jobs.mkdir(parents=True, exist_ok=True)
    for f in jobs.iterdir():  # results of jobs whose skintest was stopped
        if f.suffix in ('.out', '.err', '.exit') and time.time() - f.stat().st_mtime > 600:
            f.unlink(missing_ok=True)
    jid = f'{os.getpid()}-{time.time_ns()}'
    base = jobs / jid
    # the heartbeat: rewritten while this process waits; the agent kills the job (with its children) once it stops
    # changing, so stopping skintest stops the capture too. Written first: a new file is seen late in the sandbox.
    beat = jobs / 'client.beat'
    n = [0]

    def heartbeat():
        n[0] += 1
        try:
            beat.write_text(f'{jid} {n[0]}')
        except OSError:
            pass
    heartbeat()
    # one fixed job file, rewritten (the sandbox sees new files late, new contents at once: agent.ps1)
    (jobs / 'job.json').write_text(json.dumps({'id': jid, 'exe': exe if isinstance(exe, str) else winpath(exe),
                                               'cmdline': subprocess.list2cmdline([str(a) for a in args]), 'env': env or {}}), encoding='utf-8')
    end = time.time() + timeout
    ext = base.with_suffix('.exit')

    def cancel():
        (jobs / 'cancel.txt').write_text(jid)
        for _ in range(150):
            if ext.exists():
                break
            time.sleep(0.1)
        time.sleep(0.1)
        # what the tool printed until it was stopped, kept for the diagnosis (the caller only learns of the timeout)
        for suf in ('.out', '.err'):
            f = base.with_suffix(suf)
            if f.exists():
                RUNS.mkdir(parents=True, exist_ok=True)
                shutil.copy2(f, RUNS / f'{name}_timeout{suf}')
                print(f'{name}: its output until the timeout: {RUNS / f"{name}_timeout{suf}"}', file=sys.stderr)
        for suf in ('.out', '.err', '.exit'):
            base.with_suffix(suf).unlink(missing_ok=True)
    last = shown = time.time()
    try:
        while not ext.exists():
            if time.time() > end:
                cancel()
                return None
            if not (SANDBOX / 'agent.alive').exists() or time.time() - (SANDBOX / 'agent.alive').stat().st_mtime > 30:
                raise SetupError(f'{name}: the sandbox agent stopped (closed sandbox?)')
            if time.time() - last >= 1:
                heartbeat()
                last = time.time()
            if time.time() - shown >= 5:
                keep_shown()
                shown = time.time()
            time.sleep(0.2)
    except KeyboardInterrupt:
        print(f'{name}: stopping the sandbox job', file=sys.stderr)
        cancel()
        raise
    time.sleep(0.1)
    read = lambda suf: base.with_suffix(suf).read_text(encoding='utf-8', errors='replace') if base.with_suffix(suf).exists() else ''
    r = subprocess.CompletedProcess([name] + list(args), int(read('.exit').strip() or -1), read('.out'), read('.err'))
    for suf in ('.out', '.err', '.exit'):
        base.with_suffix(suf).unlink(missing_ok=True)
    return r


def list_args(paths, list_file):
    """The skin paths for a capture tool: as arguments, or for more than 20 in list_file passed as --list (a long
    command line fails to start; the sandbox agent: "The filename or extension is too long")."""
    if len(paths) <= 20:
        return list(paths)
    list_file.write_text('\r\n'.join(paths) + '\r\n', encoding='utf-8', newline='')
    return ['--list', winpath(list_file)]


def run_tool(name, args, timeout, env=None):
    if name in SANDBOX_TOOLS and sandbox_on():
        return run_in_sandbox(name, tool(name), args, timeout, env)
    cmd = [str(tool(name))] + [str(a) for a in args]
    e = dict(os.environ)
    if env:
        e.update(env)
        if not IS_WIN:
            e['WSLENV'] = ':'.join(filter(None, [os.environ.get('WSLENV', '')] + list(env)))
    try:
        r = subprocess.run(cmd, capture_output=True, timeout=timeout, env=e)
    except subprocess.TimeoutExpired:
        return None
    r.stdout = r.stdout.decode('utf-8', 'replace')
    r.stderr = r.stderr.decode('utf-8', 'replace')
    return r


# --- the skin list (skintest/skins.txt) -------------------------------------------------------------

class Manifest:
    """skintest/skins.txt: INI-like. A [section] per skin with file, status (pending/accepted), note, and accepted
    values: winamp.<window> / fb2k.<window> (pixels differing from Winamp), mask.winamp.<window> /
    mask.fb2k.<window> (x,y,w,h rectangles separated by spaces, excluded from comparisons), tolerance.fb2k.<window>
    (pixels a foobar2000 capture may differ from its golden: a window animating on its own), merge (windows compared
    as one picture: merge_groups). Anything after ';'
    is a comment, kept when the tool rewrites the file."""

    def __init__(self, path=MANIFEST):
        self.path = path
        self.header = []
        self.skins = {}  # name -> {'comments': [...], 'values': {key: [value, comment]}}
        if not path.exists():
            return
        cur = None
        for line in path.read_text(encoding='utf-8').splitlines():
            s = line.strip()
            m = re.fullmatch(r'\[(.+)\]', s)
            if m:
                cur = self.skins.setdefault(m.group(1), {'comments': [], 'values': {}})
            elif cur is None:
                self.header.append(line)
            elif s.startswith((';', '#')):
                cur['comments'].append(s)
            elif '=' in s:
                k, v = s.split('=', 1)
                v, _, c = v.partition(';')
                cur['values'][k.strip()] = [v.strip(), c.strip()]

    def get(self, skin, key, default=None):
        v = self.skins.get(skin, {}).get('values', {}).get(key)
        return v[0] if v else default

    def set(self, skin, key, value):
        vals = self.skins.setdefault(skin, {'comments': [], 'values': {}})['values']
        if value is None:
            vals.pop(key, None)
        elif key in vals:
            vals[key][0] = str(value)
        else:
            vals[key] = [str(value), '']

    def keys(self, skin, prefix):
        return {k[len(prefix):]: v[0] for k, v in self.skins.get(skin, {}).get('values', {}).items() if k.startswith(prefix)}

    def masks(self, skin, gate, key):
        # a tracks-state window without masks of its own takes its idle window's: it differs from Winamp where
        # that one does, and its sheet isn't drawn while the idle window's shows the same (as_idle)
        keys = panel_keys(key) + (panel_keys(key[len('tracks:'):]) if key.startswith('tracks:') else [])
        v = next((x for x in (self.get(skin, f'mask.{gate}.{k}') for k in keys) if x), None)
        if not v:
            return []
        return [tuple(int(n) for n in r.split(',')) for r in v.split()]

    def kind(self, skin):
        return 'modern' if self.get(skin, 'file', '').lower().endswith('.wal') else 'classic'

    def save(self):
        order = {'file': 0, 'status': 1, 'note': 2}
        out = list(self.header)
        while out and not out[-1].strip():
            out.pop()
        for name, sk in self.skins.items():
            out += ['', f'[{name}]'] + sk['comments']
            keys = sorted(sk['values'], key=lambda k: (order.get(k, 3), k.split('.')[0] == 'mask', k.lower()))
            for k in keys:
                v, c = sk['values'][k]
                line = f'{k:<24} = {v}'
                out.append(f'{line:<40} ; {c}' if c else line)
        self.path.write_text('\n'.join(out) + '\n', encoding='utf-8', newline='\n')


# --- comparing in parallel --------------------------------------------------------------------------------

COMPARE_JOBS = int(os.environ.get('SKINTEST_JOBS') or os.cpu_count() or 1)
WORKER_M = None  # the manifest, for the worker processes (forked: shared, not pickled)


class SkinItems:
    """One skin's results in a worker: Results.add's items, merged into the run's Results in skin order."""
    def __init__(self):
        self.items = []

    def add(self, skin, gate, key, state, msg='', **extra):
        self.items.append(dict(skin=skin, gate=gate, key=key, state=state, msg=msg, **extra))


def per_skin(res, fn, jobs):
    """fn(*job) for every job (one per skin) in worker processes (PNG decoding is pure Python: threads would
    share one core), results appended in the jobs' order."""
    global WORKER_M
    WORKER_M = res.m
    if COMPARE_JOBS <= 1 or len(jobs) <= 1:
        for j in jobs:
            res.items += fn(*j)
        return
    import multiprocessing
    from concurrent.futures import ProcessPoolExecutor
    with ProcessPoolExecutor(min(len(jobs), COMPARE_JOBS), mp_context=multiprocessing.get_context('fork')) as ex:
        for items in ex.map(fn, *zip(*jobs)):
            res.items += items


# --- results ------------------------------------------------------------------------------------------

class Results:
    def __init__(self, manifest):
        self.m = manifest
        self.items = []  # dicts: skin, gate, key, state (pass/fail/new/info), msg, ...

    def add(self, skin, gate, key, state, msg='', **extra):
        self.items.append(dict(skin=skin, gate=gate, key=key, state=state, msg=msg, **extra))

    def failing(self):
        return [i for i in self.items if i['state'] in ('fail', 'new') and self.m.get(i['skin'], 'status') == 'accepted']

    def report(self, verbose, started):
        news = {}  # (skin, gate) -> [item]: new windows are listed one line per skin and gate
        for i in self.items:
            pending = self.m.get(i['skin'], 'status') != 'accepted'
            if i['state'] == 'pass' and not verbose:
                continue
            golden = i['gate'] == 'golden' or i['gate'].endswith(':golden')
            if pending and i['state'] == 'new' and golden and not verbose:
                continue  # a pending skin has no golden yet
            if i['state'] == 'new' and not verbose:
                news.setdefault((i['skin'], i['gate']), []).append(i)
                continue
            tag = {'pass': 'ok', 'fail': 'FAIL', 'new': 'NEW', 'info': 'info'}[i['state']]
            if pending and i['state'] in ('fail', 'new'):
                tag = 'pend'
            print(f"{tag:<5} {i['skin']}  {i['gate']}  {i['key']}{': ' + i['msg'] if i['msg'] else ''}")
        for (skin, gate), group in news.items():
            tag = 'pend' if self.m.get(skin, 'status') != 'accepted' else 'NEW'
            if 'px' in group[0]:
                what = ', '.join(f"{i['key']} {i['px']} px" for i in group)
            else:
                what = f"{len(group)} without {'golden' if 'golden' in gate else 'baseline'}: " + ', '.join(i['key'] for i in group)
            print(f'{tag:<5} {skin}  {gate}  {what}')
        n = {s: sum(1 for i in self.items if i['state'] == s) for s in ('pass', 'fail', 'new', 'info')}
        skins = len({i['skin'] for i in self.items})
        bad = self.failing()
        pend = sum(1 for i in self.items if i['state'] in ('fail', 'new') and self.m.get(i['skin'], 'status') != 'accepted')
        verdict = 'OK' if not bad else 'FAILED' if any(i['state'] == 'fail' for i in bad) else 'NEW RESULTS (review, then accept)'
        sheets = sum(1 for i in self.items if i.get('sheet'))
        if sheets:
            print(f'{sheets} difference sheets (current | reference | difference): {DIFFS}')
        print(f"skintest: {skins} skins, {len(self.items)} checks: {n['pass']} passed, {n['fail']} failed, {n['new']} new, {n['info']} info"
              f"{f', {pend} of them for pending skins (not counted)' if pend else ''} - {verdict} in {time.time() - started:.1f} s")
        return 1 if bad else 0

    def save(self):
        RUNS.mkdir(parents=True, exist_ok=True)
        old = json.loads(LAST.read_text(encoding='utf-8')) if LAST.exists() else {'items': []}
        done = {(i['skin'], i['gate'].split(':')[0] if i['gate'].startswith('fb2k') else i['gate'], i.get('arch')) for i in self.items}
        keep = [i for i in old['items'] if (i['skin'], i['gate'].split(':')[0] if i['gate'].startswith('fb2k') else i['gate'], i.get('arch')) not in done]
        LAST.write_text(json.dumps({'time': time.time(), 'items': keep + self.items}, indent=1), encoding='utf-8')


def load_last():
    if not LAST.exists():
        raise SetupError('no earlier run: run skintest check first')
    return json.loads(LAST.read_text(encoding='utf-8'))['items']


def png_area(path):
    """Pixels in a PNG (width x height from its header): a window shown by only one side differs everywhere."""
    if not path or not Path(path).exists():
        return 0
    h = Path(path).open('rb').read(24)
    return int.from_bytes(h[16:20], 'big') * int.from_bytes(h[20:24], 'big')


def unmasked_area(path, rects):
    """png_area less the pixels its masks cover: a window the other side lacks, masked whole, is left out
    (Ebonite's Notifier, shown on a track change: the harness never opens it)."""
    n = png_area(path)
    if not n or not rects:
        return n
    h = Path(path).open('rb').read(24)
    w, hh = int.from_bytes(h[16:20], 'big'), int.from_bytes(h[20:24], 'big')
    covered = set()
    for x, y, rw, rh in rects:
        for yy in range(max(0, y), min(hh, y + rh)):
            covered.update((xx, yy) for xx in range(max(0, x), min(w, x + rw)))
    return n - len(covered)


def score(res, skin, gate, key, px, accepted, tol=0, **extra):
    """A window against Winamp passes only when no pixel differs (masks aside; tol: the window's own run-to-run
    variation, in pixels). Anything else fails, whatever was accepted before: the accepted value (skins.txt, in
    pixels) is only shown, to tell a regression from an improvement."""
    if px <= tol:
        res.add(skin, gate, key, 'pass', f'{px} px differ (tolerance {tol})' if px else '', px=px, **extra)
        return
    was = ''
    if accepted is not None:
        a = int(float(accepted))
        was = f' (worse: accepted {a} px)' if px > a + tol else f' (improved: accepted {a} px)' if px < a - tol else ' (as accepted)'
    res.add(skin, gate, key, 'fail', f'{px} px differ{was}', px=px, **extra)


def golden_check(res, skin, gate, key, img, golden, rects=(), tolerance=0, sheet=True, **extra):
    gold, cur = file_bytes(golden), file_bytes(img)
    if gold is None:
        res.add(skin, gate, key, 'new', 'no golden image', image=str(img), golden=str(golden), **extra)
        return
    if cur is None:
        raise FileNotFoundError(img)
    if not rects and cur == gold:
        res.add(skin, gate, key, 'pass', image=str(img), golden=str(golden), **extra)
        return
    a, b = pngimg.load(golden, gold), pngimg.load(img, cur)
    pts, counted = pngimg.diff_points(a, b, rects)
    n, boxes = len(pts), pngimg.clusters(pts)
    if n and sheet:
        extra['sheet'] = diff_sheet(skin, gate, key, b, a, 'golden', rects, pts, counted)
    if n <= tolerance and a[:2] == b[:2]:
        res.add(skin, gate, key, 'pass', f'{n} px changed (tolerance {tolerance})' if n else '', image=str(img), golden=str(golden), **extra)
    else:
        size = '' if a[:2] == b[:2] else f', size {a[0]}x{a[1]} -> {b[0]}x{b[1]}'
        where = ', '.join(f'{x0},{y0}-{x1},{y1}' for x0, y0, x1, y1, _ in boxes[:3])
        res.add(skin, gate, key, 'fail', f'{n} px changed{size} at {where}', image=str(img), golden=str(golden), **extra)


def same_picture(p1, p2, rects=()):
    """Whether two PNGs show the same picture (masked rects aside)."""
    if not p1 or not p2 or not Path(p1).exists() or not Path(p2).exists():
        return False
    a, b = pngimg.load(p1), pngimg.load(p2)
    return a[:2] == b[:2] and not pngimg.diff_points(a, b, rects)[0]


def sheet_sources(gate):
    """A gate's (src, dst) for sheet names: what was captured and what it's compared with. The harness's renders
    are our engine alone ("engine"), foobar2000's captures the DLL in foobar2000 ("fb2k-x64")."""
    parts = gate.split(':')
    if parts[0] == 'fb2k':
        return f'fb2k-{parts[1]}', parts[2]
    return 'engine', gate


def sheet_path(skin, gate, key):
    src, dst = sheet_sources(gate)
    return DIFFS / f'[{skin}]_{fname(key)}_{src}_{dst}.png'


def clear_sheets(skin, gates):
    """Removes a skin's sheets of the gates about to be checked: a check writes one only where it finds a difference."""
    if not DIFFS.exists():
        return
    ends = tuple('_{}_{}.png'.format(*sheet_sources(g)) for g in gates)
    for d in (DIFFS,):
        if d.exists():
            for f in d.iterdir():
                if f.name.startswith(f'[{skin}]_') and f.name.endswith(ends):
                    f.unlink(missing_ok=True)  # listed, but gone by now (the Windows mount's listing lags)


def diff_sheet(skin, gate, key, cur, ref, what, rects=(), pts=None, counted=None):
    """Writes runs/diffs/[<skin>]_<window>_<src>_<dst>.png: cur | ref | difference with labels (cur, ref: loaded images).
    Returns its path."""
    if pts is None:
        pts, counted = pngimg.diff_points(ref, cur, rects)
    p = sheet_path(skin, gate, key)
    DIFFS.mkdir(parents=True, exist_ok=True)
    pngimg.save(p, *pngimg.sheet(cur, ref, [sheet_sources(gate)[0], what, f'difference: {len(pts)} px'], rects, pts=pts))
    return str(p)


def missing_sheet(skin, gate, key, wa_png):
    """The sheet of a window Winamp shows and we don't: Winamp's capture next to nothing (all of it differs)."""
    if not wa_png or not Path(wa_png).exists():
        return {}
    a = pngimg.load(str(wa_png))
    return {'sheet': diff_sheet(skin, gate, key, (a[0], a[1], bytearray(a[0] * a[1] * 4)), a, 'Winamp')}


# --- harness checks (modern skins: golden, winamp, batch) --------------------------------------------------

def harness_checks(res, m, skins, batch=True, reuse=False):
    if not skins:
        return
    out = RUNS / 'harness'
    if reuse:  # the renders of the last run compared again (masks, accepted values or the comparison changed)
        harness_compare(res, m, skins, out, batch, reuse=True)
        return
    out.mkdir(parents=True, exist_ok=True)
    (out / 'results.tsv').unlink(missing_ok=True)  # this run's lines only
    render_and_compare(res, m, skins, out)
    if batch:
        batch_checks(res, m, skins)


RENDER_CHUNK = 20  # skins per modern_harness process: small chunks balance the skins' uneven render times


def split_results(skins, text):
    """modern_harness' results.tsv lines by skin: {skin: [fields]}."""
    lines = {s: [] for s in skins}
    for line in text.splitlines():
        f = line.split('\t')
        if len(f) >= 6 and f[0] in lines:
            f[1] = f[1].strip()  # a container id with spaces around (Core-X5's "Skin Consortium "): skins.txt keys are trimmed
            lines[f[0]].append(f)
    return lines


def render_and_compare(res, m, skins, out):
    """modern_harness --compare over the skins in parallel processes (COMPARE_JOBS), RENDER_CHUNK skins each, every
    one into a folder of its own (out/.chunks/<n>), and each chunk's skins compared (harness_skin, in worker
    processes) as soon as it's done, while the others render. Its skin folders are moved into out, each with its
    lines of results.tsv (for --reuse); results.tsv and report.txt joined in out in skin order."""
    global WORKER_M
    import multiprocessing
    import threading
    from concurrent.futures import ThreadPoolExecutor, as_completed
    WORKER_M = m
    # the workers forked first: no thread runs yet (a fork copies a running thread's locks)
    pool = multiprocessing.get_context('fork').Pool(min(len(skins), COMPARE_JOBS)) if COMPARE_JOBS > 1 and len(skins) > 1 else None
    try:
        tmp = out / '.chunks'
        shutil.rmtree(tmp, ignore_errors=True)
        chunks = [skins[i:i + RENDER_CHUNK] for i in range(0, len(skins), RENDER_CHUNK)]
        io = ThreadPoolExecutor(16)  # the workspace's mount: slow renames and writes, in parallel

        def move(src, dest):
            if src.is_dir():
                src.rename(dest)
        # only these skins' renders go (other skins' last results stay acceptable): deleted while the renders run
        old = out / '.old'
        shutil.rmtree(old, ignore_errors=True)
        old.mkdir()
        list(io.map(move, [out / s for s in skins], [old / s for s in skins]))
        cleanup = threading.Thread(target=shutil.rmtree, args=(old, True))
        cleanup.start()

        def run(n, chunk):
            d = tmp / str(n)
            d.mkdir(parents=True, exist_ok=True)
            return run_tool('modern_harness', ['--compare', winpath(SKIN_DIRS['modern']), winpath(CAPTURES), winpath(d)] + chunk,
                            timeout=60 + 30 * len(chunk))

        def place(s, d, rows):  # a skin's renders into out, with its results.tsv lines
            move(d / s, out / s)
            if (out / s).is_dir():
                (out / s / 'results.tsv').write_text(''.join('\t'.join(f) + '\n' for f in rows), encoding='utf-8')
        tsv, rep, done = {}, {}, {}
        with ThreadPoolExecutor(max(1, min(len(chunks), COMPARE_JOBS))) as ex:
            futures = {ex.submit(run, n, c): n for n, c in enumerate(chunks)}
            for fu in as_completed(futures):
                n, r = futures[fu], fu.result()
                if r is None or r.returncode != 0:
                    for other in futures:
                        other.cancel()
                    raise SetupError(f'modern_harness --compare failed: {"timeout" if r is None else r.stdout[-500:] + r.stderr[-500:]}')
                d = tmp / str(n)
                tsv[n], rep[n] = ((d / f).read_bytes() if (d / f).exists() else b'' for f in ('results.tsv', 'report.txt'))
                lines = split_results(chunks[n], tsv[n].decode('utf-8', 'replace'))
                list(io.map(lambda s: place(s, d, lines[s]), chunks[n]))
                for s in chunks[n]:
                    done[s] = pool.apply_async(harness_skin, (s, lines[s], str(out))) if pool else harness_skin(s, lines[s], str(out))
        cleanup.join()
        io.shutdown()
        (out / 'results.tsv').write_bytes(b''.join(tsv[n] for n in range(len(chunks))))
        (out / 'report.txt').write_bytes(b''.join(rep[n] for n in range(len(chunks))))
        shutil.rmtree(tmp, ignore_errors=True)
        for s in skins:
            res.items += done[s].get() if pool else done[s]
    finally:
        if pool:
            pool.close()
            pool.join()


def harness_compare(res, m, skins, out, batch, reuse=False):
    """The harness renders in out compared; their lines of results.tsv are kept with each skin's renders
    (<skin>/results.tsv), for --reuse."""
    def read(f):
        return f.read_text(encoding='utf-8', errors='replace').splitlines() if f.exists() else []
    lines = {s: [] for s in skins}
    for line in (l for s in skins for l in read(out / s / 'results.tsv')) if reuse else read(out / 'results.tsv'):
        f = line.split('\t')
        if len(f) >= 6 and f[0] in lines:
            f[1] = f[1].strip()  # as split_results
            lines[f[0]].append(f)
    if not reuse:
        def keep(s):
            if (out / s).is_dir():
                (out / s / 'results.tsv').write_text(''.join('\t'.join(f) + '\n' for f in lines[s]), encoding='utf-8')
        from concurrent.futures import ThreadPoolExecutor
        with ThreadPoolExecutor(16) as ex:  # the workspace's mount: slow writes, in parallel
            list(ex.map(keep, skins))
    per_skin(res, harness_skin, [(s, lines[s], str(out)) for s in skins])
    if batch:
        batch_checks(res, m, skins)


def broken_capture(skin):
    """Why the skin's Winamp capture is broken (winamp_capture's broken.txt: a script failure, an error dialog,
    Winamp exiting), or ''. Its states after that weren't captured: compared against nothing, so a FAIL of its own."""
    p = CAPTURES / skin / 'broken.txt'
    return p.read_text(encoding='utf-8', errors='replace').strip() if p.exists() else ''


def harness_skin(skin, rows, out):
    """The harness and Winamp gates of one skin, from its lines of modern_harness' results.tsv (a worker: per_skin)."""
    global _SKIN_CACHE
    _SKIN_CACHE = {}
    try:
        return _harness_skin(skin, rows, out)
    finally:
        _SKIN_CACHE = None


COMPARE_CACHE = RUNS / 'compare-cache'  # <skin>.txt: the Winamp comparisons that found nothing (compare_key), one a line


def compare_stamp():
    """What a comparison's result depends on besides its inputs: the comparing code (pngimg.py; a change to how
    _harness_skin compares with Winamp needs the version here raised by hand)."""
    import hashlib
    return hashlib.sha1((TESTS / 'pngimg.py').read_bytes() + b'skintest compare 1').hexdigest()[:16]


def compare_key(stamp, wa_png, ours_png, rects, opaque):
    """A Winamp comparison's inputs as one key: both PNGs' contents, the masks, the view (opaque_in_winamp)."""
    import hashlib
    h = hashlib.sha1(stamp.encode())
    for p in (wa_png, ours_png):
        h.update(hashlib.sha1(file_bytes(p) or b'').digest())
    h.update(repr((sorted(tuple(r) for r in rects), bool(opaque))).encode())
    return h.hexdigest()


def _harness_skin(skin, rows, out):
    m, res, out = WORKER_M, SkinItems(), Path(out)
    seen = {skin: set()}
    # Winamp comparisons that found no difference last time, by their inputs (compare_key): not decoded again
    stamp, cache_file = compare_stamp(), COMPARE_CACHE / (skin + '.txt')
    cached, clean = set((file_bytes(cache_file) or b'').decode('ascii', 'replace').split()), set()
    if os.environ.get('SKINTEST_PURE') or os.environ.get('SKINTEST_NO_CACHE'):
        cached = set()  # everything compared again (the cache is still written)
    clear_sheets(skin, ('golden', 'winamp'))
    if why := broken_capture(skin):
        res.add(skin, 'winamp', '-', 'fail', f'Winamp capture broken: {why}')
    for f in merge_rows(m, skin, rows, out):
        skin, key, wa, ours, frame_only, share = f[0], f[1], f[2], f[3], f[4] == '1', float(f[5])
        if key == '#error':
            res.add(skin, 'winamp', '-', 'fail', 'not compared (no capture, skin not found or load failed): see ' + str(out / 'report.txt'))
            continue
        # (a merged window's: merge_rows' picture, a path of this system)
        winamp_png = (Path(wa) if Path(wa).is_absolute() else CAPTURES / skin / ntpath.basename(wa)) if wa else None
        if winamp_png and re.match(r'^(\d\d|M\d+)_(Winamp )?Playlist Editor_', winamp_png.name, re.I):
            # playlists: their pixels in the foobar2000 gate only; the harness' window has Winamp's size, as foobar2000's
            # (the same engine sizes both: a layout's size, linkwidth, its minimum, caught here without foobar2000)
            ours_png = out / skin / 'ours' / ntpath.basename(ours) if ours else None
            if key.startswith('fb2k.harness.'):
                key = key[len('fb2k.harness.'):] + '-frame'
            if ours_png and ours_png.exists() and not key.startswith('#'):
                seen[skin].add(key)
                a, b = png_size(winamp_png), png_size(ours_png)
                if a != b:
                    res.add(skin, 'winamp', key, 'fail', f'playlist window {b[0]}x{b[1]}, Winamp {a[0]}x{a[1]}', winamp=str(winamp_png), image=str(ours_png))
            continue
        if key.startswith('#nomatch:'):
            key = key[len('#nomatch:'):]
            seen[skin].add(key)
            left = unmasked_area(winamp_png, m.masks(skin, 'winamp', key))
            score(res, skin, 'winamp', key, left, m.get(skin, 'winamp.' + key), detail='no matching window or layout in the skin',
                  winamp=str(winamp_png), **(missing_sheet(skin, 'winamp', key, winamp_png) if left else {}))
            continue
        if key.startswith('fb2k.harness.'):  # our stand-in frame for a Winamp window (library, playlist editor)
            key = key[len('fb2k.harness.'):] + '-frame'
        seen[skin].add(key)
        ours_png = out / skin / 'ours' / ntpath.basename(ours)
        # mask.golden.<window>: parts left out of the harness golden (a looping animation the engine's timing moves)
        golden_check(res, skin, 'golden', key, ours_png, GOLDENS / skin / ours_png.name, m.masks(skin, 'golden', key))
        if not wa:  # a layout Winamp has no capture of: regression (golden) only
            continue
        if m.kind(skin) == 'modern' and is_playlist(key):
            continue  # a modern skin's playlist (by its key, as the foobar2000 gate tells them): not compared with Winamp's
        rects = m.masks(skin, 'winamp', key) + animated_masks(skin).get(key, []) + winamp_only_masks(skin, key, winamp_png)
        extra, px = {}, 0
        ck = compare_key(stamp, winamp_png, ours_png, rects, opaque_in_winamp(skin, key))
        if ck in cached:  # the same inputs found nothing last time
            clean.add(ck)
        else:  # always from the PNGs: the harness' share is rounded (a pixel in a big window prints as 0)
            a, b = load_png(winamp_png), winamp_view(skin, key, load_png(ours_png))
            pts, counted = pngimg.diff_points(a, b, rects)
            # from the PNGs, always: ours is written as the capture tools read a window (modern_harness write_png:
            # a color theme's over-bright premultiplied edges as more alpha), the harness' own share isn't
            px = len(pts)
            if pts:
                extra['sheet'] = diff_sheet(skin, 'winamp', key, b, a, 'Winamp', rects, pts, counted)
            else:
                clean.add(ck)
        score(res, skin, 'winamp', key, px, m.get(skin, 'winamp.' + key), winamp=str(winamp_png), image=str(ours_png),
              compare=str(out / skin / ours_png.name), frame_only=frame_only, **extra)
    for key in m.keys(skin, 'winamp.'):
        if key not in seen[skin] and not any(i['skin'] == skin and i['key'] == '-' for i in res.items):
            res.add(skin, 'winamp', key, 'fail', 'window no longer compared (accepted value but no result)')
    gdir = GOLDENS / skin
    if gdir.exists():
        have = {Path(i['image']).name for i in res.items if i['skin'] == skin and i['gate'] == 'golden'}
        for g in gdir.glob('*.png'):
            if g.name not in have:
                res.add(skin, 'golden', g.stem, 'fail', 'golden image has no render any more')
    if clean != cached:
        COMPARE_CACHE.mkdir(parents=True, exist_ok=True)
        cache_file.write_text(''.join(k + '\n' for k in sorted(clean)), encoding='ascii')
    return res.items


def batch_block(report_text, skin_file):
    lines = report_text.splitlines()
    block = []
    for i, line in enumerate(lines):
        if line.startswith(skin_file + ':'):
            block.append(line)
            for x in lines[i + 1:]:
                if not x.startswith('  '):
                    break
                block.append(x.strip())
            break
    return block


BATCH_CHUNK = 40  # skins per modern_harness --batch process


def batch_reports(skins, out):
    """modern_harness --batch over the skins in parallel processes (COMPARE_JOBS), BATCH_CHUNK skins each: {skin: the
    report text, or the failed run (CompletedProcess), or None (timeout)}. A chunk that fails (crash, exit code,
    timeout) is run again a skin at a time, so the failure is the skin's own."""
    from concurrent.futures import ThreadPoolExecutor
    out.mkdir(parents=True, exist_ok=True)

    def run(name, chunk):
        rep = out / f'.{name}.txt'
        rep.unlink(missing_ok=True)
        r = run_tool('modern_harness', ['--batch', winpath(SKIN_DIRS['modern']), winpath(rep)] + chunk, timeout=120 + 5 * len(chunk))  # a chunk takes seconds: a hang doesn't hold the run long
        ok = r is not None and r.returncode == 0 and 'CRASH' not in r.stdout and rep.exists()
        text = rep.read_text(encoding='utf-8', errors='replace') if ok else None
        rep.unlink(missing_ok=True)
        return text if ok else r
    chunks = [skins[i:i + BATCH_CHUNK] for i in range(0, len(skins), BATCH_CHUNK)]
    reports = {}
    with ThreadPoolExecutor(max(1, min(len(chunks), COMPARE_JOBS))) as ex:
        done = list(ex.map(run, [f'chunk{n}' for n in range(len(chunks))], chunks))
        again = [s for c, r in zip(chunks, done) if not isinstance(r, str) for s in c]
        for c, r in zip(chunks, done):
            if isinstance(r, str):
                reports.update((s, r) for s in c)
        if len(chunks) == 1 and len(again) == 1:
            reports[again[0]] = done[0]
        else:
            reports.update(zip(again, ex.map(lambda s: run('skin.' + s, [s]), again)))
    return reports


def batch_checks(res, m, skins):
    out = RUNS / 'batch'
    out.mkdir(parents=True, exist_ok=True)
    reports = batch_reports(skins, out)
    from concurrent.futures import ThreadPoolExecutor
    with ThreadPoolExecutor(16) as ex:  # file reads and writes (the workspace's mount: slow each, in parallel)
        for items in ex.map(lambda s: batch_skin(m, s, reports[s], out), skins):
            res.items += items


def batch_skin(m, skin, r, out):
    """The batch gate of one skin from its report (batch_reports): Results items."""
    res = SkinItems()
    (out / (skin + '.txt')).unlink(missing_ok=True)  # a report of its own, as before batch_reports
    if r is None or isinstance(r, subprocess.CompletedProcess):
        (out / (skin + '.block.txt')).unlink(missing_ok=True)
        if r is None:
            res.add(skin, 'batch', '-', 'fail', 'timeout (120 s)')
        else:
            res.add(skin, 'batch', '-', 'fail', f'harness exit code {r.returncode}: ' + ' '.join(r.stdout.split()[-12:]))
        return res.items
    block = batch_block(r, m.get(skin, 'file'))
    (out / (skin + '.block.txt')).write_text('\n'.join(block) + '\n', encoding='utf-8')
    if not block or 'FAILED' in block[0]:
        res.add(skin, 'batch', '-', 'fail', block[0] if block else 'no report', block=str(out / (skin + '.block.txt')))
        return res.items
    base = BATCH_DIR / (skin + '.txt')
    if not base.exists():
        res.add(skin, 'batch', '-', 'new', f'no baseline; {block[0]}', block=str(out / (skin + '.block.txt')))
        return res.items
    old = base.read_text(encoding='utf-8').splitlines()
    added = [x for x in block[1:] if x not in old[1:]]
    gone = [x for x in old[1:] if x not in block[1:]]
    if added:
        res.add(skin, 'batch', '-', 'fail', f'{len(added)} new: ' + ' | '.join(added[:3]), block=str(out / (skin + '.block.txt')))
    elif gone:
        res.add(skin, 'batch', '-', 'info', f'{len(gone)} gone (accept to keep): ' + ' | '.join(gone[:3]), block=str(out / (skin + '.block.txt')))
    else:
        res.add(skin, 'batch', '-', 'pass', block=str(out / (skin + '.block.txt')))
    return res.items


# --- foobar2000 checks (both kinds: fb2k golden, fb2k vs Winamp) ----------------------------------------------

def container_ids(skin):
    """A modern skin's windows by title (as window_key makes it) -> the container id (the plan's "#container"
    lines): windows are keyed by container id everywhere, as the harness does. Titles two containers share stay.
    A container without a name (empty in the plan): Winamp's window has no title, keyed by its class."""
    pf = CAPTURES / skin / 'plan.txt'
    if not pf.exists():
        return {}
    ids = {}
    for ln in pf.read_text(encoding='utf-8', errors='replace').splitlines():
        f = plan_row(ln)
        if f[0] == '#container' and len(f) >= 4:
            ids.setdefault(window_key('', f[3], 0) or 'BaseWindow_RootWnd', []).append(f[2])
    # not a playlist container titled as Winamp's playlist that the harness passed over for its generic frame (built
    # empty, modern_harness empty_playlist_container: Jessica_Alba_Modern_Skin_ver_1's Pledit): keyed by that title,
    # as the frame. (One of another title, LCD_hm1_m's "Playlisteditor", is never matched by title: kept.)
    pl = window_key('', 'Playlist Editor', 0)
    fallback = pl in ids and 'fb2k.harness.pledit' in harness_keys(skin).values()
    return {t: v[0] for t, v in ids.items() if len(v) == 1 and not (fallback and t == pl and v[0].lower() in SKIN_PLAYLIST_IDS)}


def shared_titles(skin):
    """The window keys (by title) that several containers share (Kaskus_v_1's eq and spider1..4, all "Equalizer")."""
    pf = CAPTURES / skin / 'plan.txt'
    if not pf.exists():
        return set()
    n = {}
    for ln in pf.read_text(encoding='utf-8', errors='replace').splitlines():
        f = plan_row(ln)
        if f[0] == '#container' and len(f) >= 4:
            k = window_key('', f[3], 0) or 'BaseWindow_RootWnd'
            n[k] = n.get(k, 0) + 1
    return {k for k, c in n.items() if c > 1}


def harness_keys(skin):
    """The harness's pairing of a skin's Winamp captures with its containers (results.tsv: key, Winamp PNG): {PNG file
    name: key}. For windows whose title several containers share: modern_harness match_container picks by size and
    picture."""
    p = RUNS / 'harness' / skin / 'results.tsv'
    out = {}
    if p.exists():
        for ln in p.read_text(encoding='utf-8', errors='replace').splitlines():
            f = ln.split('\t')
            if len(f) >= 3 and f[2] and not f[1].startswith('#'):
                out[f[2].replace('\\', '/').rsplit('/', 1)[-1]] = f[1].strip()  # as split_results
    return out


WINDOW_RECT = re.compile(r'-?\d+,-?\d+ \d+x\d+')


def window_row(line):
    """A windows.txt / tracks.txt line split at its tabs, a title holding tabs joined back (a container name with
    %09 and its accelerator: wTunes' "Equalizer<TAB>Alt+G"), so the window's rect is always [3]."""
    f = line.split('\t')
    if len(f) > 4 and f[0].isdigit() and not WINDOW_RECT.fullmatch(f[3]):
        i = next((i for i in range(4, len(f)) if WINDOW_RECT.fullmatch(f[i])), None)
        if i is not None:
            f = f[:2] + ['\t'.join(f[2:i])] + f[i:]
    return f


def plan_row(line):
    """A plan.txt line split at its tabs; a "#container<TAB>skin<TAB>id<TAB>name<TAB>layout" line's name holding tabs
    (window_row) joined back, so its layout is always [4]."""
    f = line.split('\t')
    if f[0] == '#container' and len(f) > 5:
        f = f[:3] + ['\t'.join(f[3:-1]), f[-1]]
    # the container id trimmed, as the harness results' keys (split_results: Core-X5's "Skin Consortium ")
    i = 2 if f[0].startswith('#') else 1
    if len(f) > i:
        f[i] = f[i].strip()
    return f


def blank_playlist_row(f):
    """A windows.txt row (split) of Winamp's untitled window whose child windows' texts (the last column) name the
    playlist editor."""
    return len(f) > 7 and not f[2].strip() and any(PLAYLIST_TITLE.match(c.strip()) for c in f[7].split(' | '))


def blank_playlist(skin):
    """Whether the skin's untitled window is its playlist editor (in Winamp's capture: blank_playlist_row): the
    foobar2000 capture's untitled window, and Winamp's in tracks.txt (no child texts there), are keyed "pledit" too."""
    p = CAPTURES / skin / 'windows.txt'
    return p.exists() and any(blank_playlist_row(window_row(ln))
                              for ln in p.read_text(encoding='utf-8', errors='replace').splitlines())


def read_windows(folder, skin, log='windows.txt', prefix=''):
    """windows.txt of a capture -> [(key, class, title, png path or None, state)]. tracks.txt (prefix "T"): the
    windows with tracks loaded, keys "tracks:<window>". Keys: main, eq, pledit, else the container id."""
    p = folder / log
    if not p.exists():
        return []
    ids = container_ids(skin)
    shared = shared_titles(skin)
    paired = harness_keys(skin) if shared and Path(folder) == CAPTURES / skin else {}
    # a script's container instances (newDynamicContainer: Ebonite's sc.alphaframe frames) share an id; the harness
    # keys them "<id>_<w>x<h>": Winamp's untitled windows as it paired them, ours by title and size
    hk = {n: re.sub(r'[^A-Za-z0-9_-]', '_', k[len('tracks:'):] if k.startswith('tracks:') else k)
          for n, k in harness_keys(skin).items() if re.search(r'_\d+x\d+$', k)}
    out = []
    pngs = {f.name[len(prefix):len(prefix) + 2]: f for f in folder.glob(prefix + '[0-9][0-9]_*.png')}
    # Winamp's untitled playlist windows of the start state the harness paired with a container, by size: the tracks
    # state's (playlists the harness doesn't compare there, so unpaired) keyed the same (GC's "pl")
    idle_pl = {}
    hp = harness_keys(skin) if Path(folder) == CAPTURES / skin else {}
    if prefix and hp and (folder / 'windows.txt').exists():
        for ln in (folder / 'windows.txt').read_text(encoding='utf-8', errors='replace').splitlines():
            g = window_row(ln)
            if len(g) > 3 and g[0].isdigit() and blank_playlist_row(g) and (m := re.search(r' (\d+x\d+)$', g[3])):
                for png in folder.glob(g[0] + '_*.png'):
                    if png.name in hp:
                        idle_pl.setdefault(m.group(1), []).append(hp[png.name])
    # several windows of one key in Winamp's capture of this state (Date_a_Live's two notifiers: the one shown at start
    # and the one notifier.maki makes on the track events): each by its size, as the harness keyed Winamp's
    dup_sized = dup_window_keys(skin, log, prefix)
    # ours of a size Winamp had unseen when it showed another of that title (Jessica_Alba_Modern_Skin_ver_1's Pledit,
    # built empty, beside the frame holding Winamp's playlist): not compared, as Winamp's
    unseen = unseen_twins(skin, log) if Path(folder) != CAPTURES / skin else set()
    for line in p.read_text(encoding='utf-8', errors='replace').splitlines():
        f = window_row(line)
        if len(f) < 6 or not f[0].isdigit():
            continue
        idx, cls, title, rect, ex, state = f[:6]
        if state.startswith('skipped'):  # Media Library, Video, AVS: not tested (capture_util.h untested_window)
            continue
        if cls.startswith('Internet Explorer_'):  # a skin's web page's "Script Error" dialog (now and then): not the skin's
            continue
        ex = int(ex[3:], 16) if ex.startswith('ex=') else 0
        key = window_key(cls, title, ex)
        if title.strip() and (sz := re.search(r' (\d+x\d+)$', rect)) and (key, sz.group(1)) in unseen:
            continue
        # (not one the harness paired with a container when several unnamed ones share the empty title: Steamed up 1.0's
        # pl-undl, holding the list, and pl-ovl, the frame over it, compared as those containers)
        if not title.strip() and (blank_playlist_row(f) or blank_playlist(skin)) and not (
                key in shared and pngs.get(idx) and pngs[idx].name in paired):
            key = 'pledit'  # an untitled playlist (DDtank_Glass's container named ""), told by Winamp's child windows
            if (m := re.search(r' (\d+x\d+)$', rect)) and len(idle_pl.get(m.group(1), [])) == 1:
                key = idle_pl[m.group(1)][0]
            elif not prefix and pngs.get(idx) and (hk_pl := hp.get(pngs[idx].name)) and not hk_pl.startswith('tracks:') and hk_pl.lower() != 'pledit':
                key = hk_pl  # the start state's too, as the harness paired it (Clock V2.76's "pl", as the tracks state's)
        # Winamp's untitled window as the harness paired it (by size and picture), before the by-title mapping, which
        # would make it the skin's one unnamed container (Customize.RU_Skin: its script frames cont.clear.avs and
        # cont.clear.pl taken for dlibrary, which winamp_capture doesn't open)
        harness_paired = Path(folder) == CAPTURES / skin and key == 'BaseWindow_RootWnd' and pngs.get(idx) and pngs[idx].name in hk
        if harness_paired:
            key = hk[pngs[idx].name]
        elif key not in ('main', 'eq', 'pledit'):
            key = ids.get(key, key)
        if key in shared and pngs.get(idx) and pngs[idx].name in paired:  # Winamp's: as the harness paired it
            key = paired[pngs[idx].name]
            key = key[len('tracks:'):] if key.startswith('tracks:') else key
        if Path(folder) == CAPTURES / skin:
            if key == 'BaseWindow_RootWnd' and pngs.get(idx) and pngs[idx].name in hk:
                key = hk[pngs[idx].name]
        elif (m := re.search(r' (\d+x\d+)$', rect)) and f'{key}_{m.group(1)}' in hk.values():
            key = f'{key}_{m.group(1)}'
        elif m and not title.strip() and cls == 'foo_winamp_skins_modern_layout' and len(
                sized := {v for v in hk.values() if v.endswith('_' + m.group(1)) and not v.startswith('tracks:')}) == 1:
            key = sized.pop()  # an untitled script-made window (Braun_CC_50's frame shadows): the harness's key of its size
        if title.strip() and (sz := re.search(r' (\d+x\d+)$', rect)) and (window_key(cls, title, ex), sz.group(1)) in dup_sized:
            key = dup_sized[(window_key(cls, title, ex), sz.group(1))]
        out.append(('tracks:' * bool(prefix) + key, cls, title, pngs.get(idx), state.split()[0]))
    return out


def unseen_twins(skin, log):
    """Winamp's titled windows of a state skipped as unseen while another of that key was captured: {(key, "<w>x<h>")}
    of the unseen ones whose size none of the captured ones has."""
    p = CAPTURES / skin / log
    if not p.exists():
        return set()
    seen, hidden = {}, set()
    for ln in p.read_text(encoding='utf-8', errors='replace').splitlines():
        f = window_row(ln)
        if len(f) >= 6 and f[0].isdigit() and f[2].strip() and (m := re.search(r' (\d+x\d+)$', f[3])):
            k = window_key(f[1], f[2], int(f[4][3:], 16) if f[4].startswith('ex=') else 0)
            if f[5].startswith('skipped (unseen)'):
                hidden.add((k, m.group(1)))
            elif not f[5].startswith('skipped'):
                seen.setdefault(k, set()).add(m.group(1))
    return {(k, s) for k, s in hidden if k in seen and s not in seen[k]}


def dup_window_keys(skin, log, prefix):
    """Winamp's titled windows of a state that share a key (by title): {(key, "<w>x<h>"): the harness's key of the one
    of that size}, from its pairing (results.tsv); empty when no key repeats or the harness hasn't paired them.
    (Untitled ones are paired by read_windows' own rules: script frames by the harness's "<id>_<w>x<h>" keys.)"""
    p = CAPTURES / skin / log
    if not p.exists():
        return {}
    rows = []
    for ln in p.read_text(encoding='utf-8', errors='replace').splitlines():
        f = window_row(ln)
        if len(f) >= 6 and f[0].isdigit() and f[2].strip() and (m := re.search(r' (\d+x\d+)$', f[3])):
            ex = int(f[4][3:], 16) if f[4].startswith('ex=') else 0
            rows.append((f[0], window_key(f[1], f[2], ex), m.group(1)))
    count = {}
    for _, k, _ in rows:
        count[k] = count.get(k, 0) + 1
    hk = harness_keys(skin)
    out = {}
    for idx, k, size in rows:
        if count[k] < 2:
            continue
        for png in (CAPTURES / skin).glob(prefix + idx + '_*.png'):
            if v := hk.get(png.name):
                v = v[len('tracks:'):] if v.startswith('tracks:') else v
                # paired with our stand-in frame (Jessica_Alba_Modern_Skin_ver_1's playlist beside its empty Pledit):
                # its title, as a skin's without a window of its own (Circlo_T_roniC's Playlist_Editor)
                out[(k, size)] = k if v.startswith('fb2k.harness.') else v
    # two of one size: not told apart
    sizes = {}
    for (k, size) in out:
        sizes[(k, size)] = sum(1 for _, kk, s in rows if kk == k and s == size)
    return {ks: v for ks, v in out.items() if sizes[ks] == 1}


def all_windows(folder, skin):
    """A capture's windows, mode/about captures and tracks-state windows: [(key, class, title, png, state)]."""
    out = read_windows(folder, skin) + read_windows(folder, skin, 'tracks.txt', 'T')
    return out + [(k, '', k, png, 'saved') for k, png in read_extra(folder).items()]


def merge_groups(m, skin):
    """skins.txt "merge = <a>+<b> ...": windows compared as one picture, each at its place on the screen (GC's
    playlist, a window of its own over the main window's hole: main+pl; Steamed up 1.0's playlist, its list and the
    frame over it: pl-undl+pl-ovl), keyed "<a>+<b>" (and "tracks:<a>+<b>"). The windows' own masks don't carry over."""
    return [g.split('+') for g in (m.get(skin, 'merge') or '').split() if '+' in g]


def window_places(folder):
    """A capture's window screenshots (windows.txt, tracks.txt) -> {png name: (x, y, z)}: their place on the screen
    and line (the capture tools list them as EnumWindows does: the top one first)."""
    out = {}
    for log, prefix in (('windows.txt', ''), ('tracks.txt', 'T')):
        p = folder / log
        if not p.exists():
            continue
        for z, ln in enumerate(p.read_text(encoding='utf-8', errors='replace').splitlines()):
            f = window_row(ln)
            mm = re.match(r'(-?\d+),(-?\d+) ', f[3]) if len(f) > 3 and f[0].isdigit() else None
            if mm:
                for png in folder.glob(f'{prefix}{f[0]}_*.png'):
                    out[png.name] = (int(mm.group(1)), int(mm.group(2)), z)
    return out


def merge_pictures(parts, dest, origin=None):
    """parts [(png, x, y, z)] drawn into one picture (the lowest z on top), its top left at origin (else the parts'),
    saved as dest; the parts' playlist parts files (fb2k_capture's .playlist.txt) moved along."""
    x0, y0 = origin or (min(p[1] for p in parts), min(p[2] for p in parts))
    imgs = [(pngimg.load(p), x - x0, y - y0, z, p) for p, x, y, z in parts]
    w = max(i[0] + x for i, x, y, z, p in imgs)
    h = max(i[1] + y for i, x, y, z, p in imgs)
    img = pngimg.compose(w, h, [(i, x, y) for i, x, y, z, p in sorted(imgs, key=lambda t: -t[3])])
    dest.parent.mkdir(parents=True, exist_ok=True)
    pngimg.save_rgba(dest, img)
    lines = []
    for i, x, y, z, p in imgs:
        f = Path(str(p)[:-len('.png')] + '.playlist.txt')
        for ln in f.read_text(encoding='utf-8', errors='replace').splitlines() if f.exists() else []:
            try:
                part, rect = ln.split()
                rx, ry, rw, rh = (int(v) for v in rect.split(','))
            except ValueError:
                continue
            lines.append(f'{part} {rx + x},{ry + y},{rw},{rh}')
    pl = Path(str(dest)[:-len('.png')] + '.playlist.txt')
    if lines:
        pl.write_text('\n'.join(lines) + '\n', encoding='utf-8')
    else:
        pl.unlink(missing_ok=True)
    return dest


def merge_windows(m, skin, wins, folder, dest_dir):
    """A capture's windows (all_windows) with each merge group (merge_groups) as one window, its picture in dest_dir."""
    groups = merge_groups(m, skin)
    if not groups:
        return wins
    places, out = window_places(Path(folder)), list(wins)
    for g in groups:
        for pre in ('', 'tracks:'):
            keys = [pre + k for k in g]
            mem = [w for w in out if w[0] in keys and w[3] and Path(w[3]).name in places]
            if not mem:
                continue
            key = pre + '+'.join(g)
            dest = merge_pictures([(Path(w[3]), *places[Path(w[3]).name]) for w in mem], Path(dest_dir) / (fname(key) + '.png'))
            at = out.index(mem[0])
            out = [w for w in out if w not in mem]
            out.insert(at, (key, mem[0][1], mem[0][2], dest, 'saved'))
    return out


def merge_rows(m, skin, rows, out):
    """modern_harness' results.tsv rows of a skin with each merge group (merge_groups) as one row: Winamp's windows
    merged at their places, ours at the same places (the harness has none), into out/<skin>/ours."""
    groups = merge_groups(m, skin)
    if not groups:
        return rows
    places = window_places(CAPTURES / skin)
    for g in groups:
        for pre in ('', 'tracks:'):
            keys = {pre + k for k in g} | {'#nomatch:' + pre + k for k in g}
            mem = [f for f in rows if f[1] in keys and f[2] and ntpath.basename(f[2]) in places]
            if not mem:
                continue
            key = pre + '+'.join(g)
            wa = [(CAPTURES / skin / ntpath.basename(f[2]), *places[ntpath.basename(f[2])]) for f in mem]
            origin = (min(p[1] for p in wa), min(p[2] for p in wa))
            wa_png = merge_pictures(wa, RUNS / 'merged' / 'winamp' / skin / (fname(key) + '.png'), origin)
            ours = [(Path(out) / skin / 'ours' / ntpath.basename(f[3]), *places[ntpath.basename(f[2])]) for f in mem if f[3]]
            ours_png = merge_pictures(ours, Path(out) / skin / 'ours' / (re.sub(r'[^A-Za-z0-9_+-]', '_', key) + '.png'), origin) if ours else None
            at = rows.index(mem[0])
            rows = [f for f in rows if f not in mem]
            rows.insert(at, [skin, key if ours_png else '#nomatch:' + key, str(wa_png), str(ours_png or ''),
                             '1' if any(f[4] == '1' for f in mem) else '0', '0'])
    return rows


def read_extra(folder):
    """Mode captures (modes.txt: "<id>:<layout>") and the about page ("prefs-about", as the harness names it: not
    to clash with a container "About" in a file name) of a capture -> {key: png}."""
    out = {}
    p = folder / 'modes.txt'
    if p.exists():
        for line in p.read_text(encoding='utf-8', errors='replace').splitlines():
            f = line.split('\t')
            if len(f) >= 3 and (folder / f[2]).exists():
                out[f'{f[0]}:{f[1]}'] = folder / f[2]
    for a in folder.glob('about_*.png'):
        out['prefs-about'] = a
    return out


def fb2k_crash(folder):
    """foobar2000 crashed while the skin was captured (fb2k_capture crash.txt: "<state><TAB><call path>", its crash
    reports in crash/ beside it): the fail message, else None."""
    p = Path(folder) / 'crash.txt'
    if not p.exists():
        return None
    f = (p.read_text(encoding='utf-8', errors='replace').splitlines() or [''])[0].split('\t')
    call = f[1] if len(f) > 1 and f[1] else 'unknown'
    return f'foobar2000 crashed in {f[0]} (call path {call}): capture stopped; reports in {Path(folder) / "crash"}'


def read_dialogs(folder):
    """The mode entries whose clicks opened a dialog instead (winamp_capture / fb2k_capture dialogs.txt: "id<TAB>layout
    <TAB>the dialog's title"), not captured: {"<id>:<layout>": title}."""
    p = folder / 'dialogs.txt'
    out = {}
    if p.exists():
        for line in p.read_text(encoding='utf-8', errors='replace').splitlines():
            f = line.split('\t')
            if len(f) >= 2:
                out[f'{f[0]}:{f[1]}'] = f[2] if len(f) > 2 else ''
    return out


def fname(key):
    """A window key as a file name (':' isn't allowed on Windows)."""
    return re.sub(r'[\\/:*?"<>|]', '~', key)


def window_key(cls, title, ex):
    if cls in ('Winamp v1.x', 'WinampPortable', 'foo_winamp_skins_main'):
        return 'main'
    if cls == 'Winamp EQ' or (cls == 'foo_winamp_skins_child' and title == 'Winamp Equalizer'):
        return 'eq'
    if cls == 'Winamp PE' or (cls == 'foo_winamp_skins_child' and title == 'Winamp Playlist Editor'):
        return 'pledit'
    if cls == 'BaseWindow_RootWnd' and (re.match(r'Winamp \d', title) or re.search(r' - Winamp( \[\w+\])?$', title)):
        return 'main'  # titled with Winamp's version, or "<song> - Winamp [Paused]"
    # the main window: not a tool window (WS_EX_TOOLWINDOW 0x80; before the app window took the taskbar button, the
    # main window had it: WS_EX_APPWINDOW 0x40000)
    if cls == 'foo_winamp_skins_modern_layout' and (ex & 0x40000 or not ex & 0x80):
        return 'main'
    return re.sub(r'[^A-Za-z0-9_-]', '_', title) or cls


# Playlist editors: foobar2000's playlist differs from Winamp's by design, and the harness can't draw it. They are
# checked only against their own accepted foobar2000 capture (fb2k golden), never against Winamp or in the harness.
PLAYLIST_TITLE = re.compile(r'^(Winamp )?Playlist Editor$', re.I)


# Winamp's own windows (not declared by the skin): foobar2000 opens its own elements for them on request only
# (Winamp_Preferences: Winamp's Preferences dialog, opened by a container embedding its preferences component, T_624)
WINAMP_OWN = {'Media_Library', 'Winamp_Library', 'Video', 'Winamp_Video', 'AVS', 'Visualization', 'Winamp_Preferences'}


def is_playlist(key, title=''):
    key = key[len('tracks:'):] if key.startswith('tracks:') else key
    return key.lower() == 'pledit' or bool(PLAYLIST_TITLE.match(title)) or bool(PLAYLIST_TITLE.match(key.replace('_', ' ')))


def panel_keys(key):
    """A window key and, for a panel state ("<id>:<layout>@<name>": a panel the clicks show in a window that keeps its
    layout, modern_harness --modes), the keys whose masks it takes too: "<id>:<layout>", then "<id>" (the window as
    it starts)."""
    if '@' not in key:
        return [key]
    base = key.split('@', 1)[0]
    return [key, base, base.split(':', 1)[0] if ':' in base and not base.startswith('tracks:') else base]


class KeyMasks(dict):
    """{window key: [rects]} looked up ignoring case: the harness keys windows by container id as declared ("Main"),
    the capture tools' main window is "main". inherit: a panel state's key takes its window's masks (panel_keys) when it
    has none of its own; the plan's masks don't (modern_harness --modes writes a panel state's own: what it shows),
    but for "#opaque" (the layout's)."""
    def __init__(self, inherit=True):
        super().__init__()
        self.inherit = inherit

    def get(self, key, default=None):
        for k in panel_keys(key) if self.inherit else [key]:
            if k.lower() in self:
                return super().get(k.lower())
        return default

    def add(self, key, rect):
        self.setdefault(key.lower(), []).append(rect)


_SKIN_CACHE = None  # while one skin is compared (harness_skin): its masks and side files, read once


def skin_cached(fn):
    """fn's result kept while _SKIN_CACHE is on (harness_skin), keyed by its arguments: the plan and the capture
    logs don't change while a skin is compared, and other commands (remask, add, accept) rewrite them."""
    import functools

    @functools.wraps(fn)
    def wrapper(*args, **kw):
        if _SKIN_CACHE is None:
            return fn(*args, **kw)
        key = (fn.__name__,) + args + tuple(sorted(kw.items()))
        if key not in _SKIN_CACHE:
            _SKIN_CACHE[key] = fn(*args, **kw)
        return _SKIN_CACHE[key]
    return wrapper


def file_bytes(path):
    """A file's bytes, or None if it doesn't exist (kept while a skin is compared: a window's PNGs are read once)."""
    return _file_bytes(str(path))


@skin_cached
def _file_bytes(path):
    try:
        with open(path, 'rb') as f:
            return f.read()
    except FileNotFoundError:
        return None


def load_png(path):
    data = file_bytes(path)
    if data is None:
        raise FileNotFoundError(path)
    return pngimg.load(path, data)


@skin_cached
def offscreen_rects(folder):
    """A capture folder's offscreen.txt (capture_util.h log_offscreen): {png name: [rects]}."""
    out = {}
    off = Path(folder) / 'offscreen.txt'
    if off.exists():
        for ln in off.read_text(encoding='utf-8', errors='replace').splitlines():
            f = ln.split('\t')
            if len(f) == 2:
                out.setdefault(f[0], []).extend(tuple(int(v) for v in r.split(',')) for r in f[1].split())
    return out


@skin_cached
def animated_masks(skin, kind='#animated'):
    """Looping animations of the skin (the "#animated" lines of its plan; kinds "#browser"/"#bucket": its embedded web pages
    and component buckets, masked in comparisons with Winamp only) as {window key: [rects]}: masked in
    comparisons with Winamp and in foobar2000 ones, where real time catches them at any frame. Keys: the container
    id ("main" for the main window; "tracks:<id>" too) and "<id>:<layout>" for mode captures."""
    plan = file_bytes(CAPTURES / skin / 'plan.txt')
    if plan is None:
        return KeyMasks(kind == '#opaque')
    anim, switched, starts = [], set(), {}
    for ln in plan.decode('utf-8', 'replace').splitlines():
        f = plan_row(ln)
        if not ln.startswith('#') and len(f) >= 4:  # a mode entry: the layout its clicks switch to (not the start's)
            switched.add((f[1], f[3]))
        if f[0] == '#container' and len(f) >= 5 and f[4]:  # the layout the window starts in
            starts[f[2]] = f[4]
        # the song texts' tickers ("#ticker" lines) aren't masked: they don't scroll in tests (gen_skintest turns
        # Winamp's off, foobar2000 and the harness have /winamp_skin_tickers:off)
        if f[0] == kind and len(f) >= 5:
            # "#browser"/"#bucket" lines add the layout's size: the rect is sized for it (see winamp_only_masks)
            anim.append((f[2], f[3], tuple(int(v) for v in f[4].split(',')) + (tuple(int(v) for v in f[5].split(',')) if len(f) > 5 else ())))
    # a start captured on the virtual clock (winamp_capture --clock: "#virtual_time" in its windows.txt; foobar2000's
    # likewise): every animation at the frame of that moment in both programs, so the start windows aren't masked;
    # the tracks state likewise when its capture was ("#virtual_time" in tracks.txt); the modes (and panel states) too
    # when the start was: each from a fresh start held at its settle time, its clicks on the clock
    def on_clock(log):
        return kind == '#animated' and b'#virtual_time\t' in (file_bytes(CAPTURES / skin / log) or b'')
    held, held_tracks = on_clock('windows.txt'), on_clock('tracks.txt')
    out = KeyMasks(kind == '#opaque')
    for cid, layout, rect in anim:
        # a layout the clicks switch to is only in its mode capture: its rects don't belong on the window as it starts
        # (Battlefield_Vietnam's shade ticker, when tickers were masked, fell in the transparent top of its normal layout)
        if (layout == starts[cid]) if cid in starts else (cid, layout) not in switched:
            if not held:
                out.add(cid, rect)
            if not held_tracks:
                out.add('tracks:' + cid, rect)
        if not held:  # the modes too: winamp_capture and fb2k_capture capture each from a start held on the clock
            out.add(f'{cid}:{layout}', rect)
        # a windowshade captured in the tracks state ("tracks:<id>:<layout>", modes.txt "tracks:<id>"): its layout's
        # (Official_Zwan_Skin's shade Thinger, seen through its doors' soft edges, was compared)
        if not held_tracks and '@' not in layout:
            out.add(f'tracks:{cid}:{layout}', rect)
    return out


def winamp_only_masks(skin, key, png):
    """The skin's embedded web pages (browser objects: Winamp shows the page in Internet Explorer, we its address),
    component buckets (the Thinger: Winamp's plug-ins, ours foobar2000's windows) and stand-ins ("#standin": our
    parts' art where Winamp draws its own, buttons toggling Winamp's library / visualizations) in a window, masked in
    comparisons with Winamp. They stretch with their window: the plan's rect is for the layout's size, so it grows
    by what the captured window (png) has more."""
    out = []
    if not png or file_bytes(png) is None:
        return out
    # the window's size (its name's "_WxH"): the png is cut where the window was off the screen (Nitrous_Audio_CTI's
    # bottom 140 px), its stand-ins still as tall as the window
    m = re.search(r'_(\d+)x(\d+)\.png$', str(png))
    w, h = (int(m[1]), int(m[2])) if m else png_size(png)
    # the window's part off the screen in Winamp's capture (capture_util.h log_offscreen: offscreen.txt beside it)
    out += offscreen_rects(str(Path(png).parent)).get(Path(png).name, [])
    for r in sum((animated_masks(skin, k).get(key, []) for k in ('#browser', '#bucket', '#standin')), []):
        x, y, rw, rh = r[:4]
        lw, lh = r[4:6] if len(r) >= 6 else (w, h)
        out.append((x, y, max(0, rw + w - lw), max(0, rh + h - lh)))
    return out


def opaque_in_winamp(skin, key):
    """Whether Winamp draws this window opaque although the layout asks for desktop alpha (the plan's "#opaque" lines,
    modern_harness --modes): a real child window in it, such as a web page, turns Wasabi's desktop alpha off
    (Group::isDesktopAlphaSafe). We keep the window's alpha (by decision), so our capture is compared over black."""
    return bool(animated_masks(skin, '#opaque').get(key))


def winamp_view(skin, key, img):
    """Our image (as pngimg.load returns) as compared with Winamp's capture of window key."""
    return pngimg.on_black(img) if opaque_in_winamp(skin, key) else img


def playlist_masks(png, idle=(), wa=()):
    """Modern playlists, masked by default in comparisons with Winamp: the command bar (Winamp's buttons and panel are
    its own art), the scrollbar (widened 6 px left, 1 px right), the list's 2 px left edge and where our stand-in for
    Winamp's frame texture shows ("texture", a skin without wasabi.frame.basetexture). From the "<png stem>.playlist.txt" fb2k_capture writes
    beside the capture ("<part> x,y,w,h" lines, part bar / scrollbar / list). In the tracks state the track lines too: the
    list from its top to the last row where either program's capture (png, wa) differs from its idle one (idle,
    pairs (ours, Winamp's))."""
    f = Path(str(png)[:-len('.png')] + '.playlist.txt')
    if not f.exists():
        return []
    out = []
    for ln in f.read_text(encoding='utf-8', errors='replace').splitlines():
        try:
            part, rect = ln.split()
            x, y, w, h = (int(v) for v in rect.split(','))
        except ValueError:
            continue
        if part == 'bar':
            out.append((x, y, w, h))
        elif part == 'scrollbar':  # with 6 px left of it and 1 px right: the skin's frame around Winamp's scrollbar
            out.append((x - 6, y, w + 7, h))
        elif part == 'texture':  # our stand-in for Winamp's own frame texture (a skin without one), not Winamp's art
            out.append((x, y, w, h))
        elif part == 'list':
            out.append((x, y, 2, h))
            if idle:
                last = max(track_lines_end(t, i, (x, y, w, h)) for t, i in zip((png, wa), idle) if t and i and Path(i).exists())
                if last > y:
                    out.append((x, y, w, last - y))
    return out


def track_lines_end(png, idle, rect):
    """The row below the last one in rect where png differs from idle (rect's top if none)."""
    (w, h, a), (w2, h2, b) = pngimg.load(png), pngimg.load(idle)
    if (w, h) != (w2, h2):
        return rect[1]
    bpp, x0, y0, rw, rh = len(a) // (w * h), *rect
    for y in range(min(y0 + rh, h) - 1, y0 - 1, -1):
        i, j = (y * w + x0) * bpp, (y * w + min(x0 + rw, w)) * bpp
        if a[i:j] != b[i:j]:
            return y + 1
    return y0


def png_size(path):
    if _SKIN_CACHE is not None:  # read whole (and kept): it's compared next
        head = file_bytes(path)
        if head is None:
            raise FileNotFoundError(path)
    else:
        with open(path, 'rb') as f:
            head = f.read(24)
    return int.from_bytes(head[16:20], 'big'), int.from_bytes(head[20:24], 'big')


# Classic skins, idle: Winamp's title area shows its own name and version ("Winamp 5.9.2 Build 10042"), ours
# nothing. (Paused, the time display blinks: the capture tools catch it shown, capture_util.h wait_time_shown.)
# Windowshaded, Winamp's main window stays 39 px tall (Windows' minimum height; ours is 14): rows 14-38 are cut away
# by its shade region, unless the skin's region.txt [WindowShade] is taller (Ace_Attorney_-_Justice_For_All, CC-801):
# then Winamp shows the unshaded window's old picture there, a Winamp bug not copied.
# With tracks, the playlist editor captured active: ours draws a dotted focus frame around the focused row
# (12,37-254,51), Winamp doesn't (by decision); a 1 px frame over it.
CLASSIC_MASKS = {'main': [(111, 23, 155, 14)], 'main:shade': [(0, 14, 275, 25)],
                 'tracks:pledit': [(12, 37, 243, 1), (12, 51, 243, 1), (12, 37, 1, 15), (254, 37, 1, 15)]}

# Classic skins: where the tracks state is paused ("#tracks_pos", else 0:05). Winamp places the seek thumb from whole
# seconds (position * 256 / length, the 22.1 s third track as 22), ours from the exact ones: at 3.08 s both give the
# same pixel (Winamp 3 s; ours anywhere from 2.935 to 3.108 s).
CLASSIC_TRACKS_POS_MS = 3080


def fb2k_masks(m, skin, key, golden=False):
    """Everything left out of a foobar2000 comparison: masks from skins.txt, the skin's looping animations, and
    for classic skins Winamp's title in the idle main window. golden: of the comparison with our accepted capture,
    where mask.fb2k.<window> (differences from Winamp) doesn't apply, only mask.fb2k-golden.<window> (what changes
    from run to run: stabilize); a change under a Winamp mask still shows there."""
    rects = m.masks(skin, 'fb2k-golden' if golden else 'fb2k', key) + animated_masks(skin).get(key, [])
    if m.kind(skin) == 'classic':
        rects += CLASSIC_MASKS.get(key, [])
    return rects


def set_ui(db, kind):
    """A profile's user interface: ours, starting with the kind's engine."""
    db.execute('INSERT OR REPLACE INTO configBlobs(name, value) VALUES(?, ?)', (FB2K_UI_VAR, uuid.UUID(UI_GUID).bytes_le))
    db.execute('INSERT OR REPLACE INTO configInts(name, value) VALUES(?, ?)', (ENGINE_VAR, int(kind == 'modern')))


def fb2k_paths(arch):
    base = DATA / f'fb2k-{arch}'
    return base / 'install', {k: base / f'template-{k}' for k in KINDS}


def newest_dll(arch):
    """The newest build of the component (WSL or VS, as redeploy.bat picks), rebuilt in WSL when the sources are newer.
    SKINTEST_COMPONENT=<.fb2k-component> tests that package's DLLs instead (a release candidate): x86 at its root, x64 in x64/."""
    pkg = os.environ.get('SKINTEST_COMPONENT')
    if pkg:
        import zipfile
        name = ('x64/' if arch == 'x64' else '') + 'foo_winamp_skins.dll'
        out = RUNS / f'component-{arch}'
        shutil.rmtree(out, ignore_errors=True)
        out.mkdir(parents=True)
        try:
            with zipfile.ZipFile(pkg) as z:
                (out / 'foo_winamp_skins.dll').write_bytes(z.read(name))
                (out / PARTS_ZIP).write_bytes(z.read(PARTS_ZIP))
        except (OSError, KeyError, zipfile.BadZipFile) as e:
            raise SetupError(f'SKINTEST_COMPONENT {pkg}: no {name} ({e})')
        return out / 'foo_winamp_skins.dll'
    _, _, plat = ARCHS[arch]
    wsl = REPO / 'unix' / f'build-{arch}' / 'foo_winamp_skins.dll'
    cands = [wsl, REPO / 'out' / plat / 'Debug' / 'foo_winamp_skins.dll', REPO / 'out' / plat / 'Release' / 'foo_winamp_skins.dll']
    cands = [c for c in cands if c.exists()]
    src = newest_source([REPO / 'src'])
    if not cands or max(c.stat().st_mtime for c in cands) < src:
        if IS_WIN:
            raise SetupError(f'no foo_winamp_skins.dll for {arch} newer than src/: build it (VS, or WSL unix/build-{arch})')
        build('foo_winamp_skins', REPO / 'unix' / f'build-{arch}')
        cands = [wsl]
    return max(cands, key=lambda c: c.stat().st_mtime)


def store_blob(d):
    """cfg_modern_store's format (src/modern/ui/modern_ui.cpp, Store): key, value, ... as u32 length + UTF-8."""
    b = bytearray()
    for k, v in d.items():
        for x in (k.encode('utf-8'), v.encode('utf-8')):
            b += struct.pack('<I', len(x)) + x
    return bytes(b)


# the modern UI's playlist container ids (src/modern/ui/modern_ui.cpp, find_toggle_target / fallback_playlist_id)
SKIN_PLAYLIST_IDS = ('pledit', 'pl', 'playlist', 'playlisteditor')
FALLBACK_PLAYLIST = 'fb2k.playlist'


def own_playlists(skin):
    """How many playlist windows of its own a modern skin has: "#container"s of its plan by their id, or by their
    window's title (another id for the playlist component: Barracuda_Winamp's "normal"). Without one Winamp shows its
    Playlist Editor in its own frame, and ours is foobar2000's playlist in the generic frame (FALLBACK_PLAYLIST)."""
    pf = CAPTURES / skin / 'plan.txt'
    if not pf.exists():
        return 0
    n = 0
    for ln in pf.read_text(encoding='utf-8', errors='replace').splitlines():
        f = plan_row(ln)
        if f[0] == '#container' and len(f) >= 4 and (f[2].lower() in SKIN_PLAYLIST_IDS or PLAYLIST_TITLE.match(f[3])):
            n += 1
    return n


def open_all_template(template, dest, m, skins, sa_mode='1'):
    """A copy of a modern profile template where every declared window of the skins (the "#container" lines of
    their Winamp capture's plan) is saved as open: the modern UI opens them all at start, as winamp_capture makes
    Winamp do. Test what the skin has, not what happens to open by default."""
    shutil.rmtree(dest, ignore_errors=True)
    shutil.copytree(template, dest)
    # the visualizer, as winamp_capture sets Wasabi's "Spectrum analyzer mode" (modern_ui.cpp cfg_sa_mode): the
    # spectrum without tracks ('1'), off with them ('0'; skins with the plan's "#vis_off" clicks start from the
    # start's template instead and are clicked off: fb2k_capture)
    store = {'sa_mode': sa_mode}
    for s in skins:
        pf = CAPTURES / s / 'plan.txt'
        stem = Path(m.get(s, 'file')).stem
        if pf.exists():
            # an unnamed one only when Winamp showed it (the harness paired a window of its capture with it):
            # winamp_capture can't key it, so Winamp has it as the skin makes it - shown by a script (Steamed_up's
            # pl-undl and pl-ovl) or not (Windows_Media_Player_12_Basic's Vol, default_visible="0": its toggle
            # button lit while it's open)
            shown = {re.sub(r'_\d+x\d+$', '', k.split(':')[1] if k.startswith('tracks:') else k.split(':')[0]).lower()
                     for k in harness_keys(s).values()}
            for ln in pf.read_text(encoding='utf-8', errors='replace').splitlines():
                f = ln.split('\t')
                if f[0] == '#container' and len(f) >= 4 and (f[3].strip() or f[2].lower() in shown):
                    store[f'open:{stem}:{f[2]}'] = '1'
        # the color theme Winamp was captured in: the modern UI's saved one (Engine::start, Host::get_private)
        if theme := plan_color_theme(s):
            store[f'{stem}:foo_winamp_skins/colortheme:{stem}'] = theme
        # the skin's script settings Winamp was captured with (ConfigAttributeObject: "config:<guid>/<attribute>")
        for guid, name, value in plan_configs(s):
            store[f'{stem}:config:{guid.lower()}/{name}'] = value
        # and its private values (Host::get_private: "<skin>:<section>/<item>")
        for sec, item, value in plan_privates(s):
            store[f'{stem}:{sec}/{item}'] = value
        # No playlist window in the skin: Winamp shows its Playlist Editor in the skin's frame; ours is foobar2000's
        # playlist in the generic frame (FALLBACK_PLAYLIST), opened when Winamp had its window open. So too when
        # Winamp had more playlist windows than the skin's (Jessica_Alba_Modern_Skin_ver_1's Pledit, built empty:
        # the playlist in the frame besides it; the modern UI opens the frame only when no window of the skin's
        # holds the playlist)
        wf = CAPTURES / s / 'windows.txt'
        if wf.exists() and sum(1 for f in (window_row(ln) for ln in wf.read_text(encoding='utf-8', errors='replace').splitlines())
                               if len(f) > 2 and PLAYLIST_TITLE.match(f[2])) > own_playlists(s):
            store[f'open:{stem}:{FALLBACK_PLAYLIST}'] = '1'
    db = sqlite3.connect(dest / 'config.sqlite')
    db.execute('INSERT OR REPLACE INTO configBlobs(name, value) VALUES(?, ?)', (MODERN_STORE_VAR, store_blob(store)))
    db.commit()
    db.close()
    return dest


# The skins the UIs load at start (cfg_skin_path, cfg_modern_skin_path): none in the test profiles. With one saved,
# foobar2000 first shows that skin (the template's last, e.g. Nokia_3300) until "/winamp_skin:" replaces it.
SKIN_PATH_VARS = ('cfg_var.28B0B177-A606-48EC-93D5-AAC347F74B47', 'cfg_var.4FDBB154-DE14-4F47-B061-52BFB61509D7')


# fallback_skin_path (src/common/guids.h cfg_fallback_skin_path): where a classic skin's missing files come from.
# Winamp takes them from its own built-in skin: the test profiles get that skin, winamp_default.wsz in
# skins_classic (the bitmaps built into Winamp's winamp.exe; test data only, never in git or shipped), also tested.
FALLBACK_SKIN_VAR = 'cfg_var.6A4C81FC-D322-427A-A863-94B298B5D861'
FALLBACK_SKIN = SKIN_DIRS['classic'] / 'winamp_default.wsz'


def fallback_skin():
    if not FALLBACK_SKIN.exists():
        raise SetupError(f'no {FALLBACK_SKIN}: Winamp\'s built-in classic skin, the fallback skin of the tests')
    return FALLBACK_SKIN


# tooltips (src/common/guids.h cfg_tooltips): off in the tests. A hover state's capture would show ours (a click
# plan's hover held 3 s: Rumbling_Amp's gallery), Winamp's capture never shows its own.
TOOLTIPS_VAR = 'cfg_var.8106AC48-41AC-4FC0-B402-EFF7F99DD8BC'


def no_saved_skin(template):
    """A profile template as every test run starts it: no skin remembered (the run's is passed on the command line),
    the fallback skin set, tooltips off."""
    db = sqlite3.connect(template / 'config.sqlite')
    db.executemany('DELETE FROM configStrings WHERE name = ?', [(v,) for v in SKIN_PATH_VARS])
    db.execute('INSERT OR REPLACE INTO configInts(name, value) VALUES(?, 0)', (TOOLTIPS_VAR,))
    db.execute('INSERT OR REPLACE INTO configStrings(name, value) VALUES(?, ?)', (FALLBACK_SKIN_VAR, winpath(fallback_skin())))
    db.commit()
    db.close()


VIS_MODE_VAR = 'cfg_var.D5B14C0F-9F24-4DF7-A5FD-7C9DFDDB4772'  # vis_mode (classic): spectrum 0, oscilloscope 1, off 2


def classic_vis_off(template, dest):
    """A copy of a classic profile template with the visualizer off: the tracks state, as winamp_capture sets
    Winamp.ini's sa for it (starting a track, the visualizer's animation freezes at any frame when paused)."""
    shutil.rmtree(dest, ignore_errors=True)
    shutil.copytree(template, dest)
    db = sqlite3.connect(dest / 'config.sqlite')
    db.execute('INSERT OR REPLACE INTO configInts(name, value) VALUES(?, 2)', (VIS_MODE_VAR,))
    db.commit()
    db.close()
    return dest


def capture_times(folder):
    """When winamp_capture took each state's screenshots ("t=HH:MM:SS.mmm"): {"start": Winamp's main window's (its
    title "Winamp ...", or "... - Winamp" with tracks: where clocks mostly are), else the first window's, "tracks": the
    same of the tracks state, "<id>:<layout>": that mode capture's}. foobar2000's test clock is
    set to them (fb2k_capture "#clock" lines), so clocks in skins show the same time."""
    out = {}
    for log, state in (('windows.txt', 'start'), ('tracks.txt', 'tracks')):
        p = folder / log
        if p.exists():
            lines = p.read_text(encoding='utf-8', errors='replace').splitlines()
            # a start on the virtual clock (winamp_capture --clock): the time of day it stood still at, which its
            # clocks show (their timers stand still with it)
            held = next((ln.split('\tt=')[1].split('\t')[0] for ln in lines if ln.startswith('#virtual_time\t') and '\tt=' in ln), None)
            if held:
                out[state] = held
                continue
            for ln in lines:
                f = ln.split('\t')
                at = next((x[2:] for x in f if x.startswith('t=')), None)
                if not at:
                    continue
                main = len(f) > 2 and (f[2].startswith('Winamp ') or ' - Winamp' in f[2])
                if main or state not in out:
                    out[state] = at
                if main:
                    break
    p = folder / 'modes.txt'
    if p.exists():
        for ln in p.read_text(encoding='utf-8', errors='replace').splitlines():
            f = ln.split('\t')
            at = next((x[2:] for x in f if x.startswith('t=')), None)
            if len(f) >= 3 and at:
                out[f'{f[0]}:{f[1]}'] = at
    return out


@capture_lock
def fb2k_capture(m, skins, arch, out, clear=True):
    """Captures the skins in the foobar2000 test install (newest DLL deployed into its profile templates) into out."""
    install, templates = fb2k_paths(arch)
    if not install.exists() or not all(t.exists() for t in templates.values()):
        raise SetupError(f'no foobar2000 test install for {arch}: run skintest fb2k-setup {arch}')
    dll = newest_dll(arch)
    comp = ARCHS[arch][1]
    for t in templates.values():
        d = t / comp / 'foo_winamp_skins'
        d.mkdir(parents=True, exist_ok=True)
        shutil.copy2(dll, d / dll.name)
        pdb = dll.with_suffix('.pdb')
        if pdb.exists():
            shutil.copy2(pdb, d / pdb.name)
        parts = dll.parent / PARTS_ZIP  # our system skin for modern skins, built next to the DLL
        if not os.environ.get('SKINTEST_COMPONENT'):
            ensure_parts(dll.parent)
        if not parts.exists():
            raise SetupError(f'no {PARTS_ZIP} next to {dll}: build it')
        shutil.copy2(parts, d / PARTS_ZIP)
        no_saved_skin(t)
    # foo_skintest (unix/harness/foo_skintest.cpp): sets up the tracks state
    helper = REPO / 'unix' / f'build-{arch}' / 'foo_skintest.dll'
    if not helper.exists() or helper.stat().st_mtime < (REPO / 'unix' / 'harness' / 'foo_skintest.cpp').stat().st_mtime:
        build('foo_skintest', REPO / 'unix' / f'build-{arch}')
    for t in templates.values():
        d = t / comp / 'foo_skintest'
        d.mkdir(parents=True, exist_ok=True)
        shutil.copy2(helper, d / helper.name)
    print(f'fb2k {arch}: {dll}', file=sys.stderr)
    if clear:  # only these skins' captures: other skins' last results stay acceptable
        for s in skins:
            shutil.rmtree(out / Path(m.get(s, 'file')).stem, ignore_errors=True)
    out.mkdir(parents=True, exist_ok=True)
    for kind in ('classic', 'modern'):
        group = [s for s in skins if m.kind(s) == kind]
        if not group:
            continue
        files = [winpath(skin_path(m, s)) for s in group]
        plan = out / f'plan-{kind}.txt'
        lines = []
        for s in group:
            pf = CAPTURES / s / 'plan.txt'
            if pf.exists():
                lines += [ln for ln in pf.read_text(encoding='utf-8', errors='replace').splitlines()
                          if ln and (not ln.startswith('#') or ln.startswith(('#about\t', '#settle\t', '#settle_tracks\t', '#tracks_pos\t', '#vis_off\t', '#vis_off_mode\t')))]
            stem = Path(m.get(s, 'file')).stem
            # the second Winamp's clocks showed: its screenshot came after their last tick (20:57:29.926 showed
            # 20:57:29; foobar2000 set to .926 had ticked to :30 by its own capture)
            # (a state held on the virtual clock: its exact time, which gen_skintest's time of day gave the skin's clocks)
            held_states = {st for log, st in (('windows.txt', 'start'), ('tracks.txt', 'tracks'))
                           if (CAPTURES / s / log).exists() and '#virtual_time\t' in (CAPTURES / s / log).read_text(encoding='utf-8', errors='replace')}
            lines += [f'#clock\t{stem}\t{state}\t{at if state in held_states else at.split(".")[0] + ".000"}'
                      for state, at in capture_times(CAPTURES / s).items()]
            # the virtual time Winamp's start was held at (winamp_capture --clock: its settle wait), for foobar2000's
            wf = CAPTURES / s / 'windows.txt'
            held = next((ln.split('\t')[1] for ln in (wf.read_text(encoding='utf-8', errors='replace').splitlines() if wf.exists() else [])
                         if ln.startswith('#virtual_time\t')), None)
            if held:
                lines.append(f'#virtual_time\t{stem}\t{held}')
            # and its tracks state's: held at ms for the captures, set up while held at from=
            tf = CAPTURES / s / 'tracks.txt'
            for ln in (tf.read_text(encoding='utf-8', errors='replace').splitlines() if tf.exists() else []):
                f = ln.split('\t')
                frm = next((x[5:] for x in f if x.startswith('from=')), None)
                if f[0] == '#virtual_time' and frm:
                    lines.append(f'#virtual_time_tracks\t{stem}\t{f[1]}\t{frm}')
                    break
        plan.write_text('\r\n'.join(lines) + '\r\n', encoding='utf-8', newline='')
        if kind == 'classic':
            tmpl, ttmpl = templates[kind], classic_vis_off(templates[kind], out.parent / f'{out.name}-template-tracks')
        else:
            tmpl = open_all_template(templates[kind], out.parent / f'{out.name}-template', m, group)
            ttmpl = open_all_template(templates[kind], out.parent / f'{out.name}-template-tracks', m, group, sa_mode='0')
        extra = ['--modes', winpath(plan), '--tracks', winpath(TRACKS), '--tracks-profile', winpath(ttmpl)]
        files = list_args(files, out / f'skins_list-{kind}.txt')
        r = run_tool('fb2k_capture', [winpath(install), winpath(tmpl), winpath(out)] + extra + files,
                     timeout=120 + 30 * (len(group) + len(lines)))
        if r is not None:  # its per-skin lines (windows, timings of the starts) for a look
            (out / f'fb2k_capture-{kind}.log').write_text(r.stdout + r.stderr, encoding='utf-8')
        if r is None or r.returncode != 0:
            raise SetupError(f'fb2k_capture failed: {"timeout" if r is None else (r.stdout + r.stderr)[-800:]}')


def no_focus(m, skin, out):
    p = out / Path(m.get(skin, 'file')).stem / 'windows.txt'
    return p.exists() and '#foreground\tfailed' in p.read_text(encoding='utf-8', errors='replace')


def fb2k_checks(res, m, skins, arch, reuse=False):
    out = RUNS / f'fb2k-{arch}'
    if not reuse:  # reuse: the captures of the last run compared again
        t0 = time.time()
        fb2k_capture(m, skins, arch, out)
        print(f'fb2k {arch}: captured in {time.time() - t0:.1f} s', file=sys.stderr)
        retry = [s for s in skins if no_focus(m, s, out)]
        if retry:  # another program kept the focus: once more for those
            fb2k_capture(m, retry, arch, out, clear=False)
    per_skin(res, fb2k_skin, [(s, arch, str(out)) for s in skins])


def resolve_shared(skin, ours, wa_all):
    """foobar2000's windows whose title several containers share, keyed as the Winamp window of that title and size
    each one looks most like (as the harness pairs them: harness_keys). One that matches only windows already taken:
    a copy of one, as Winamp's duplicates it skips (winamp_capture "skipped (duplicate)"), left out too."""
    shared = shared_titles(skin)
    if not shared:
        return ours
    out, taken = [], set()
    for key, cls, title, png, state in ours:
        base = key[len('tracks:'):] if key.startswith('tracks:') else key
        if base not in shared or not png:
            out.append((key, cls, title, png, state))
            continue
        pre = key[:len(key) - len(base)]
        a = pngimg.load(png)
        best = None
        for k, c, t, p, s in wa_all:
            if not p or t != title or not k.startswith(pre) or (pre == '' and k.startswith('tracks:')):
                continue
            b = pngimg.load(p)
            if a[:2] != b[:2]:
                continue
            d = pngimg.diff_points(a, b, ())[0]
            n = len(d) if hasattr(d, '__len__') else int(d)
            if best is None or n < best[0]:
                best = (n, k)
        if best is None or best[1] in taken:
            continue  # no window of its size, or a copy of one already compared
        taken.add(best[1])
        out.append((best[1], cls, title, png, state))
    return out


def fb2k_skin(skin, arch, out):
    """The foobar2000 gates of one skin, from its captures in out (a worker: per_skin)."""
    m, res, out = WORKER_M, SkinItems(), Path(out)
    gate = f'fb2k:{arch}'
    stem = Path(m.get(skin, 'file')).stem
    if why := fb2k_crash(out / stem):  # its capture stopped there: what it has isn't compared
        clear_sheets(skin, (gate + ':golden', gate + ':winamp'))
        res.add(skin, gate, '-', 'fail', why, arch=arch)
        return res.items
    ours = all_windows(out / stem, skin)
    wa_all = all_windows(CAPTURES / skin, skin)
    wa = {k: png for k, cls, title, png, state in wa_all}
    ours = resolve_shared(skin, ours, wa_all)
    ours = merge_windows(m, skin, ours, out / stem, RUNS / 'merged' / out.name / skin)
    wa_all = merge_windows(m, skin, wa_all, CAPTURES / skin, RUNS / 'merged' / 'winamp' / skin)
    wa = {k: png for k, cls, title, png, state in wa_all}
    if not ours:
        res.add(skin, gate, '-', 'fail', 'no windows captured in foobar2000', arch=arch)
        return res.items
    focus = no_focus(m, skin, out)
    if focus:
        res.add(skin, gate, '-', 'info', 'another program kept the focus (twice): title bars may be drawn inactive; '
                'golden differences of this skin are reported as info', arch=arch)
    first = len(res.items)
    seen = set()
    clear_sheets(skin, (gate + ':golden', gate + ':winamp'))
    if why := broken_capture(skin):
        res.add(skin, gate + ':winamp', '-', 'fail', f'Winamp capture broken: {why}', arch=arch)
    idle = {k: p for k, cls, title, p, state in ours if not k.startswith('tracks:')}
    gdir = FB2K_GOLDENS / arch / skin
    wa_dialogs, our_dialogs = read_dialogs(CAPTURES / skin), read_dialogs(out / stem)

    def as_idle(key, png, ref, ref_idle, rects):
        """A tracks-state window that looks just as it does idle, and so does its reference: the idle
        window's sheet shows it already (e.g. a Thinger, which shows nothing of the track)."""
        base = key[len('tracks:'):]
        return key.startswith('tracks:') and same_picture(png, idle.get(base), rects) and same_picture(ref, ref_idle, rects)
    later = {}  # (gate, tracks key) -> its sheet left out as the idle window's: drawn after all if that one has none
    for key, cls, title, png, state in ours:
        if state == 'other' and cls == 'tooltips_class32':
            continue  # the real mouse happened to rest on a window: not part of the test
        if state == 'other':
            res.add(skin, gate, key, 'fail', f'unexpected window {cls} "{title}" (an error message?)', arch=arch)
            continue
        if not png:
            res.add(skin, gate, key, 'fail', f'capture {state}', arch=arch)
            continue
        seen.add(key)
        grects = fb2k_masks(m, skin, key, golden=True)
        tol = int(m.get(skin, 'tolerance.fb2k.' + key, 0))
        golden = gdir / (fname(key) + '.png')
        dup = as_idle(key, png, golden, gdir / (fname(key[len('tracks:'):]) + '.png'), grects)
        if dup and golden.exists():
            later[gate + ':golden', key] = lambda key=key, png=png, golden=golden, rects=grects: diff_sheet(
                skin, gate + ':golden', key, pngimg.load(png), pngimg.load(golden), 'golden', rects)
        golden_check(res, skin, gate + ':golden', key, png, golden, grects, tol, sheet=not dup, arch=arch)
        rects = fb2k_masks(m, skin, key)
        # a playlist by its title, or any window fb2k_capture found an embedded playlist in (Dragon_v3.0's "Winamp PlayList",
        # Wurlitzer-1's main window): its parts file
        if m.kind(skin) == 'modern' and (is_playlist(key, title) or Path(str(png)[:-len('.png')] + '.playlist.txt').exists()) and wa.get(key):
            # modern playlists: their default masks (command bar, scrollbar, the list's left edge, track lines with
            # tracks) and mask.winamp.<window> (Winamp's own drawing we don't copy, as in the harness gate)
            rects = rects + m.masks(skin, 'winamp', key) + playlist_masks(
                png, *(((idle.get(key[7:]), wa.get(key[7:])), wa[key]) if key.startswith('tracks:') else ()))
        if key in wa and wa[key]:
            rects = rects + winamp_only_masks(skin, key, wa[key])  # web pages (Winamp's IE, our link), Thinger icons
            a, b = pngimg.load(wa[key]), winamp_view(skin, key, pngimg.load(png))
            pts, counted = pngimg.diff_points(a, b, rects)
            n = len(pts)
            dup = n and as_idle(key, png, wa[key], wa.get(key[len('tracks:'):]), rects)
            sheet = {'sheet': diff_sheet(skin, gate + ':winamp', key, b, a, 'Winamp', rects, pts, counted)} if n and not dup else {}
            if dup:
                later[gate + ':winamp', key] = lambda key=key, a=a, b=b, rects=rects, pts=pts, counted=counted: diff_sheet(
                    skin, gate + ':winamp', key, b, a, 'Winamp', rects, pts, counted)
            score(res, skin, gate + ':winamp', key, n, m.get(skin, 'fb2k.' + key), tol=tol, arch=arch, winamp=str(wa[key]), image=str(png), **sheet)
        elif key in wa_dialogs:  # its clicks open a dialog in Winamp, which would cover the window: not captured there
            res.add(skin, gate + ':winamp', key, 'info', f'not compared: Winamp opened a dialog on its clicks ({wa_dialogs[key].split(' | ')[0][:80]})', arch=arch, image=str(png))
        elif key != 'prefs-about':  # an about page without skin.about.group: Winamp shows none to capture
            res.add(skin, gate + ':winamp', key, 'info', 'no such window in the Winamp capture', arch=arch, image=str(png))
    if focus:  # inconclusive, not a regression
        for i in res.items[first:]:
            if i['state'] == 'fail' and i['gate'].endswith(':golden'):
                i['state'], i['msg'] = 'info', 'inconclusive (no focus): ' + i['msg']
    for key in our_dialogs:  # foobar2000 opened a dialog on the clicks: not captured
        if key not in seen:
            res.add(skin, gate, key, 'fail', f'foobar2000 opened a dialog on its clicks ({our_dialogs[key].split(' | ')[0][:80]}): not captured', arch=arch)
            seen.add(key)
    # foobar2000's playlist editors, idle and with tracks: a Winamp playlist under another name (Dragon_v3.0's, which
    # Winamp opens as its own "Playlist Editor" instead of the skin's "Winamp PlayList") isn't missing
    our_pl = {k.startswith('tracks:') for k, cls, title, png, state in ours if png and is_playlist(k, title)}
    for key in wa:  # Winamp shows it, foobar2000 doesn't: 100% different until fixed or accepted
        if key not in seen and is_playlist(key) and key.startswith('tracks:') in our_pl:
            continue
        if key not in seen and key.split(':')[-1] not in WINAMP_OWN:
            # all of it differs, but for its masks (mask.fb2k.<window>: StripAmp's Winamp-only fallback playlist)
            px = png_area(wa[key])
            if (rects := fb2k_masks(m, skin, key)) and wa[key] and Path(wa[key]).exists():
                a = pngimg.load(str(wa[key]))
                px = len(pngimg.diff_points(a, (a[0], a[1], bytearray(a[0] * a[1] * 4)), rects)[0])
            score(res, skin, gate + ':winamp', key, px, m.get(skin, 'fb2k.' + key), arch=arch, detail='window missing in foobar2000',
                  **(missing_sheet(skin, gate + ':winamp', key, wa[key]) if px else {}))  # masked away: no sheet
    # a tracks window failing as its idle one does, whose sheet was left out: drawn after all when the idle window has
    # none (it passes, e.g. its own masks hide the difference), so every failure has a sheet to look at
    sheets = {(i['gate'], i['key']) for i in res.items[first:] if i.get('sheet')}
    for i in res.items[first:]:
        draw = later.get((i['gate'], i['key']))
        if draw and i['state'] in ('fail', 'info') and not i.get('sheet') and (i['gate'], i['key'][len('tracks:'):]) not in sheets:
            i['sheet'] = draw()

    return res.items


# --- commands ------------------------------------------------------------------------------------------

def skin_path(m, skin):
    f = m.get(skin, 'file')
    p = SKIN_DIRS[m.kind(skin)] / f
    if not p.exists():
        raise SetupError(f'{skin}: {p} not found')
    return p


def select(m, names, kind=None):
    """The named skins (all without names), only classic or modern ones with kind."""
    if not names:
        return [s for s in m.skins if not kind or m.kind(s) == kind]
    out = []
    for n in names:
        if n not in m.skins:
            raise SetupError(f'{n}: not in {MANIFEST.name} (add it with skintest add)')
        if not kind or m.kind(n) == kind:
            out.append(n)
    return out


def archs_of(a):
    return ['x64', 'x86'] if a == 'both' else [a]


def cmd_check(args, fb2k_only=False):
    started = time.time()
    m = Manifest()
    skins = select(m, args.skins, getattr(args, 'kind', None))
    res = Results(m)
    if not fb2k_only:
        harness_checks(res, m, [s for s in skins if m.kind(s) == 'modern'], batch=not args.no_batch, reuse=getattr(args, 'reuse', False))
    for arch in archs_of(args.fb2k) if args.fb2k else []:
        fb2k_checks(res, m, skins, arch, reuse=getattr(args, 'reuse', False))
    res.save()
    return res.report(args.verbose, started)


def cmd_remask(args):
    """New masks without capturing anything: the stored plans' "#" lines (the default masks: animations, web pages,
    Thingers, stand-ins, tabs) made again by the current modern_harness (recapture --plan-only), then the last run's
    harness renders and foobar2000 captures compared again (check --reuse) with them and skins.txt's masks.
    foobar2000: the archs given, else x64; only skins captured there with their Winamp capture's states (current)."""
    started = time.time()
    m = Manifest()
    skins = select(m, args.skins, args.kind)
    if not args.keep_plans:  # --keep-plans: only skins.txt's masks changed (the plan's "#" lines as stored)
        refresh_plans(m, skins)
    res = Results(m)
    harness_checks(res, m, [s for s in skins if m.kind(s) == 'modern'], batch=False, reuse=True)
    archs = archs_of(args.fb2k) if args.fb2k else [a for a in ('x64',)
                                                     if any((RUNS / f'fb2k-{a}' / Path(m.get(s, 'file')).stem).exists() for s in skins)]
    for arch in archs:
        def current(s):
            """Captured with the skin's current Winamp states: every mode of its Winamp capture is in foobar2000's (an
            older capture can lack states added since: they'd be reported missing). Not by file times: the sandbox's
            clock writes them."""
            d = RUNS / f'fb2k-{arch}' / Path(m.get(s, 'file')).stem

            def modes(f):
                return {tuple(ln.split('\t')[:2]) for ln in f.read_text(encoding='utf-8', errors='replace').splitlines()
                        if ln.strip() and not ln.startswith('#')} if f.exists() else set()
            return d.exists() and modes(CAPTURES / s / 'modes.txt') <= modes(d / 'modes.txt')
        have = [s for s in skins if current(s)]
        if len(have) < len(skins):
            print(f'fb2k {arch}: left out, captured before states were added in Winamp: ' + ' '.join(s for s in skins if s not in have), file=sys.stderr)
        fb2k_checks(res, m, have, arch, reuse=True)
    res.save()
    return res.report(args.verbose, started)


def find_skin_file(name):
    p = Path(name)
    if p.exists():
        kind = 'modern' if p.suffix.lower() == '.wal' else 'classic'
        if p.resolve().parent != SKIN_DIRS[kind].resolve():
            shutil.copy2(p, SKIN_DIRS[kind] / p.name)
            print(f'copied {p.name} into {SKIN_DIRS[kind]}')
        return p.stem, p.name
    for kind, d in SKIN_DIRS.items():
        for ext in ('', '.wal', '.wsz', '.zip'):
            if (d / (name + ext)).is_file():
                return Path(name + ext).stem, name + ext
    raise SetupError(f'{name}: no such skin in {SKIN_DIRS["modern"]} or {SKIN_DIRS["classic"]}')


@capture_lock
def plan_seconds(stem, lines, wait):
    """About how long winamp_capture takes over a skin, from its plan: every entry a fresh Winamp (about 3 s) given
    the skin's settle time (#settle) and then its clicks' waits, plus the start and the tracks state."""
    settle = {'#settle': wait * 1000, '#settle_tracks': wait * 1000}
    for ln in lines:
        f = ln.split('\t')
        if f[0] in settle and f[1:2] == [stem] and len(f) > 2 and f[2].strip().isdigit():
            settle[f[0]] = int(f[2])
    secs = 10 + 3 + settle['#settle'] / 1000 + 3 + settle['#settle_tracks'] / 1000
    for ln in lines:
        f = ln.split('\t')
        if ln.startswith('#') or f[0] != stem or len(f) < 5:
            continue
        secs += 3 + settle['#settle'] / 1000
        for step in f[4].split(';'):
            last = step.split('|')[-1]
            secs += int(last) / 1000 if last.isdigit() else 0.1
    return secs


def color_theme_lines(m, skins):
    """The plan's "#colortheme<TAB>skin<TAB>gammaset" lines: skins.txt's colortheme, the color theme a modern skin is
    tested in (Winamp: winamp_capture's studio.xnf "Color Themes"; the harness and foobar2000 read it from the plan
    stored with the capture). A theme the skin doesn't define is an error: both programs would quietly show Default."""
    out = []
    for s in skins:
        theme = m.get(s, 'colortheme', '')
        if not theme:
            continue
        ids = set()
        with zipfile.ZipFile(skin_path(m, s)) as z:
            for n in z.namelist():
                if n.lower().endswith('.xml'):
                    ids |= {i.lower() for i in re.findall(r'<gammaset\s[^>]*?id\s*=\s*"([^"]*)"', z.read(n).decode('utf-8', 'replace'), re.I)}
        if theme.lower() not in ids:
            raise SetupError(f'{s}: colortheme {theme!r} is none of the skin\'s color themes ({len(ids)} found)')
        out.append(f'#colortheme\t{Path(m.get(s, "file")).stem}\t{theme}')
    return out


CONFIG_KEY = re.compile(r'(\{[0-9A-Fa-f]{8}(?:-[0-9A-Fa-f]{4}){3}-[0-9A-Fa-f]{12}\})/(.+)')


def config_lines(m, skins):
    """The plan's "#config<TAB>skin<TAB>{guid}<TAB>attribute<TAB>value" lines: skins.txt's config.<item guid>/<attribute>,
    a setting of the skin's script (Config.newItem's GUID, newAttribute's name) the tests start with (Winamp:
    winamp_capture's studio.xnf; the harness and foobar2000 read it from the plan stored with the capture)."""
    out = []
    for s in skins:
        stem = Path(m.get(s, 'file')).stem
        for k, v in sorted(m.keys(s, 'config.').items()):
            c = CONFIG_KEY.fullmatch(k)
            if not c or '\t' in k + v:
                raise SetupError(f'{s}: config.{k}: expected config.{{item guid}}/<attribute> = value')
            out.append(f'#config\t{stem}\t{c.group(1)}\t{c.group(2)}\t{v}')
    return out


def private_lines(m, skins):
    """The plan's "#private<TAB>skin<TAB>section<TAB>item<TAB>value" lines: skins.txt's private.<section>/<item>, a value
    of the skin's script (System.setPrivateString/Int; the section is the script's, up to the last "/") the tests start
    with (Winamp: winamp_capture's studio.xnf, "<section>_<item>"; the harness and foobar2000 read it from the plan
    stored with the capture). A skin's variants (one .wal copy each) can so start in other states of its script."""
    out = []
    for s in skins:
        stem = Path(m.get(s, 'file')).stem
        for k, v in sorted(m.keys(s, 'private.').items()):
            sec, _, item = k.rpartition('/')
            if not sec or not item or '\t' in k + v:
                raise SetupError(f'{s}: private.{k}: expected private.<section>/<item> = value')
            out.append(f'#private\t{stem}\t{sec}\t{item}\t{v}')
    return out


def plan_privates(skin):
    """The private values the skin's capture was made with (its stored plan's "#private" lines): (section, item, value)."""
    pf = CAPTURES / skin / 'plan.txt'
    if not pf.exists():
        return []
    return [tuple(f[2:5]) for f in (ln.split('\t') for ln in pf.read_text(encoding='utf-8', errors='replace').splitlines())
            if f[0] == '#private' and len(f) >= 5]


def plan_configs(skin):
    """The script settings the skin's capture was made with (its stored plan's "#config" lines): (guid, name, value)."""
    pf = CAPTURES / skin / 'plan.txt'
    if not pf.exists():
        return []
    return [tuple(f[2:5]) for f in (ln.split('\t') for ln in pf.read_text(encoding='utf-8', errors='replace').splitlines())
            if f[0] == '#config' and len(f) >= 5]


def plan_color_theme(skin):
    """The color theme the skin's capture was made in (its stored plan's "#colortheme" line), or None."""
    pf = CAPTURES / skin / 'plan.txt'
    if pf.exists():
        for ln in pf.read_text(encoding='utf-8', errors='replace').splitlines():
            f = ln.split('\t')
            if f[0] == '#colortheme' and len(f) >= 3 and f[2]:
                return f[2]
    return None


def save_plans(m, skins, lines, started):
    """Each skin's part of the plan beside its capture: foobar2000 runs replay the same clicks. For every skin
    captured in this run (windows.txt written since it started) and not broken in Winamp, also when the run
    failed or timed out: its captures are kept then, and without a plan they'd have no states to compare."""
    for s in skins:
        d = CAPTURES / s
        fresh = (d / 'windows.txt').exists() and (d / 'windows.txt').stat().st_mtime >= started
        broken = (d / 'broken.txt').exists() and (d / 'broken.txt').stat().st_mtime >= started
        if not fresh or broken:
            continue
        stem = Path(m.get(s, 'file')).stem
        mine = [ln for ln in lines if ln.split('\t')[0] == stem or (ln.startswith('#') and ln.split('\t')[1:2] == [s])]
        (d / 'plan.txt').write_text('\r\n'.join(mine) + '\r\n', encoding='utf-8', newline='')


def report_script_failures(skins, started):
    """The skins whose MAKI script stopped in Winamp in this run (winamp_capture's script_failures.txt, Wasabi's Guru
    Meditation), also when the run failed: to be fixed as <name>_patched."""
    for s in skins:
        sf = CAPTURES / s / 'script_failures.txt'
        if sf.exists() and sf.stat().st_mtime >= started:
            states = [ln.split('\t')[0] for ln in sf.read_text(encoding='utf-8', errors='replace').splitlines() if ln.strip()]
            print(f'{s}: Winamp Script Failure in {len(states)} state(s) ({", ".join(states[:5])}{", ..." if len(states) > 5 else ""}):'
                  f' code and script in {winpath(CAPTURES / s / "script_failure.png")}', file=sys.stderr)


def winamp_capture(m, skins, wait, new_plans=False, stored_plans=False):
    """Winamp captures (+ the other layouts of modern skins) into skintest/winamp_captures/<skin>. Modern skins
    replay the plan stored with their last capture; it's made again (modern_harness --modes, about 10 s a skin) only
    for skins without one or with one older than the engine's sources (src/modern), or for all with new_plans;
    stored_plans: every stored one replayed, whatever its age (a recapture for a capture tool change).
    Returns {skin: why} for the skins Winamp can't show (winamp_capture's broken.txt: an error dialog instead of the
    skin, Winamp exiting, no skin window): those keep their earlier capture, if any."""
    modern = [s for s in skins if m.kind(s) == 'modern']
    RUNS.mkdir(parents=True, exist_ok=True)
    plan = RUNS / 'plan.txt'
    lines = []
    engine = max((f.stat().st_mtime for f in (REPO / 'src' / 'modern').rglob('*') if f.is_file()), default=0)
    stored = {s: CAPTURES / s / 'plan.txt' for s in modern
              if not new_plans and (CAPTURES / s / 'plan.txt').exists() and (stored_plans or (CAPTURES / s / 'plan.txt').stat().st_mtime >= engine)}
    # a panel state given in skins.txt (click.*) the stored plan lacks: made again
    for s in list(stored):
        have = {tuple(ln.split('\t')[1:4:2]) for ln in stored[s].read_text(encoding='utf-8', errors='replace').splitlines()}
        if any(tuple(k.split(':', 1)) not in have for k in m.keys(s, 'click.')):
            del stored[s]
    for s, pf in stored.items():
        lines += [ln for ln in pf.read_text(encoding='utf-8', errors='replace').splitlines() if ln.strip() and not ln.startswith(('#colortheme\t', '#config\t', '#private\t'))]
    fresh = [s for s in modern if s not in stored]
    if fresh:  # every window the skin's clicks open and every layout they switch to (modern_harness --modes)
        lines += make_plans(fresh)
    lines += color_theme_lines(m, modern)
    lines += config_lines(m, modern)
    lines += private_lines(m, modern)
    if stored:
        print(f'{len(stored)} modern skin(s) replay their stored plans (--new-plans to make them again)', file=sys.stderr)
    if fresh:
        print(f'{len(fresh)} modern skin(s) get new plans (none stored, older than src/modern, or --new-plans)', file=sys.stderr)
    for s in skins:  # classic: windowshade of the main window, equalizer and playlist editor (double-click on the title bar)
        if m.kind(s) == 'classic':
            stem = Path(m.get(s, 'file')).stem
            lines += [f'{stem}\tmain\tmain\tshade\tmain|main|dblclick|100|5||',
                      f'{stem}\teq\tWinamp Equalizer\tshade\teq|Winamp Equalizer|dblclick|100|5||',
                      f'{stem}\tpledit\tWinamp Playlist Editor\tshade\tpledit|Winamp Playlist Editor|dblclick|100|5||',
                      f'#tracks_pos\t{stem}\t{CLASSIC_TRACKS_POS_MS}']
    plan.write_text('\r\n'.join(lines) + '\r\n', encoding='utf-8', newline='')
    args = [winpath(WINAMP), winpath(CAPTURES), '--close-running', '--wait', str(wait), '--modes', winpath(plan), '--tracks', winpath(TRACKS)]
    if modern:  # gen_skintest (unix/harness/gen_skintest.cpp, x86 like the test Winamp): every Vis off in the tracks state
        helper = REPO / 'unix' / 'build-x86' / 'gen_skintest.dll'
        # and in_skintest.dll beside it (unix/harness/in_skintest.cpp), which winamp_capture installs too: it loads
        # gen_skintest before Winamp loads gen_ff, so the virtual clock covers the skin's load
        for target in ('gen_skintest', 'in_skintest'):
            dll = REPO / 'unix' / 'build-x86' / f'{target}.dll'
            if not dll.exists() or dll.stat().st_mtime < (REPO / 'unix' / 'harness' / f'{target}.cpp').stat().st_mtime:
                build(target, REPO / 'unix' / 'build-x86')
        args += ['--plugin', winpath(helper)]
        if VIRTUAL_CLOCK:  # and its virtual clock: the start state at the settle time
            args.append('--clock')
    print(f'capturing {len(skins)} skin(s) in Winamp...', file=sys.stderr)
    started = time.time() - 5
    paths = list_args([winpath(skin_path(m, s)) for s in skins], plan.with_name('skins_list.txt'))
    # the time limit from the plans, twice their estimate (Winamp in the sandbox runs behind it): a fixed 60 s a skin
    # timed out 48 hiddenskins.com skins, 15 s of settle per entry, about 80 s each
    budget = 120 + 2 * sum(plan_seconds(Path(m.get(s, 'file')).stem, lines, wait) for s in skins)
    try:
        r = run_tool('winamp_capture', args + paths, timeout=budget)
    finally:  # the plans of the skins captured, also when the run fails or times out
        save_plans(m, skins, lines, started)
        report_script_failures(skins, started)
    if r is None or r.returncode != 0:
        raise SetupError(f'winamp_capture failed (exit {None if r is None else r.returncode}): {"timeout" if r is None else (r.stdout[-1500:] + "\n--stderr--\n" + r.stderr[-800:])}')
    if (WINAMP / 'Settings.before-capture').exists():  # winamp_capture couldn't put the user's Settings back
        raise SetupError(f'Winamp\'s Settings weren\'t restored: the user\'s are in {winpath(WINAMP / "Settings.before-capture")}')
    broken = {}
    for s in skins:
        bt = CAPTURES / s / 'broken.txt'
        if bt.exists() and bt.stat().st_mtime >= started:
            broken[s] = bt.read_text(encoding='utf-8', errors='replace').strip()
            print(f'{s}: broken in Winamp ({broken[s]})' + ('; earlier capture kept' if (CAPTURES / s / 'windows.txt').exists() else ''), file=sys.stderr)
            continue
        if not (CAPTURES / s / 'windows.txt').exists():
            raise SetupError(f'{s}: Winamp capture produced nothing ({(r.stdout + r.stderr)[-300:]})')
    errs = [ln for ln in (r.stdout + r.stderr).splitlines() if "didn't open" in ln or 'no window' in ln or 'gen_skintest' in ln]
    for ln in errs:
        print('winamp_capture: ' + ln, file=sys.stderr)
    return broken


def unfinished_add(m, skin):
    """A skins.txt section an interrupted add left (or one written for an add: a variant's note and private.* values):
    only file, status, note and private.*, and no Winamp capture."""
    return {k for k in m.skins[skin]['values'] if not k.startswith('private.')} <= {'file', 'status', 'note'} and not any((CAPTURES / Path(m.get(skin, 'file', skin)).stem).glob('*.png'))


def cmd_add(args):
    m = Manifest()
    names, new = [], set()
    for n in args.skins:
        stem, file = find_skin_file(n)
        have = next((h for h in (stem, stem + '_patched') if h in m.skins and not unfinished_add(m, h)), None)
        if have:
            print(f'{stem}: already tested as {have} (skintest recapture {have} to capture it again)', file=sys.stderr)
            continue
        if stem not in m.skins or unfinished_add(m, stem):
            new.add(stem)
            m.set(stem, 'file', file)
            m.set(stem, 'status', 'pending')
        names.append(stem)
    if not names:
        return 1
    m.save()
    if not args.no_capture:
        try:
            broken = winamp_capture(m, names, args.wait)
        except BaseException:  # interrupted or a setup error: the new skins aren't added
            for s in new:
                m.skins.pop(s, None)
            m.save()
            raise
        if broken:  # nothing to compare with: not added
            for s in broken:
                if s in new:
                    m.skins.pop(s, None)
                    if not (CAPTURES / s / 'windows.txt').exists():
                        shutil.rmtree(CAPTURES / s, ignore_errors=True)
            m.save()
            names = [n for n in names if n not in broken]
            print(f'not added, broken in Winamp: {", ".join(broken)}', file=sys.stderr)
            if not names:
                return 1
    # foobar2000 too when its test install is set up (classic skins are checked only there)
    have_fb2k = fb2k_paths('x64')[0].exists() and not args.no_fb2k
    args.skins, args.fb2k, args.no_batch, args.verbose = names, 'x64' if have_fb2k else None, False, False
    if not have_fb2k and not args.no_fb2k:
        print('no foobar2000 test install (skintest fb2k-setup): foobar2000 checks skipped', file=sys.stderr)
    rc = cmd_check(args)
    print('review the differences (skintest show <skin>), then: skintest accept ' + ' '.join(names))
    return rc


# Winamp captures (add, recapture) take modern skins' start state on gen_skintest's virtual clock, held at the
# settle wait ("#virtual_time" in windows.txt, with the time of day it stood still at); the harness and foobar2000
# (/winamp_skin_time:) then render that moment too, so looping animations aren't masked there (modes and tracks
# run on real time). SKINTEST_CLOCK=0: off.
VIRTUAL_CLOCK = os.environ.get('SKINTEST_CLOCK') != '0'
PLAN_JOBS = int(os.environ.get('SKINTEST_JOBS') or os.cpu_count() or 2)


# one skin's modern_harness --modes: WeeAmp_2's takes 205 s alone, more with every core busy
PLAN_TIMEOUT = 900


def make_plans(skins):
    """The click plans of modern skins (modern_harness --modes): one process per skin, SKINTEST_JOBS (default: the
    CPU count) at a time, as each skin's plan is independent. Returns the plan lines in the skins' order."""
    from concurrent.futures import ThreadPoolExecutor
    out = RUNS / 'plans'
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    tool('modern_harness')  # built (if stale) once, before the workers
    # panel states given in skins.txt ("click.<id>:<layout>@<name> = <object id> ..."): ones our engine doesn't show on
    # their clicks yet, which the harness's search can't find (IPHONE_THEME_ALBUM_ART_SUPPORT's EQ drawer)
    m = Manifest()
    by_stem = {Path(m.get(k, 'file', k)).stem: k for k in m.skins}

    def one(job):
        i, s = job
        f = out / f'{i}.txt'
        given = [f'--state={k}={",".join(v.split())}' for k, v in m.keys(by_stem.get(s, s), 'click.').items()]
        wa = capture_work_area(by_stem.get(s, s))
        given += [f'--workarea={wa}'] if wa else []
        # the skin's private values the tests start with (private.<section>/<item>): its plan is made in that state
        given += [f'--private={k}={v}' for k, v in sorted(m.keys(by_stem.get(s, s), 'private.').items())]
        r = run_tool('modern_harness', ['--modes', winpath(SKIN_DIRS['modern']), winpath(f), s] + given, timeout=PLAN_TIMEOUT)
        if r is None or r.returncode != 0 or not f.exists():
            why = f'timeout ({PLAN_TIMEOUT} s)' if r is None else ' '.join((r.stdout + r.stderr).split()[-12:])
            raise SetupError(f'modern_harness --modes failed for {s}: {why}')
        return f.read_text(encoding='utf-8', errors='replace').splitlines()
    with ThreadPoolExecutor(max(1, min(len(skins), PLAN_JOBS))) as ex:
        return [ln for part in ex.map(one, enumerate(skins)) for ln in part]


def refresh_plans(m, skins):
    """Rewrites the plan.txt of the skins' Winamp captures from the current harness, keeping their click entries
    (what Winamp was captured with), its color theme ("#colortheme") and settings ("#config"): only the other "#" lines (containers,
    animations, about) are updated."""
    modern = [s for s in skins if m.kind(s) == 'modern']
    if not modern:
        return
    lines = make_plans(modern)
    for s in modern:
        pf = CAPTURES / s / 'plan.txt'
        old = pf.read_text(encoding='utf-8', errors='replace').splitlines() if pf.exists() else []
        stem = Path(m.get(s, 'file')).stem
        new = [ln for ln in old if not ln.startswith('#') or ln.startswith(('#colortheme\t', '#config\t', '#private\t'))] + [ln for ln in lines if ln.startswith('#') and ln.split('\t')[1:2] == [stem]]
        pf.write_text('\r\n'.join(new) + '\r\n', encoding='utf-8', newline='')


def cmd_recapture(args):
    m = Manifest()
    skins = select(m, args.skins, args.kind)
    if args.plan_only:
        refresh_plans(m, skins)
        print(f'plans of {len(skins)} skin(s) refreshed')
        return 0
    broken = winamp_capture(m, skins, args.wait, args.new_plans, args.stored_plans)
    args.skins, args.fb2k, args.no_batch, args.verbose = skins, None, False, False
    rc = cmd_check(args)
    if broken:  # a script failure or an error in Winamp: the run fails, pending skin or not
        sys.stdout.flush()  # after check's verdict
        print(f'skintest: FAILED, broken in Winamp: {", ".join(broken)}', file=sys.stderr)
        return max(rc, 1)
    return rc


def cmd_accept(args):
    m = Manifest()
    items = load_last()
    skins = list(m.skins) if args.all else select(m, args.skins)
    gates = set(args.gate.split(',')) if args.gate else set(GATES)
    for skin in skins:
        mine = [i for i in items if i['skin'] == skin]
        if not mine:
            print(f'{skin}: no results in the last run: skipped')
            continue
        # the images and reports of a run are replaced by the next run of any skin: accept only what is still there
        files = [i[k] for i in mine for k in ('image', 'block') if i.get(k) and (i['gate'].split(':')[0] in gates)]
        if any(not Path(f).exists() for f in files):
            print(f'{skin}: the last run\'s files for it were replaced by a later run: run check {skin} (with --fb2k for fb2k) again')
            continue
        if any(i['key'] == '-' and i['state'] == 'fail' and i.get('msg', '').startswith('foobar2000 crashed') for i in mine):
            print(f'{skin}: foobar2000 crashed in the last run: not accepted')
            continue
        done = []
        if 'golden' in gates and any(i['gate'] == 'golden' for i in mine):
            d = GOLDENS / skin
            shutil.rmtree(d, ignore_errors=True)
            d.mkdir(parents=True)
            for i in mine:
                if i['gate'] == 'golden' and i.get('image') and Path(i['image']).exists():
                    shutil.copy2(i['image'], d / Path(i['image']).name)
            clear_sheets(skin, ('golden',))
            done.append('golden')
        if 'winamp' in gates and any(i['gate'] == 'winamp' for i in mine):
            for k in m.keys(skin, 'winamp.'):
                m.set(skin, 'winamp.' + k, None)
            for i in mine:
                if i['gate'] == 'winamp' and 'px' in i:
                    m.set(skin, 'winamp.' + i['key'], str(i['px']))
            done.append('winamp')
        if 'batch' in gates:
            for i in mine:
                if i['gate'] == 'batch' and i.get('block') and Path(i['block']).exists():
                    BATCH_DIR.mkdir(exist_ok=True)
                    shutil.copy2(i['block'], BATCH_DIR / (skin + '.txt'))
                    done.append('batch')
        if 'fb2k' in gates and any(i['gate'].startswith('fb2k') for i in mine):
            worst = {}
            for arch in {i['arch'] for i in mine if i.get('arch')}:  # replaced, not added to: no stale windows
                shutil.rmtree(FB2K_GOLDENS / arch / skin, ignore_errors=True)
                clear_sheets(skin, (f'fb2k:{arch}:golden',))
            for i in mine:
                if i['gate'].endswith(':golden') and i.get('image') and Path(i['image']).exists():
                    d = FB2K_GOLDENS / i['arch'] / skin
                    d.mkdir(parents=True, exist_ok=True)
                    shutil.copy2(i['image'], d / (fname(i['key']) + '.png'))
                elif i['gate'].endswith(':winamp') and 'px' in i:
                    worst[i['key']] = max(worst.get(i['key'], 0), i['px'])
            if worst:
                for k in m.keys(skin, 'fb2k.'):
                    m.set(skin, 'fb2k.' + k, None)
                for k, v in worst.items():
                    m.set(skin, 'fb2k.' + k, str(v))
            done.append('fb2k')
        m.set(skin, 'status', 'accepted')
        if args.note:
            m.set(skin, 'note', args.note)
        print(f"{skin}: accepted {', '.join(done) or 'nothing (no results for those gates)'}")
    m.save()
    return 0


def cmd_show(args):
    items = [i for i in load_last() if i['skin'] == args.skin]
    if args.window:
        items = [i for i in items if i['key'] == args.window]
    else:
        items = [i for i in items if i['state'] in ('fail', 'new', 'info')]
    if args.gate:
        items = [i for i in items if i['gate'].startswith(args.gate)]
    out = RUNS / 'show'
    out.mkdir(parents=True, exist_ok=True)
    m = Manifest()
    n = 0
    for i in items:
        ref = i.get('golden') if i['gate'].endswith('golden') else i.get('winamp')
        img = i.get('image')
        if not ref or not img or not Path(ref).exists() or not Path(img).exists():
            print(f"{i['gate']} {i['key']}: {i['msg'] or i['state']} (no images)")
            continue
        a, b = pngimg.load(ref), pngimg.load(img)
        if not i['gate'].endswith('golden'):
            b = winamp_view(args.skin, i['key'], b)
        # the masks the check used
        g, key = i['gate'], i['key']
        if g.startswith('fb2k'):
            rects = (fb2k_masks(m, args.skin, key) + winamp_only_masks(args.skin, key, ref) if g.endswith('winamp')
                     else fb2k_masks(m, args.skin, key, golden=True))
        elif g == 'golden':
            rects = m.masks(args.skin, 'golden', key)
        else:
            rects = m.masks(args.skin, 'winamp', key) + animated_masks(args.skin).get(key, []) + winamp_only_masks(args.skin, key, ref)
        _, _, boxes = pngimg.diff(a, b, rects)
        what = 'golden' if i['gate'].endswith('golden') else 'Winamp'
        print(f"{i['gate']} {i['key']}: {i['msg']}")
        for k, (x0, y0, x1, y1, px) in enumerate(boxes[:args.boxes]):
            w = x1 - x0 + 9
            scale = max(1, min(8, 480 // max(1, w)))
            cw, ch, cp = pngimg.crop_pair(a, b, (x0, y0, x1, y1), scale)
            p = out / f"{args.skin}_{i['gate'].replace(':', '-')}_{fname(i['key'])}_{k}.png"
            pngimg.save(p, cw, ch, cp)
            print(f'  {x0},{y0}-{x1},{y1} ({px} px): {p}  ({what} above, ours below, x{scale})')
            n += 1
    if not n:
        print('nothing to show')
    return 0


def cmd_remove(args):
    """Takes skins out of the suite: their skins.txt section, Winamp captures, goldens, accepted batch reports and
    everything the runs left of them (renders, captures, plans, crops, difference sheets, last.json items). The skin
    files themselves stay."""
    m = Manifest()
    gone = []
    for s in args.skins:
        if s not in m.skins:
            print(f'{s}: not in the suite', file=sys.stderr)
            continue
        stem = Path(m.get(s, 'file', s)).stem
        names = {s, stem}
        paths = [d / n for n in names for d in (CAPTURES, GOLDENS, RUNS / 'harness', RUNS / 'plans')]
        paths += [d / n for n in names for d in [FB2K_GOLDENS / a for a in ARCHS] + [RUNS / f'fb2k-{a}' for a in ARCHS]]
        paths += [d / f'{n}{e}' for n in names for d in (BATCH_DIR, RUNS / 'batch') for e in ('.txt', '.block.txt')]
        own = re.compile('|'.join(rf'\[{re.escape(n)}\]_|{re.escape(n)}_(golden|winamp|fb2k|batch)' for n in names))
        for d in (DIFFS, RUNS / 'show'):
            if d.exists():
                paths += [f for f in d.iterdir() if own.match(f.name)]
        n = 0
        for f in paths:
            if f.is_dir():
                shutil.rmtree(f)
            elif f.exists():
                f.unlink()
            else:
                continue
            n += 1
        m.skins.pop(s)
        gone.append(s)
        print(f'{s}: removed ({n} files and folders)')
    if gone:
        m.save()
        if LAST.exists():
            d = json.loads(LAST.read_text(encoding='utf-8'))
            d['items'] = [i for i in d['items'] if i['skin'] not in gone]
            LAST.write_text(json.dumps(d, indent=1), encoding='utf-8')
    return 0 if len(gone) == len(args.skins) else 1


SKINS_REPORT = WS / 'SKINS.txt'  # skins_report.py: per modern skin, the API it uses that we lack


def skin_gaps():
    """SKINS.txt's rows: skin -> its API gaps (empty: "ok"), for the skins still in skins_modern/."""
    if not SKINS_REPORT.exists():
        raise SetupError(f'no {SKINS_REPORT} (foo_winamp_skins/unix/harness/skins_report.py writes it)')
    rows, cols = {}, None  # the columns as the dashes under the header (the Skin column as wide as the longest name)
    for line in SKINS_REPORT.read_text(encoding='utf-8').splitlines():
        if line.startswith('------') and cols is None:
            cols = [m.span() for m in re.finditer(r'-+', line)]
        elif cols and line.strip():
            api = line[cols[-1][0]:].strip()
            rows[line[:cols[0][1]].rstrip()] = [] if api == 'ok' else [g for g in api.split(', ') if g]
    # skins taken out of skins_modern/ (e.g. moved to skins_excluded/) are gone until SKINS.txt is made again
    have = {f.stem for f in SKIN_DIRS['modern'].iterdir()}
    return {s: g for s, g in rows.items() if s in have}


def cmd_gaps(args):
    if args.skin:
        rows, rc = skin_gaps(), 0
        for s in args.skin:
            name = s if s in rows or not s.endswith('_patched') else s[:-len('_patched')]
            if name not in rows:
                print(f'{s}: not in {SKINS_REPORT.name} (a modern skin from skins_modern/?)', file=sys.stderr)
                rc = 1
                continue
            g = rows[name]
            print(f"{s}: {len(g)} gap{'' if len(g) == 1 else 's'}" + (f' (from {name})' if name != s else ''))
            for x in g:
                print(f'- {x}')
        return rc
    if args.n is None:
        print('skintest gaps: give N or --skin', file=sys.stderr)
        return 2
    m = Manifest()
    tested = {Path(m.get(s, 'file', s)).stem for s in m.skins}
    tested |= {t[:-len('_patched')] for t in tested if t.endswith('_patched')}  # Winamp needs the patched copy
    rows = {s: g for s, g in skin_gaps().items() if not (args.untested and s in tested) and not (args.tested and s not in tested)}
    mark = (lambda s: s + '*' if s in tested and not args.tested else s)
    if args.n == 0:
        ok = sorted((s for s, g in rows.items() if not g), key=str.lower)
        print(f'{len(ok)} skins without gaps' + (' (* tested)' if not args.untested and not args.tested else '') + ':')
        for s in ok:
            print(f'- {mark(s)}')
        return 0
    if not args.untested and not args.tested:
        print('* tested')
    for k in range(1, args.n + 1):
        skins = [s for s, g in rows.items() if len(g) == k]
        if not skins:
            continue
        print(f"{k} gap{'s' if k > 1 else ''}: {len(skins)} skins")
        by = {}
        for s in skins:
            for g in rows[s]:
                by.setdefault(g, []).append(s)
        for g, ss in sorted(by.items(), key=lambda x: (-len(x[1]), x[0].lower())):
            print(f"- {g}: {len(ss)} skin{'s' if len(ss) > 1 else ''} ({', '.join(mark(s) for s in sorted(ss, key=str.lower))})")
    return 0


def cmd_list(args):
    m = Manifest()
    for s in m.skins:
        wa = m.keys(s, 'winamp.')
        fb = m.keys(s, 'fb2k.')
        worst = max([float(v) for v in wa.values()] or [0])
        print(f"{s:<32} {m.kind(s):<8} {m.get(s, 'status', '?'):<9} winamp {len(wa)} windows (worst {worst:.2f}%), fb2k {len(fb)}"
              f"{'  ; ' + m.get(s, 'note') if m.get(s, 'note') else ''}")
    return 0


def cmd_stabilize(args):
    """Captures in foobar2000 several times without changes; what differs between runs (clocks, real-time
    animations) becomes mask.fb2k-golden.<window> rectangles (of the comparison with our accepted capture)."""
    m = Manifest()
    skins = select(m, args.skins)
    runs = []
    for k in range(args.runs):
        out = RUNS / f'stabilize-{args.arch}-{k}'
        fb2k_capture(m, skins, args.arch, out)
        runs.append(out)
        if k + 1 < args.runs:
            time.sleep(args.pause)
    changed = 0
    for skin in skins:
        stem = Path(m.get(skin, 'file')).stem
        first = {key: png for key, cls, title, png, state in all_windows(runs[0] / stem, skin) if png}
        for key, png in first.items():
            old_rects = set(fb2k_masks(m, skin, key, golden=True))
            old_tol = int(m.get(skin, 'tolerance.fb2k.' + key, 0))
            boxes, worst = [], 0
            a = pngimg.load(png)
            for other in runs[1:]:
                pngs = {k2: p2 for k2, c2, t2, p2, st2 in all_windows(other / stem, skin) if p2}
                if key in pngs:
                    n, _, bx = pngimg.diff(a, pngimg.load(pngs[key]), sorted(old_rects))
                    boxes += bx
                    worst = max(worst, n)
            if not boxes:
                continue
            if len(boxes) <= 4:  # a clock, a counter: mask those spots
                rects = set(m.masks(skin, 'fb2k-golden', key)) | {(max(0, x0 - 2), max(0, y0 - 2), x1 - x0 + 5, y1 - y0 + 5) for x0, y0, x1, y1, _ in boxes}
                v = ' '.join(f'{x},{y},{w},{h}' for x, y, w, h in sorted(rects))
                m.set(skin, f'mask.fb2k-golden.{key}', v)
                print(f'{skin}  mask.fb2k-golden.{key} = {v}')
            else:  # scattered (an animation): a tolerance of three times the worst run-to-run change
                tol = max(old_tol, 3 * worst)
                m.set(skin, f'tolerance.fb2k.{key}', tol)
                print(f'{skin}  tolerance.fb2k.{key} = {tol} px ({len(boxes)} changing spots, up to {worst} px)')
            changed += 1
    m.save()
    print(f'{changed} window(s) masked or given a tolerance; then: skintest fb2k both ... and accept --gate fb2k')
    return 0


def winamp_ini():
    """[Winamp] of the portable Winamp's Settings.clean (what every Winamp capture starts from)."""
    p = WINAMP / 'Settings.clean' / 'Winamp.ini'
    out, sec = {}, ''
    if p.exists():
        for line in p.read_text(encoding='utf-8', errors='replace').splitlines():
            line = line.strip()
            if line.startswith('['):
                sec = line
            elif sec == '[Winamp]' and '=' in line:
                k, _, val = line.partition('=')
                out[k.strip()] = val.strip()
    return out


def cmd_sandbox(args):
    """Writes skintest/sandbox/skintest.wsb: Windows Sandbox with the workspace mapped (and subst'ed to its own
    drive letter, so paths stay the same) and the agent started at logon. Open it on Windows to start the sandbox.
    --stop: kills the job running there instead."""
    if args.stop:
        try:
            jid = json.loads((SANDBOX / 'jobs' / 'job.json').read_text(encoding='utf-8'))['id']
        except (OSError, ValueError, KeyError):
            raise SetupError('no sandbox job')
        if (SANDBOX / 'jobs' / f'{jid}.exit').exists():
            print(f'job {jid} already finished')
            return 0
        (SANDBOX / 'jobs' / 'cancel.txt').write_text(jid)
        print(f'job {jid}: cancel sent')
        return 0
    ws = winpath(WS)
    if len(ws) < 3 or ws[1:3] != ':\\':
        raise SetupError(f'the workspace must be on a drive letter for the sandbox: {ws}')
    if not str(DATA.resolve()).startswith(str(WS.resolve())):
        raise SetupError(f'{DATA} is outside the workspace {WS}: not in the sandbox')
    drive, rest = ws[0], ws[3:]
    inside = 'C:\\m\\' + rest
    agent = inside + '\\' + winpath(TESTS / 'sandbox' / 'agent.ps1')[len(ws) + 1:]
    SANDBOX.mkdir(parents=True, exist_ok=True)
    wsb = SANDBOX / 'skintest.wsb'
    from xml.sax.saxutils import escape
    # --workarea: the agent closes the sandbox's taskbar and sets this work area (else the sandbox keeps its own:
    # skins sized to the screen, as -Flo-, are captured in Winamp in the sandbox too)
    work = args.workarea or ''
    cmd = (f'powershell.exe -NoProfile -ExecutionPolicy Bypass -WindowStyle Minimized -File "{agent}" '
           f'-Drive {drive} -Jobs "{winpath(SANDBOX / "jobs")}"' + (f' -WorkArea {work}' if work else '') +
           (' -Sound' if args.sound else ''))  # muted unless --sound
    wsb.write_text(f'''<Configuration>
  <Networking>Disable</Networking>
  <MemoryInMB>{args.memory}</MemoryInMB>
  <ClipboardRedirection>Disable</ClipboardRedirection>
  <MappedFolders>
    <MappedFolder>
      <HostFolder>{escape(ws)}</HostFolder>
      <SandboxFolder>{escape(inside)}</SandboxFolder>
      <ReadOnly>false</ReadOnly>
    </MappedFolder>
  </MappedFolders>
  <LogonCommand>
    <Command>{escape(cmd)}</Command>
  </LogonCommand>
</Configuration>
''', encoding='utf-8')
    # the .wsb can't ask for a maximized window: a launcher opens it and maximizes the sandbox's window (a minimized
    # sandbox stops drawing, and a small one is smaller than the skins' screen)
    ps1 = SANDBOX / 'start-sandbox.ps1'
    ps1.write_bytes(b'\xef\xbb\xbf' + f'''# Opens skintest.wsb and maximizes the Windows Sandbox window (written by skintest.py sandbox).
$wsb = Join-Path $PSScriptRoot 'skintest.wsb'
Add-Type -Namespace W -Name U -MemberDefinition '[DllImport("user32.dll")] public static extern bool PostMessage(System.IntPtr h, uint msg, System.IntPtr wp, System.IntPtr lp);'
$before = @(Get-Process | Where-Object {{ $_.MainWindowTitle -like '*Sandbox*' }} | ForEach-Object {{ $_.Id }})
Start-Process $wsb
for ($i = 0; $i -lt 240; $i++) {{
    Start-Sleep -Milliseconds 500
    $p = Get-Process | Where-Object {{ $_.MainWindowTitle -like '*Sandbox*' -and $_.MainWindowHandle -ne 0 -and $before -notcontains $_.Id }} | Select-Object -First 1
    if ($p) {{ break }}
}}
if (-not $p) {{ exit 1 }}
# the sandbox's desktop takes the window's size only once its session is up: wait for the agent inside (agent.alive
# rewritten after this start), then maximize it as its title bar's button does (WM_SYSCOMMAND SC_MAXIMIZE: the
# sandbox resizes its desktop on that, not on ShowWindow)
$alive = Join-Path $PSScriptRoot 'agent.alive'
$started = Get-Date
for ($i = 0; $i -lt 360; $i++) {{
    Start-Sleep -Milliseconds 500
    if ((Test-Path $alive) -and (Get-Item $alive).LastWriteTime -gt $started) {{ break }}
}}
Start-Sleep -Seconds 2
[W.U]::PostMessage($p.MainWindowHandle, 0x0112, [System.IntPtr]0xF030, [System.IntPtr]::Zero) | Out-Null
'''.replace('\n', '\r\n').encode('utf-8'))
    (SANDBOX / 'start-sandbox.cmd').write_bytes(
        b'@powershell.exe -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File "%~dp0start-sandbox.ps1"\r\n')
    print(f'open on Windows: {winpath(SANDBOX / "start-sandbox.cmd")} (or {winpath(wsb)}, then maximize its window)')
    print('while the sandbox runs, fb2k_capture and winamp_capture run in it (SKINTEST_SANDBOX=0: on this desktop)')
    return 0


def cmd_fb2k_setup(args):
    for arch in archs_of(args.arch):
        src_dir, comp, _ = ARCHS[arch]
        src = WS / src_dir
        if not (src / 'foobar2000.exe').exists():
            raise SetupError(f'{src}: no foobar2000 install to copy')
        install, templates = fb2k_paths(arch)
        if not install.exists():
            print(f'{arch}: copying {src} (without its profile) to {install}')
            shutil.copytree(src, install, ignore=lambda d, names: ['profile'] if Path(d) == src else [])
            (install / 'portable_mode_enabled').touch()
        # the x64 install's settings for both: the same settings make x64 and x86 results comparable (fb2k.<window>
        # values are shared), and that profile is the one in daily use (knows both UIs, so no "new UI" prompt)
        profile = Path(args.source) if args.source else WS / ARCHS['x64'][0] / 'profile'
        if not (profile / 'config.sqlite').exists():
            raise SetupError(f'{profile}: no config.sqlite')
        for kind, t in templates.items():
            shutil.rmtree(t, ignore_errors=True)
            t.mkdir(parents=True)
            for name in PROFILE_KEEP:
                p = profile / name
                if p.is_dir():
                    shutil.copytree(p, t / name)
                elif p.exists():
                    shutil.copy2(p, t / name)
            db = sqlite3.connect(t / 'config.sqlite')
            set_ui(db, kind)
            db.execute('DELETE FROM configBlobs WHERE name = ?', (MODERN_STORE_VAR,))
            # as Winamp's tests: the song title stands still (autoscroll off; Winamp: autoscrollname=0) and the
            # title formats are the defaults (Winamp's own)
            db.execute('INSERT OR REPLACE INTO configInts(name, value) VALUES(?, 0)', (AUTOSCROLL_VAR,))
            for var in FORMAT_VARS:
                for table in ('configStrings', 'configBlobs'):
                    db.execute(f'DELETE FROM {table} WHERE name = ?', (var,))
            if MAIN_TITLE_FORMAT[kind]:
                db.execute('INSERT OR REPLACE INTO configStrings(name, value) VALUES(?, ?)', (FORMAT_VARS[0], MAIN_TITLE_FORMAT[kind]))
            ini = winamp_ini()
            for var, key, conv in WINAMP_SETTINGS:
                if key in ini:
                    db.execute('INSERT OR REPLACE INTO configInts(name, value) VALUES(?, ?)', (var, conv(ini[key])))
            db.execute('INSERT OR REPLACE INTO configStrings(name, value) VALUES(?, ?)', (PL_FONT_VAR, ini.get('playlist_custom_font', 'Arial')))
            db.execute('INSERT OR REPLACE INTO configStrings(name, value) VALUES(?, ?)', (EQ_VALUES_VAR, eq_values(ini)))
            db.execute('INSERT OR REPLACE INTO configInts(name, value) VALUES(?, 1)', (PL_FONT_SMOOTH_VAR,))
            # Winamp's volume (0..255) in foobar2000 through our slider curve (player::slider_to_db: 10 log2(slider))
            vol = int(ini.get('volume', 200)) / 255.0
            db.execute("UPDATE configReals SET value = ? WHERE name LIKE 'core.output.%volume'", (max(-100.0, 10 * math.log2(vol)) if vol > 0 else -100.0,))
            db.commit()
            db.close()
            (t / comp / 'foo_winamp_skins').mkdir(parents=True)
            print(f'{arch}: {kind} template {t} (settings of {profile})')
    print('foobar2000 goldens depend on these templates: after a new fb2k-setup, check and accept with --gate fb2k again')
    return 0


def main():
    ap = argparse.ArgumentParser(prog='skintest', description=__doc__.split('\n')[0])
    sub = ap.add_subparsers(dest='cmd', required=True)
    p = sub.add_parser('check', help='run the checks (harness gates; --fb2k adds foobar2000)')
    p.add_argument('skins', nargs='*')
    p.add_argument('--fb2k', choices=['x64', 'x86', 'both'])
    p.add_argument('--kind', choices=['classic', 'modern'], help='only classic or only modern skins (e.g. after changes to src/classic or src/modern only)')
    p.add_argument('--no-batch', action='store_true')
    p.add_argument('--reuse', action='store_true', help="compare the last run's renders and captures again: no harness render, no foobar2000 capture")
    p.add_argument('-v', '--verbose', action='store_true')
    p = sub.add_parser('fb2k', help='foobar2000 checks only')
    p.add_argument('--kind', choices=['classic', 'modern'], help='only classic or only modern skins (e.g. after changes to src/classic or src/modern only)')
    p.add_argument('fb2k', nargs='?', choices=['x64', 'x86', 'both'], default='x64')
    p.add_argument('skins', nargs='*')
    p.add_argument('-v', '--verbose', action='store_true')
    p = sub.add_parser('add', help='capture skins in Winamp and add them as pending')
    p.add_argument('skins', nargs='+')
    p.add_argument('--wait', type=float, default=1, help="seconds after the start where the plan has no measure (#settle)")
    p.add_argument('--no-capture', action='store_true', help='use the existing Winamp capture')
    p.add_argument('--no-fb2k', action='store_true', help='skip the foobar2000 checks (e.g. while the DLL is older than src/)')
    p = sub.add_parser('recapture', help='capture skins in Winamp again')
    p.add_argument('skins', nargs='*')
    p.add_argument('--plan-only', action='store_true', help='only refresh the "#" lines of the stored plans (no Winamp run)')
    p.add_argument('--kind', choices=['classic', 'modern'], help='only classic or only modern skins (e.g. after changes to src/classic or src/modern only)')
    p.add_argument('--stored-plans', action='store_true', help='replay the stored plans even when older than src/modern (a capture tool change)')
    p.add_argument('--new-plans', action='store_true', help='make the modern skins\' click plans again (modern_harness --modes) instead of replaying the stored ones')
    p.add_argument('--wait', type=float, default=1, help="seconds after the start where the plan has no measure (#settle)")
    p = sub.add_parser('remask', help='apply new default masks to the last captures: the plans\' mask lines made again, then compared again (no capture)')
    p.add_argument('skins', nargs='*')
    p.add_argument('--fb2k', choices=['x64', 'x86', 'both'], help="foobar2000 archs (default: x64, where its last run has the skins' captures)")
    p.add_argument('--kind', choices=['classic', 'modern'], help='only classic or only modern skins')
    p.add_argument('--keep-plans', action='store_true',
                   help="keep the stored plans' # lines (no modern_harness --modes): only skins.txt's masks applied again")
    p.add_argument('-v', '--verbose', action='store_true')
    p = sub.add_parser('sandbox', help='write the Windows Sandbox config that runs the capture tools off this desktop')
    p.add_argument('--memory', type=int, default=4096, help='MB')
    p.add_argument('--stop', action='store_true', help='kill the job running in the sandbox (and the programs it started)')
    p.add_argument('--workarea', help='l,t,r,b: the sandbox without its taskbar, with this work area (e.g. another desktop\'s)')
    p.add_argument('--sound', action='store_true', help='keep the sandbox\'s sound on (default: muted)')
    p = sub.add_parser('accept', help="make the last run's results the expected ones")
    p.add_argument('skins', nargs='*')
    p.add_argument('--all', action='store_true')
    p.add_argument('--gate', help='comma-separated: ' + ','.join(GATES))
    p.add_argument('--note')
    p = sub.add_parser('show', help='zoomed crops of the differences of the last run')
    p.add_argument('skin')
    p.add_argument('window', nargs='?')
    p.add_argument('--gate')
    p.add_argument('--boxes', type=int, default=3)
    sub.add_parser('list', help='the tested skins')
    p = sub.add_parser('remove', help='take skins out of the suite: skins.txt section, captures, goldens, run files')
    p.add_argument('skins', nargs='+')
    p = sub.add_parser('gaps', help="modern skins with at most N API gaps (SKINS.txt), grouped by gap; 0: the skins without gaps; --skin: a skin's gaps")
    p.add_argument('n', type=int, nargs='?')
    p.add_argument('--skin', nargs='+', help="these skins' gaps instead, one per line")
    g = p.add_mutually_exclusive_group()
    g.add_argument('--untested', action='store_true', help='only skins not in the suite')
    g.add_argument('--tested', action='store_true', help='only skins in the suite')
    p = sub.add_parser('stabilize', help='mask what changes between foobar2000 runs by itself (clocks, animations)')
    p.add_argument('skins', nargs='*')
    p.add_argument('--arch', choices=['x64', 'x86'], default='x64')
    p.add_argument('--runs', type=int, default=3)
    p.add_argument('--pause', type=float, default=20, help='seconds between runs (lets clocks move)')
    p = sub.add_parser('fb2k-setup', help='create the foobar2000 test installs and profiles')
    p.add_argument('arch', nargs='?', choices=['x64', 'x86', 'both'], default='both')
    p.add_argument('--from', dest='source', help='profile to take the settings from (default: foobar2000_x64\'s)')
    args = ap.parse_args()
    if args.cmd == 'accept' and not args.all and not args.skins:
        ap.error('accept: name skins or pass --all')
    try:
        if args.cmd == 'check':
            return cmd_check(args)
        if args.cmd == 'fb2k':
            return cmd_check(args, fb2k_only=True)
        return {'add': cmd_add, 'recapture': cmd_recapture, 'remask': cmd_remask, 'accept': cmd_accept, 'show': cmd_show, 'list': cmd_list, 'remove': cmd_remove, 'gaps': cmd_gaps,
                'stabilize': cmd_stabilize, 'fb2k-setup': cmd_fb2k_setup, 'sandbox': cmd_sandbox}[args.cmd](args)
    except SetupError as e:
        print(f'skintest: {e}', file=sys.stderr)
        return 2


if __name__ == '__main__':
    sys.exit(main())

"""Installer core: settings, source validation, the build pipeline and the SD copy.

UI-free; the Tk wizard (app.py) and the CLI (__main__.py) both drive it through
a Context that receives events and can be cancelled. Every pipeline step is a
subprocess of the project's own tools, run from the project root with the
source folders passed as environment variables (tools/bake/sources.py also reads
assets-local/installer.json). Source caches are only ever opened for reading;
their size and modification time are recorded before the run and checked after.
"""
import datetime
import hashlib
import json
import os
import queue
import shutil
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools' / 'extract'))
import mapcache  # noqa: E402

SETTINGS = ROOT / 'assets-local' / 'installer.json'
ROM = ROOT / 'build' / 'hce-pc-gba.gba'
BACKUP_DIR = 'HCE-PC-GBA Backups'
ROM_PREFIX = 'HCE-PC-GBA-'
XBOX_NAMES = [n for n, _, o in mapcache.MULTIPLAYER if o == 'xbox']
PC_NAMES = [n for n, _, o in mapcache.MULTIPLAYER if o == 'pc']
PROTECTED = ('assets-local', 'build', 'private', 'tools-local')   # outputs never count as sources
# ROM map order (the Makefile's MAPS default); the chosen default map goes first.
ROM_ORDER = ['beavercreek', 'hangemhigh', 'chillout', 'prisoner', 'wizard', 'damnation', 'bloodgulch', 'sidewinder',
             'ratrace', 'carousel', 'longest', 'putput', 'boardingaction', 'dangercanyon', 'icefields', 'timberland',
             'gephyrophobia', 'deathisland', 'infinity']
# Maps whose sky tag has no usable panorama model (indoor, or a flat gradient sky): no sky bake.
SKY_SKIP = {'chillout', 'damnation', 'ratrace', 'putput'}
DEFAULTS = dict(xbox_maps='', pc_v5_maps='', pc_maps='', pc_hek_tags='', invader_definitions='', make='',
                maps=['beavercreek'], rom_map='beavercreek', stages=dict(extract=True, bake=True, audio=True, cook=True, make=True),
                sd_copy=False, sd_folder='')


class Cancelled(Exception):
    pass


class StepFailed(Exception):
    pass


# ------------------------------------------------------------------ settings
def load_settings(path=SETTINGS):
    s = json.loads(json.dumps(DEFAULTS))
    try:
        s.update(json.loads(Path(path).read_text(encoding='utf-8')))
    except (OSError, ValueError):
        pass
    if not s.get('invader_definitions'):
        try:
            sys.path.insert(0, str(ROOT / 'tools' / 'bake'))
            import sources
            if (sources.DEFINITIONS / 'bitmap.json').is_file():
                s['invader_definitions'] = str(sources.DEFINITIONS)
        except Exception:
            pass
    if not s.get('make'):
        s['make'] = find_make() or ''
    return s


def save_settings(s, path=SETTINGS):
    Path(path).parent.mkdir(parents=True, exist_ok=True)
    Path(path).write_text(json.dumps(s, indent=2) + '\n', encoding='utf-8')


def find_make():
    for p in (shutil.which('make'), r'C:\msys64\usr\bin\make.exe', r'C:\devkitPro\msys2\usr\bin\make.exe'):
        if p and Path(p).is_file():
            return str(p)
    return None


# ---------------------------------------------------------------- validation
def _inside_project_outputs(folder):
    try:
        rel = Path(folder).resolve().relative_to(ROOT)
    except ValueError:
        return False
    return bool(rel.parts) and rel.parts[0] in PROTECTED


def validate(s):
    """Check every configured source. Returns dict(ok, errors, warnings, maps={name: status}, available=[...])."""
    errors, warnings, maps = [], [], {}
    xbox = s.get('xbox_maps')
    if not xbox or not Path(xbox).is_dir():
        errors.append('Choose the folder holding your Xbox maps (ui.map, beavercreek.map, ...).')
    else:
        if _inside_project_outputs(xbox):
            errors.append('The Xbox maps folder is inside a project output folder; point at your own backup.')
        for name, (p, h) in mapcache.scan_folder(xbox, ['ui'] + XBOX_NAMES).items():
            maps[name] = dict(path=str(p), status='ok' if isinstance(h, dict) else h, origin='xbox',
                              bytes=h['size'] if isinstance(h, dict) else None)
        for need in ('ui', 'beavercreek'):
            if maps.get(need, {}).get('status') != 'ok':
                errors.append('%s.map is required (%s).' % (need, maps.get(need, {}).get('status', 'missing')))
    pcv5 = s.get('pc_v5_maps')
    if pcv5:
        if not Path(pcv5).is_dir():
            errors.append('The PC (v5) maps folder does not exist.')
        else:
            for name, (p, h) in mapcache.scan_folder(pcv5, PC_NAMES).items():
                maps[name] = dict(path=str(p), status='ok' if isinstance(h, dict) else h, origin='pc v5',
                                  bytes=h['size'] if isinstance(h, dict) else None)
            # some Xbox map copies may also sit there; they are not used when the Xbox folder has them
    else:
        warnings.append('No PC (v5) maps folder: the six PC maps, the fuel rod gun and the flamethrower bakes are unavailable.')
    for n in PC_NAMES:
        maps.setdefault(n, dict(path=None, status='no PC (v5) folder', origin='pc v5', bytes=None))
    pc = s.get('pc_maps')
    if pc and not Path(pc).is_dir():
        warnings.append('The PC retail maps folder does not exist.')
    elif pc:
        found = 0
        for n in PC_NAMES:
            p = Path(pc) / (n + '.map')
            if p.is_file():
                try:
                    mapcache.validate(p, n, versions=(7,))
                    found += 1
                except (OSError, mapcache.CacheError) as e:
                    warnings.append('PC retail %s: %s' % (n, e))
        if not found:
            warnings.append('The PC retail maps folder has no valid v7 multiplayer caches.')
        for need in ('ui.map', 'bitmaps.map'):
            if not (Path(pc) / need).is_file():
                warnings.append('The PC retail maps folder has no %s (needed for the six PC map previews).' % need)
    hek = s.get('pc_hek_tags')
    if hek and not Path(hek).is_dir():
        warnings.append('The PC HEK tags folder does not exist.')
    defs = s.get('invader_definitions')
    if not defs or not (Path(defs) / 'bitmap.json').is_file():
        errors.append('Choose the Invader tag definition folder (invader/src/tag/hek/definition, holds bitmap.json).')
    elif not (Path(defs).parents[3] / 'include' / 'invader' / 'hek' / 'fourcc.hpp').is_file():
        errors.append('The Invader definitions must sit in an Invader source checkout (include/invader/hek/fourcc.hpp not found).')
    stages = s.get('stages', {})
    if stages.get('make', True):
        if not s.get('make') or not Path(s['make']).is_file():
            errors.append('MSYS make not found; set its path (C:\\msys64\\usr\\bin\\make.exe).')
        dka = Path(os.environ.get('DEVKITARM', r'C:\msys64\opt\devkitpro\devkitARM'))
        if not (dka / 'bin' / 'arm-none-eabi-gcc.exe').is_file():
            errors.append('devkitARM not found at %s (set DEVKITARM).' % dka)
    preview_status(s, maps, warnings)
    available = [n for n, _, _ in mapcache.MULTIPLAYER if maps.get(n, {}).get('status') == 'ok']
    chosen = [m for m in s.get('maps', []) if m in available]
    if not chosen:
        errors.append('Choose at least one available map.')
    if s.get('rom_map') not in chosen:
        errors.append('The ROM map must be one of the chosen maps.')
    if s.get('sd_copy'):
        sd = s.get('sd_folder')
        if not sd or not Path(sd).is_dir():
            errors.append('The SD copy folder does not exist.')
    extra = [str(Path(pc) / n) for n in ('ui.map', 'bitmaps.map') if pc and (Path(pc) / n).is_file()]
    return dict(ok=not errors, errors=errors, warnings=warnings, maps=maps, available=available, extra_sources=extra)


def _definitions(s):
    defs = s.get('invader_definitions')
    if not defs or not (Path(defs) / 'bitmap.json').is_file():
        return None
    sys.path.insert(0, str(ROOT / 'tools' / 'bake'))
    from cc0 import tagdefs
    return tagdefs.TagDefinitions(Path(defs))


def preview_status(s, maps, warnings):
    """Set maps[name]['preview'] ('ok' / 'missing') and ['preview_source'] for all 19 maps.

    Xbox maps: the plates of the Xbox ui.map. The six PC maps: the 21-plate
    mp_map_grafix of the retail PC ui.map + bitmaps.map (pc_maps), else of the
    optional HEK tag (pc_hek_tags); the same order tools/bake/bake_map_cards.py
    uses. Only headers, tag records and resource tables are read (read-only).
    """
    ui_ok = maps.get('ui', {}).get('status') == 'ok'
    for n in XBOX_NAMES:
        maps.setdefault(n, dict(path=None, status='missing', origin='xbox', bytes=None))
        maps[n].update(preview='ok' if ui_ok else 'missing', preview_source='Xbox ui.map' if ui_ok else 'needs the Xbox ui.map')
    for n in PC_NAMES:
        maps[n].update(preview='missing', preview_source='no PC retail ui.map + bitmaps.map (or HEK tag)')
    try:
        sys.path.insert(0, str(ROOT / 'tools' / 'bake'))
        import bake_map_cards
        defs = _definitions(s)
    except Exception as e:      # reported, never fatal to validation
        warnings.append('PC map previews not checked: %s' % e)
        return
    if defs is None:
        for n in PC_NAMES:
            maps[n]['preview_source'] = 'needs the Invader definitions'
        return
    plates = bake_map_cards.PC_PLATES
    pc, hek = s.get('pc_maps'), s.get('pc_hek_tags')
    if pc and (Path(pc) / 'ui.map').is_file():
        try:
            mapcache.validate(Path(pc) / 'ui.map', 'ui', versions=(7,), multiplayer=False)
            import pc_bitmap
            got = pc_bitmap.check_plates(Path(pc), bake_map_cards.PC_TAG_NAME, defs)
            for n in PC_NAMES:
                state = got[plates[n]] if plates[n] < len(got) else 'plate %d missing' % plates[n]
                if state == 'ok':
                    maps[n].update(preview='ok', preview_source='PC retail ui.map + bitmaps.map')
                else:
                    maps[n]['preview_source'] = 'PC retail: ' + state
        except (OSError, ValueError, KeyError, mapcache.CacheError) as e:
            warnings.append('PC retail map previews: %s' % e)
    todo = [n for n in PC_NAMES if maps[n]['preview'] != 'ok']
    if todo and hek:
        tag = Path(hek) / bake_map_cards.PC_TAG
        if tag.is_file():
            try:
                import hek_bitmap
                count = len(hek_bitmap.read_bitmap_tag(tag, defs))
                for n in todo:
                    if plates[n] < count:
                        maps[n].update(preview='ok', preview_source='PC HEK tag (fallback)')
            except (OSError, ValueError, KeyError) as e:
                warnings.append('PC HEK tag previews: %s' % e)
    missing = [n for n in PC_NAMES if maps[n]['preview'] != 'ok']
    if missing:
        warnings.append('No menu preview for %s: set the PC retail maps folder (ui.map + bitmaps.map).' % ', '.join(missing))


# -------------------------------------------------------------------- running
class Context:
    """Event sink + cancel flag shared by the worker thread and the UI."""

    def __init__(self, emit=None):
        self.events = queue.Queue()
        self.emit_fn = emit
        self._cancel = threading.Event()
        self.proc = None

    def emit(self, kind, **data):
        if self.emit_fn:
            self.emit_fn(kind, data)
        else:
            self.events.put((kind, data))

    def log(self, text):
        self.emit('log', text=text)

    def cancel(self):
        self._cancel.set()
        p = self.proc
        if p and p.poll() is None:
            p.terminate()

    def check(self):
        if self._cancel.is_set():
            raise Cancelled()


def tool_env(s):
    env = dict(os.environ)
    env['PYTHONDONTWRITEBYTECODE'] = '1'
    env['PYTHONUNBUFFERED'] = '1'
    env['PYTHONIOENCODING'] = 'utf-8'
    env['HCE_GBA_MUSIC_SOURCE'] = 'cache'
    env['HCE_GBA_INSTALLER_CONFIG'] = str(SETTINGS)
    for key, var in (('xbox_maps', 'HCE_GBA_XBOX_MAPS'), ('pc_v5_maps', 'HCE_GBA_PC_V5_MAPS'),
                     ('pc_maps', 'HCE_GBA_PC_MAPS'), ('pc_hek_tags', 'HCE_GBA_PC_HEK_TAGS'),
                     ('invader_definitions', 'HCE_GBA_INVADER_DEFS')):
        if s.get(key):
            env[var] = str(Path(s[key]))
        else:
            env.pop(var, None)
    return env


def run(ctx, args, env, label):
    ctx.check()
    ctx.log('$ ' + ' '.join(str(a) for a in args))
    ctx.proc = subprocess.Popen([str(a) for a in args], cwd=str(ROOT), env=env, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True, encoding='utf-8', errors='replace',
                                creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
    for line in ctx.proc.stdout:
        ctx.log(line.rstrip())
    rc = ctx.proc.wait()
    ctx.proc = None
    ctx.check()
    if rc != 0:
        raise StepFailed('%s failed (exit %d)' % (label, rc))


def cache_for(name, report):
    m = report['maps'].get(name)
    if not m or m['status'] != 'ok':
        raise StepFailed('%s is not available' % name)
    return m['path']


def snapshot(report):
    out = {}
    for m in report['maps'].values():
        if m.get('path') and m['status'] == 'ok':
            st = Path(m['path']).stat()
            out[m['path']] = (st.st_size, st.st_mtime_ns)
    for p in report.get('extra_sources', []):       # PC retail ui.map / bitmaps.map (map previews)
        st = Path(p).stat()
        out[p] = (st.st_size, st.st_mtime_ns)
    return out


def rom_maps(s, maps):
    """The maps packed into the ROM: the default map first, then ROM_ORDER."""
    order = sorted(maps, key=lambda m: ROM_ORDER.index(m) if m in ROM_ORDER else len(ROM_ORDER))
    first = s.get('rom_map') if s.get('rom_map') in order else order[0]
    return [first] + [m for m in order if m != first]


def steps(s, report):
    """[(key, label, [commands])] for the chosen stages and maps."""
    py = sys.executable
    maps = [m for m in s['maps'] if m in report['available']]
    st = s.get('stages', {})
    out = []
    if st.get('extract', True):
        out.append(('extract', 'Extract maps', [[py, '-B', 'tools/extract/extract_map.py', m, '--cache', cache_for(m, report)] for m in maps]))
    if st.get('bake', True):
        cmds = [[py, '-B', 'tools/bake/bake_all.py']]
        cmds += [[py, '-B', 'tools/extract/bake_map_world.py', m, '--cache', cache_for(m, report)] for m in maps if m != 'beavercreek']
        cmds += [[py, '-B', 'tools/bake/bake_sky.py', m] for m in maps if m != 'beavercreek' and m not in SKY_SKIP]
        cmds.append([py, '-B', 'tools/bake/bake_map_cards.py'])
        out.append(('bake', 'Bake art, world materials, skies and map cards', cmds))
    if st.get('audio', True):
        out.append(('audio', 'Bake audio and menu music', [[py, '-B', 'tools/bake/audio/bake_audio.py'],
                                                           [py, '-B', 'tools/cook_music.py', '--source', 'cache']]))
    if st.get('cook', True):
        # Each map cooks to build/gen/maps/<map>/ (the large maps' PVS takes minutes);
        # make then packs them all into one ROM (tools/pack_maps.py).
        out.append(('cook', 'Cook maps', [[py, '-B', '-W', 'ignore', 'tools/cook_map.py', m] for m in rom_maps(s, maps)]))
    if st.get('make', True):
        # The world tables and music were just cooked from the user's caches, so they
        # are newer than the Makefile's prerequisites. 'python' resolves to this
        # interpreter through PATH (the Makefile's PY ?= python is unquoted).
        out.append(('make', 'Build the ROM', [[s['make'], 'MAPS=' + ' '.join(rom_maps(s, maps))]]))
    return out


def build(s, ctx):
    """Run the pipeline. Returns dict(rom, sha256, seconds, sd=...)."""
    t0 = time.time()
    report = validate(s)
    if not report['ok']:
        raise StepFailed('; '.join(report['errors']))
    save_settings(s)
    before = snapshot(report)
    env = tool_env(s)
    paths = [str(Path(sys.executable).parent)]
    if s.get('make'):
        paths.append(str(Path(s['make']).parent))
    env['PATH'] = os.pathsep.join(paths + [env.get('PATH', '')])
    plan = steps(s, report)
    total = sum(len(c) for _, _, c in plan)
    done = 0
    try:
        for key, label, cmds in plan:
            ctx.emit('step', key=key, label=label, state='running')
            for c in cmds:
                run(ctx, c, env, label)
                done += 1
                ctx.emit('progress', done=done, total=total)
            ctx.emit('step', key=key, label=label, state='done')
    finally:
        after = snapshot(report)
        if after != before:
            ctx.log('WARNING: a source cache changed size or time during the run (nothing here writes to it).')
    result = dict(seconds=round(time.time() - t0))
    if s.get('stages', {}).get('make', True) and ROM.is_file():
        result.update(rom=str(ROM), sha256=sha256(ROM), bytes=ROM.stat().st_size)
        if s.get('sd_copy') and s.get('sd_folder'):
            ctx.emit('step', key='sd', label='Copy to SD', state='running')
            result['sd'] = copy_to_sd(ROM, Path(s['sd_folder']), ctx)
            ctx.emit('step', key='sd', label='Copy to SD', state='done')
    return result


def sha256(path):
    h = hashlib.sha256()
    with Path(path).open('rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def copy_to_sd(rom, folder, ctx, now=None):
    """Copy the ROM into folder as HCE-PC-GBA-<stamp>.gba. Older builds
    (same prefix) move into 'HCE-PC-GBA Backups' first. Read-back verified."""
    stamp = (now or datetime.datetime.now()).strftime('%Y%m%d-%H%M')
    folder = Path(folder)
    want = sha256(rom)
    backups = folder / BACKUP_DIR
    moved = []
    for old in sorted(folder.glob(ROM_PREFIX + '*.gba')):
        backups.mkdir(exist_ok=True)
        target = backups / old.name
        if target.exists():
            target = backups / ('%s-moved-%s%s' % (old.stem, stamp, old.suffix))
        ctx.log('moving older build %s -> %s' % (old.name, target))
        shutil.move(str(old), str(target))
        moved.append(str(target))
    dest = folder / (ROM_PREFIX + stamp + '.gba')
    tmp = dest.with_suffix('.tmp')
    shutil.copyfile(rom, tmp)
    with tmp.open('rb+') as f:
        os.fsync(f.fileno())
    got = sha256(tmp)
    if got != want:
        tmp.unlink()
        raise StepFailed('SD copy verification failed (read back %s, expected %s)' % (got[:12], want[:12]))
    tmp.replace(dest)
    if sha256(dest) != want:
        raise StepFailed('SD copy verification failed after rename')
    ctx.log('copied %s (sha256 %s..., read back OK)' % (dest, want[:12]))
    return dict(path=str(dest), sha256=want, moved=moved)


def open_folder(path):
    p = Path(path)
    os.startfile(str(p if p.is_dir() else p.parent))

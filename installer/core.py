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
import re
import shutil
import subprocess
import sys
import tempfile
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
DEFAULTS = dict(xbox_maps='', pc_v5_maps='', pc_maps='', pc_campaign_maps='', pc_hek_tags='', invader_definitions='', invader_tools='', ffmpeg='', make='', blender='',
                maps=list(ROM_ORDER), rom_map='beavercreek', stages=dict(extract=True, bake=True, audio=True, cook=True, make=True),
                sd_copy=False, sd_folder='', reference_build='')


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
    if not s.get('blender'):
        s['blender'] = find_blender() or ''
    if not s.get('invader_tools'):
        candidates=[Path(os.environ['HCE_GBA_INVADER_TOOLS'])] if os.environ.get('HCE_GBA_INVADER_TOOLS') else []
        candidates+=sorted((ROOT/'tools-local').glob('invader*'),reverse=True)
        s['invader_tools']=next((str(p) for p in candidates if (p/'invader-build.exe').is_file()),'')
    if not s.get('ffmpeg'):
        s['ffmpeg']=shutil.which('ffmpeg') or (r'C:\msys64\ucrt64\bin\ffmpeg.exe' if Path(r'C:\msys64\ucrt64\bin\ffmpeg.exe').is_file() else '')
    return s


def save_settings(s, path=SETTINGS):
    Path(path).parent.mkdir(parents=True, exist_ok=True)
    Path(path).write_text(json.dumps(s, indent=2) + '\n', encoding='utf-8')


def find_make():
    for p in (shutil.which('make'), r'C:\msys64\usr\bin\make.exe', r'C:\devkitPro\msys2\usr\bin\make.exe'):
        if p and Path(p).is_file():
            return str(p)
    return None


def find_blender():
    candidates=[shutil.which('blender')]
    base=Path(os.environ.get('ProgramFiles',str(Path.home().anchor + 'Program Files')))/'Blender Foundation'
    candidates += [str(p) for p in sorted(base.glob('Blender */blender.exe'),key=lambda p:tuple(int(n) for n in re.findall(r'\d+',p.parent.name)),reverse=True)] if base.is_dir() else []
    return next((p for p in candidates if p and Path(p).is_file()),None)


# ---------------------------------------------------------------- validation
def _inside_project_outputs(folder):
    try:
        rel = Path(folder).resolve().relative_to(ROOT)
    except ValueError:
        return False
    return bool(rel.parts) and rel.parts[0] in PROTECTED


def source_folders(s):
    """Accept an install/extraction root or its explicit maps subfolder."""
    folders={}
    for key in ('xbox_maps','pc_v5_maps','pc_maps','pc_campaign_maps'):
        value=s.get(key,'')
        if value:
            folder=Path(value)
            if folder.is_dir() and not any(folder.glob('*.map')) and (folder/'maps').is_dir() and any((folder/'maps').glob('*.map')):
                value=str(folder/'maps')
        folders[key]=value
    return folders


def validate(s, selection=True):
    """Check every configured source. Returns dict(ok, errors, warnings, maps={name: status}, available=[...])."""
    s=dict(s);resolved=source_folders(s);s.update(resolved)
    errors, warnings, maps = [], [], {}
    normalization=None
    for key in ('pc_v5_maps','pc_maps','pc_campaign_maps','pc_hek_tags'):
        if s.get(key) and _inside_project_outputs(s[key]):
            errors.append(key+' is inside a project output folder; choose your read-only source folder.')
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
        warnings.append('No prepared PC v5 folder: retail PC maps will need local conversion for the full bake.')
    for n in PC_NAMES:
        maps.setdefault(n, dict(path=None, status='no PC (v5) folder', origin='pc v5', bytes=None))
    pc = s.get('pc_maps')
    if pc and not Path(pc).is_dir():
        warnings.append('The PC retail maps folder does not exist.')
    elif pc:
        found = 0
        retail={}
        for n in PC_NAMES:
            p = Path(pc) / (n + '.map')
            if p.is_file():
                try:
                    header=mapcache.validate(p, n, versions=(7,))
                    retail[n]=dict(source=str(p),bytes=header['size'])
                    found += 1
                except (OSError, mapcache.CacheError) as e:
                    warnings.append('PC retail %s: %s' % (n, e))
        if not found:
            warnings.append('The PC retail maps folder has no valid v7 multiplayer caches.')
        for need in ('ui.map', 'bitmaps.map'):
            if not (Path(pc) / need).is_file():
                warnings.append('The PC retail maps folder has no %s (needed for the six PC map previews).' % need)
        if not pcv5 and retail and (s.get('stages',{}).get('bake',True) or any(n in PC_NAMES for n in s.get('maps',[]))):
            target=ROOT/'assets-local/pc-normalized'
            normalization=dict(source=str(Path(pc)),output=str(target),maps=[n for n in PC_NAMES if n in retail])
            for n,row in retail.items():
                maps[n]=dict(path=str(target/'maps'/(n+'.map')),status='ok',origin='PC retail (conversion required)',bytes=row['bytes'],needs_prepare=True,source=row['source'])
            for tool in ('extract','convert','refactor','bludgeon','edit','sound','build'):
                if not s.get('invader_tools') or not (Path(s['invader_tools'])/('invader-'+tool+'.exe')).is_file():
                    errors.append('Retail PC conversion needs Invader tools (missing invader-'+tool+'.exe).')
            if not s.get('ffmpeg') or not Path(s['ffmpeg']).is_file():errors.append('Retail PC conversion needs FFmpeg.')
            for filename in ('bitmaps.map','sounds.map'):
                if not (Path(pc)/filename).is_file():errors.append('Retail PC conversion needs '+filename+'.')
    hek = s.get('pc_hek_tags')
    if hek and not Path(hek).is_dir():
        warnings.append('The PC HEK tags folder does not exist.')
    defs = s.get('invader_definitions')
    if not defs or not (Path(defs) / 'bitmap.json').is_file():
        errors.append('Choose the Invader tag definition folder (invader/src/tag/hek/definition, holds bitmap.json).')
    elif not (Path(defs).parents[3] / 'include' / 'invader' / 'hek' / 'fourcc.hpp').is_file():
        errors.append('The Invader definitions must sit in an Invader source checkout (include/invader/hek/fourcc.hpp not found).')
    stages = s.get('stages', {})
    if stages.get('bake',True):
        for name in ('dangercanyon','deathisland'):
            if maps.get(name,{}).get('status')!='ok':errors.append('The full weapon and vehicle bake needs normalized PC '+name+'.map.')
        if not s.get('blender') or not Path(s['blender']).is_file():
            errors.append('Choose Blender to regenerate vehicle meshes and far sprites.')
    campaign=s.get('pc_campaign_maps') or pc
    if stages.get('bake',True) or stages.get('audio',True):
        if not campaign or not (Path(campaign)/'a50.map').is_file():errors.append('Vehicle source assets need PC retail a50.map; set the campaign folder if it is separate.')
        for filename in ('bitmaps.map',):
            if not campaign or not (Path(campaign)/filename).is_file():errors.append('The campaign source folder needs shared '+filename+'.')
    if stages.get('audio',True):
        for filename in ('dangercanyon.map','sounds.map'):
            if not pc or not (Path(pc)/filename).is_file():errors.append('The multiplayer audio bake needs PC retail '+filename+'.')
        if not campaign or not (Path(campaign)/'sounds.map').is_file():errors.append('The campaign source folder needs shared sounds.map for vehicle audio.')
        if pc and (Path(pc)/'dangercanyon.map').is_file():
            try:mapcache.validate(Path(pc)/'dangercanyon.map','dangercanyon',versions=(7,))
            except (OSError,ValueError) as e:errors.append('PC multiplayer audio source: '+str(e))
    if campaign and (Path(campaign)/'a50.map').is_file():
        try:mapcache.validate(Path(campaign)/'a50.map','a50',versions=(7,),multiplayer=False)
        except (OSError,ValueError) as e:errors.append('PC campaign a50.map: '+str(e))
    if stages.get('make', True):
        if not s.get('make') or not Path(s['make']).is_file():
            errors.append('MSYS make not found; set its path (C:\\msys64\\usr\\bin\\make.exe).')
        dka = Path(os.environ.get('DEVKITARM', r'C:\msys64\opt\devkitpro\devkitARM'))
        if not (dka / 'bin' / 'arm-none-eabi-gcc.exe').is_file():
            errors.append('devkitARM not found at %s (set DEVKITARM).' % dka)
    preview_status(s, maps, warnings)
    available = [n for n, _, _ in mapcache.MULTIPLAYER if maps.get(n, {}).get('status') == 'ok']
    chosen = [m for m in s.get('maps', []) if m in available]
    unavailable=[m for m in s.get('maps',[]) if m not in available]
    if selection and unavailable:errors.append('Selected maps are unavailable: '+', '.join(unavailable))
    if selection and stages.get('bake',True):
        missing_previews=[m for m in chosen if maps[m].get('preview')!='ok']
        if missing_previews:errors.append('Selected maps need their source menu previews: '+', '.join(missing_previews))
    if selection and not chosen:
        errors.append('Choose at least one available map.')
    if selection and s.get('rom_map') not in chosen:
        errors.append('The ROM map must be one of the chosen maps.')
    if s.get('sd_copy'):
        sd = s.get('sd_folder')
        if not sd or not Path(sd).is_dir():
            errors.append('The SD copy folder does not exist.')
    reference=None
    if s.get('reference_build'):
        folder=Path(s['reference_build']).resolve()
        roms=list(folder.glob('*.gba'));elfs=list(folder.glob('*.elf'))
        if folder==ROOT/'build' or len(roms)!=1 or len(elfs)!=1:
            errors.append('Choose a separate tested-build folder containing exactly one .gba and one .elf file.')
        elif not stages.get('make',True):
            errors.append('Tested-build comparison requires the Build ROM stage.')
        else:
            reference=dict(folder=str(folder),files=[str(roms[0]),str(elfs[0])])
    extra = [str(Path(pc) / n) for n in ('ui.map', 'bitmaps.map') if pc and (Path(pc) / n).is_file()]
    for folder,filenames in ((pc,('dangercanyon.map','sounds.map','bitmaps.map')),(campaign,('a50.map','sounds.map','bitmaps.map'))):
        for filename in filenames:
            if folder and (Path(folder)/filename).is_file():extra.append(str(Path(folder)/filename))
    extra += [row['source'] for row in maps.values() if row.get('needs_prepare')]
    return dict(ok=not errors, errors=errors, warnings=warnings, maps=maps, available=available, extra_sources=extra,normalization=normalization,source_folders=resolved,reference_build=reference)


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
        self.stop_process()

    def stop_process(self):
        """Stop only this installer's child tree, also after a pipe failure."""
        p = self.proc
        if p and p.poll() is None:
            if os.name=='nt':subprocess.run(['taskkill','/PID',str(p.pid),'/T','/F'],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL,creationflags=getattr(subprocess,'CREATE_NO_WINDOW',0))
            else:p.terminate()

    def check(self):
        if self._cancel.is_set():
            raise Cancelled()


def tool_env(s,report=None):
    s=dict(s);s.update(report.get('source_folders',{}) if report else source_folders(s))
    env = dict(os.environ)
    env['PYTHONDONTWRITEBYTECODE'] = '1'
    env['PYTHONUNBUFFERED'] = '1'
    env['PYTHONIOENCODING'] = 'utf-8'
    env['HCE_GBA_MUSIC_SOURCE'] = 'cache'
    env['HCE_GBA_REQUIRE_BAKED'] = '1'
    env['HCE_GBA_INSTALLER_CONFIG'] = str(SETTINGS)
    for key, var in (('xbox_maps', 'HCE_GBA_XBOX_MAPS'), ('pc_v5_maps', 'HCE_GBA_PC_V5_MAPS'),
                     ('pc_maps', 'HCE_GBA_PC_MAPS'), ('pc_hek_tags', 'HCE_GBA_PC_HEK_TAGS'),
                     ('pc_campaign_maps', 'HCE_GBA_PC_CAMPAIGN_MAPS'),
                     ('invader_definitions', 'HCE_GBA_INVADER_DEFS')):
        if s.get(key):
            env[var] = str(Path(s[key]))
        else:
            env.pop(var, None)
    if report and report.get('normalization'):
        env['HCE_GBA_PC_V5_MAPS']=str(Path(report['normalization']['output'])/'maps')
    return env


def run(ctx, args, env, label):
    ctx.check()
    ctx.log('$ ' + ' '.join(str(a) for a in args))
    ctx.proc = subprocess.Popen([str(a) for a in args], cwd=str(ROOT), env=env, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True, encoding='utf-8', errors='replace',
                                creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
    if ctx._cancel.is_set():
        ctx.cancel()  # cancellation may arrive between the initial check and Popen
    # A reader thread keeps log streaming responsive while the main worker emits
    # bounded activity updates even when Blender is silently processing a tier.
    output = queue.Queue()
    read_errors = []
    def read_output():
        try:
            for line in ctx.proc.stdout:
                output.put(line.rstrip())
        except Exception as error:
            read_errors.append(error)
            ctx.stop_process()
        finally:
            output.put(None)
    reader = threading.Thread(target=read_output, daemon=True)
    started = last_output = last_activity = time.monotonic()
    activity = next((Path(str(a)).name for a in args if str(a).endswith('.py')), Path(str(args[0])).name)
    reader.start()
    while True:
        try:
            line = output.get(timeout=2.0)
            if line is None:
                break
            ctx.log(line)
            last_output = time.monotonic()
            if line.startswith(('Vehicle stage:', 'Vehicle completed:', 'Vehicle cache hit:', 'Vehicle cache miss:')):
                activity = line[:180]
        except queue.Empty:
            pass
        now = time.monotonic()
        if now-last_activity >= 2.0:
            ctx.emit('activity', label=label, tool=activity, elapsed=round(now-started, 1),
                     quiet=round(now-last_output, 1))
            last_activity = now
    rc = ctx.proc.wait()
    reader.join()
    ctx.proc.stdout.close()
    ctx.proc = None
    elapsed = round(time.monotonic()-started, 3)
    ctx.emit('tool_timing', command=list(map(str,args)), label=label, seconds=elapsed, exit_code=rc)
    ctx.log('Tool finished in %.2f seconds (exit %d).' % (elapsed, rc))
    ctx.check()
    if read_errors:
        raise StepFailed('%s output could not be read: %s' % (label, read_errors[0]))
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
        if m.get('path') and m['status'] == 'ok' and not m.get('needs_prepare'):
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
    if report.get('normalization'):
        n=report['normalization']
        out.append(('prepare','Prepare private PC converter inputs',[[py,'-B','tools/prepare_pc_maps.py',
            '--source',n['source'],'--tools',s['invader_tools'],'--definitions',s['invader_definitions'],
            '--ffmpeg',s['ffmpeg'],'--out',n['output'],'--maps',*n['maps']]]))
    if st.get('bake', True):
        # Validate the actual metadata and weapon bindings before hours of model
        # processing. These source-only checks are cheap and safe to repeat.
        out.append(('preflight','Check source vehicle metadata and combat bindings',[
            [py,'-B','tools/source_vehicle_metadata.py','--check-only'],
            [py,'-B','tools/source_vehicle_metadata.py'],
            [py,'-B','tools/bake_vehicle_combat.py']]))
    if st.get('extract', True):
        out.append(('extract', 'Extract maps', [[py, '-B', 'tools/extract/extract_map.py', m, '--cache', cache_for(m, report)] for m in maps]))
    if st.get('bake', True):
        cmds = [[py, '-B', 'tools/bake/bake_all.py', '--no-check'],[py,'-B','tools/bake_palette_basis.py'],[py,'-B','tools/bake_reload.py'],[py,'-B','tools/finalize_player_palette.py'],[py,'-B','tools/bake_player_directions.py'],[py,'-B','tools/bake_needler_world.py','--baked','assets-local/baked','--out','assets-local/baked'],[py,'-B','tools/bake_pickup_bounds.py']]
        cmds += [[py, '-B', 'tools/extract/bake_map_world.py', m, '--cache', cache_for(m, report)] for m in maps if m != 'beavercreek']
        # Missing sky models receive the source fog colour and owned ring plate.
        cmds += [[py, '-B', 'tools/bake/bake_sky.py', m] for m in maps if m != 'beavercreek']
        cmds.append([py, '-B', 'tools/bake/bake_map_cards.py'])
        cmds.append([py,'-B','tools/bake/bake_vehicle_pipeline.py','--phase','prepare','--blender',s['blender'],'--maps',*rom_maps(s,maps)])
        cmds.append([py,'-B','tools/pack_vehicle_library.py','--blender',s['blender']])
        cmds.append([py,'-B','tools/bake/check_baked.py'])
        out.append(('bake', 'Bake source player cycles, pickups, vehicles, HUD and world art', cmds))
    if st.get('audio', True):
        out.append(('audio', 'Bake audio and menu music', [[py,'-B','tools/bake/audio/check_decoder.py'],
                                                           [py, '-B', 'tools/bake/audio/bake_audio.py'],
                                                           [py,'-B','tools/bake/audio/check_audio.py'],
                                                           [py, '-B', 'tools/cook_music.py', '--source', 'cache']]))
    if st.get('cook', True):
        # Each map cooks to build/gen/maps/<map>/ (the large maps' PVS takes minutes);
        # make then packs them all into one ROM (tools/pack_maps.py).
        commands=[[py,'-B','-W','ignore','tools/cook_map.py',m] for m in rom_maps(s,maps)]
        commands.append([py,'-B','tools/cook_vehicle_combat.py'])
        if st.get('bake',True):commands.append([py,'-B','tools/bake/bake_vehicle_pipeline.py','--phase','audit','--blender',s['blender'],'--maps',*rom_maps(s,maps)])
        out.append(('cook', 'Cook maps and audit vehicle fidelity',commands))
    if st.get('make', True):
        # The world tables and music were just cooked from the user's caches, so they
        # are newer than the Makefile's prerequisites. 'python' resolves to this
        # interpreter through PATH (the Makefile's PY ?= python is unquoted).
        order=rom_maps(s,maps)
        out.append(('make','Build and verify the ROM',[
            [py,'-B','tools/verify_install_outputs.py','--phase','prepared','--maps',*order],
            [s['make'],'MAPS='+' '.join(order)],
            [py,'-B','tools/verify_install_outputs.py','--phase','built','--maps',*order]]))
        if report.get('reference_build'):
            out.append(('verify','Compare installed ROM with the tested build',[[py,'-B','tools/verify_install_parity.py',
                '--reference',report['reference_build']['folder'],'--candidate',str(ROOT/'build'),
                '--allow-header-title','--report',str(ROOT/'build/gen/install-parity.json')]]))
    return out


def build(s, ctx):
    """Run the pipeline. Returns dict(rom, sha256, seconds, sd=...)."""
    t0 = time.time()
    report = validate(s)
    if not report['ok']:
        raise StepFailed('; '.join(report['errors']))
    save_settings(s)
    before = snapshot(report)
    reference_hashes={p:sha256(p) for p in report.get('reference_build',{}).get('files',[])} if report.get('reference_build') else {}
    env = tool_env(s,report)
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
            raise StepFailed('A source cache changed during the build; delivery stopped. Run again with stable source files.')
        if any(not Path(p).is_file() or sha256(p)!=digest for p,digest in reference_hashes.items()):
            raise StepFailed('The tested reference build changed during installation; completion and delivery stopped.')
    result = dict(seconds=round(time.time() - t0))
    if s.get('stages', {}).get('make', True) and ROM.is_file():
        result.update(rom=str(ROM), sha256=sha256(ROM), bytes=ROM.stat().st_size)
        if reference_hashes:
            parity_path=ROOT/'build/gen/install-parity.json'
            parity=json.loads(parity_path.read_text())
            trusted_rom=next(digest for path,digest in reference_hashes.items() if Path(path).suffix.lower()=='.gba')
            if (not parity.get('ok') or parity.get('candidate',{}).get('rom_sha256')!=result['sha256'] or
                parity.get('reference',{}).get('rom_sha256')!=trusted_rom):
                raise StepFailed('The installed ROM does not match the tested build; completion and delivery stopped.')
            result['reference_verification']=dict(report=str(parity_path),reference_sha256=parity['reference']['rom_sha256'],header_title_exception=True)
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
    """Copy to a new filename; preserve existing files and verify the readback."""
    ctx.check()
    stamp = (now or datetime.datetime.now()).strftime('%Y%m%d-%H%M%S')
    folder = Path(folder).resolve(strict=True)
    if not folder.is_dir():raise StepFailed('SD destination is not a folder')
    device=folder.stat().st_dev
    want = sha256(rom)
    preserved=[str(p) for p in folder.glob(ROM_PREFIX+'*.gba')]
    base=ROM_PREFIX+stamp+'-'+want[:8];dest=folder/(base+'.gba');index=1
    while dest.exists():dest=folder/(base+'-'+str(index)+'.gba');index+=1
    temporary=tempfile.NamedTemporaryFile(prefix='.'+base+'-',suffix='.tmp',dir=folder,delete=False)
    tmp=Path(temporary.name).resolve()
    try:
        if tmp.parent!=folder or dest.resolve().parent!=folder:raise StepFailed('Copy paths left the chosen folder')
        with temporary as output,Path(rom).open('rb') as source:
            shutil.copyfileobj(source,output,1<<20);output.flush();os.fsync(output.fileno())
        ctx.check()
        got=sha256(tmp)
        if got!=want:raise StepFailed('SD copy verification failed (read back '+got[:12]+', expected '+want[:12]+')')
        if folder.stat().st_dev!=device:raise StepFailed('The destination volume changed during copying')
        if dest.exists():raise StepFailed('Destination filename became occupied; existing file preserved')
        ctx.check()
        tmp.rename(dest)
        if sha256(dest)!=want:raise StepFailed('SD copy verification failed after rename')
    finally:
        temporary.close()
        if tmp.exists() and tmp.parent==folder and folder.stat().st_dev==device:tmp.unlink()
    ctx.log('copied %s (sha256 %s..., read back OK)' % (dest, want[:12]))
    return dict(path=str(dest),sha256=want,moved=[],preserved=preserved,volume_id=device)


def open_folder(path):
    p = Path(path)
    os.startfile(str(p if p.is_dir() else p.parent))

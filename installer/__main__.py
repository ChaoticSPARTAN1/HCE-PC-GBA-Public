"""HCE+PC GBA owned-media installer.

    python -m installer                      # GUI wizard
    python -m installer --xbox-maps <drive>:\\backup\\maps [--pc-v5-maps ...] [--pc-maps ...] [--pc-hek-tags ...]
                        [--definitions ...] [--maps beavercreek,bloodgulch|all] [--rom-map beavercreek]
                        [--skip extract,bake,audio,cook,make] [--sd-folder "<drive>:\\GBASYS\\games\\GBA\\4 Homebrew"]
                        (--validate | --plan | --build)

Settings persist in assets-local/installer.json (ignored). Options given here
override and are saved on --build.
"""
import argparse
import json
import sys
from pathlib import Path

if __package__ in (None, ''):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
    __package__ = 'installer'
from installer import core  # noqa: E402


def apply_args(s, a):
    for key, value in (('xbox_maps', a.xbox_maps), ('pc_v5_maps', a.pc_v5_maps), ('pc_maps', a.pc_maps),
                       ('pc_hek_tags', a.pc_hek_tags), ('pc_campaign_maps',a.pc_campaign_maps),
                       ('invader_definitions', a.definitions), ('invader_tools',a.invader_tools), ('ffmpeg',a.ffmpeg), ('make', a.make), ('blender',a.blender), ('reference_build',a.reference_build)):
        if value is not None:
            s[key] = str(Path(value)) if value else ''
    if a.maps:
        s['maps'] = [n for n, _, _ in core.mapcache.MULTIPLAYER] if a.maps == 'all' else [m.strip() for m in a.maps.split(',') if m.strip()]
    if a.rom_map:
        s['rom_map'] = a.rom_map
    if a.skip is not None:
        skip = {x.strip() for x in a.skip.split(',') if x.strip()}
        s['stages'] = {k: k not in skip for k in ('extract', 'bake', 'audio', 'cook', 'make')}
    if a.sd_folder is not None:
        s['sd_folder'] = a.sd_folder
        s['sd_copy'] = bool(a.sd_folder)
    return s


def cli(a):
    s = apply_args(core.load_settings(), a)
    report = core.validate(s)
    for name, m in report['maps'].items():
        line = '  %-15s %-6s %s' % (name, m['origin'], m['status'])
        if 'preview' in m:
            line = '%-40s preview: %s (%s)' % (line, m['preview'], m['preview_source'])
        print(line)
    for w in report['warnings']:
        print('warning:', w)
    for e in report['errors']:
        print('error:', e)
    if a.validate:
        return 0 if report['ok'] else 2
    if not report['ok']:
        return 2
    if a.plan:
        for key, label, cmds in core.steps(s, report):
            print('== %s' % label)
            for c in cmds:
                print('   ' + ' '.join(str(x) for x in c))
        return 0
    ctx = core.Context(emit=lambda kind, d: print(d['text']) if kind == 'log' else
                       print('== %s: %s' % (d['label'], d['state'])) if kind == 'step' else None)
    try:
        result = core.build(s, ctx)
    except core.StepFailed as e:
        print('FAILED:', e)
        return 1
    except KeyboardInterrupt:
        ctx.cancel()
        return 130
    print(json.dumps(result, indent=2))
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(prog='python -m installer', description='Build the HCE+PC GBA ROM from your own backups.')
    ap.add_argument('--xbox-maps')
    ap.add_argument('--pc-v5-maps')
    ap.add_argument('--pc-campaign-maps',help='a50.map and shared resources, when separate from the retail PC maps folder')
    ap.add_argument('--pc-maps', help='retail PC v7 maps and shared resources for multiplayer audio and map previews')
    ap.add_argument('--pc-hek-tags', help='extracted PC HEK tags folder (optional fallback for the six PC map previews)')
    ap.add_argument('--definitions', help='Invader tag definition folder')
    ap.add_argument('--invader-tools',help='folder containing Invader executables for automatic retail PC conversion')
    ap.add_argument('--ffmpeg',help='FFmpeg executable for retail PC converter audio')
    ap.add_argument('--make', help='MSYS make.exe')
    ap.add_argument('--blender',help='Blender executable for vehicle bakes')
    ap.add_argument('--reference-build',help='Tested-build folder with one .gba and .elf; comparison stops completion and SD copying on any difference except cartridge title/checksum')
    ap.add_argument('--maps', help='comma list or "all"')
    ap.add_argument('--rom-map')
    ap.add_argument('--skip', help='stages to skip: extract,bake,audio,cook,make')
    ap.add_argument('--sd-folder', help='opt-in: copy to a new verified filename here; preserve existing builds')
    g = ap.add_mutually_exclusive_group()
    g.add_argument('--validate', action='store_true')
    g.add_argument('--plan', action='store_true', help='print the commands without running them')
    g.add_argument('--build', action='store_true')
    a = ap.parse_args(argv)
    if not (a.validate or a.plan or a.build):
        if any(v for k, v in vars(a).items() if k not in ('validate', 'plan', 'build')):
            ap.error('pass --validate, --plan or --build')
        from installer import app
        return app.main()
    return cli(a)


if __name__ == '__main__':
    sys.exit(main())

"""Verify the baked GBA sound set: format, rate, durations, budget, manifest.

    python -B tools/bake/audio/check_audio.py [--dir assets-local/baked/audio]

Exit status 0 when every check passes; each failure is printed.
"""
import argparse
import json
import sys
import wave
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import events  # noqa: E402

ROOT = HERE.parents[2]
RATE = 13379
BUDGET = 1400 * 1024
LOOP_LIMIT = {}                    # loopable cues stay <= 0.8 s
LOOP_LIMIT_DEFAULT = 0.8
CHAIN_EDGE_LSB = 2                 # chained ambience: head/tail samples are ramped to (near) zero
CHAIN_PAIR_SEAM_LSB = 4            # ... so any end -> any start step stays tiny
# per-class maximum seconds (the contract's hard limits)
LIMITS = {'fire': 0.8, 'explosion': 1.6, 'announcer': 2.0, 'reload': 1.5, 'impact': 1.0,
          'foley': 1.5, 'feedback': 1.6, 'ui': 1.5, 'menu': 1.0, 'ambient': 7.0}
CONTRACT = [row[0] for row in events.EVENTS]


def check(folder):
    problems = []
    manifest_path = folder / 'manifest.json'
    if not manifest_path.is_file():
        return ['manifest.json missing']
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest.get('rate') != RATE or manifest.get('bits') != 8 or manifest.get('channels') != 1:
        problems.append('manifest format is not 13379 Hz / 8-bit / mono')
    entries = manifest.get('events', {})
    missing = manifest.get('missing', {})
    for name in CONTRACT:
        if name not in entries and name not in missing:
            problems.append('contract event %s is neither baked nor listed missing' % name)
    for name in missing:
        if name in entries:
            problems.append('%s is both baked and listed missing' % name)
    total = 0
    for name, r in entries.items():
        path = folder / r['file']
        if not path.is_file():
            problems.append('%s: file %s missing' % (name, r['file']))
            continue
        alias = r.get('alias_of')
        if alias:
            target = entries.get(alias)
            if target is None or target.get('alias_of') or target['file'] != r['file']:
                problems.append('%s: alias of %s does not resolve to a baked file' % (name, alias))
            continue       # the file is checked and counted under its own event
        size = path.stat().st_size
        total += size
        if r.get('chain'):
            if abs(r.get('head_lsb', 99)) > CHAIN_EDGE_LSB or abs(r.get('tail_lsb', 99)) > CHAIN_EDGE_LSB:
                problems.append('%s: chain edges not ramped (head %.1f, tail %.1f LSB)' % (name, r.get('head_lsb', 99), r.get('tail_lsb', 99)))
            if r.get('trimmed_lead_seconds') or r.get('trimmed_tail_seconds') or r.get('cut_at_seconds'):
                problems.append('%s: chained permutation was trimmed or cut' % name)
        if r.get('loop'):
            loop_limit = LOOP_LIMIT.get(r.get('loudness_class'), LOOP_LIMIT_DEFAULT)
            if r['seconds'] > loop_limit + 0.5 / RATE:
                problems.append('%s: loop %.3f s exceeds %.2f s' % (name, r['seconds'], loop_limit))
            if r.get('loop_start_sample') != 0 or r.get('loop_end_sample') != r['samples']:
                problems.append('%s: loop points are not the whole file' % name)
            seam, step = r.get('loop_seam_lsb', 999), r.get('loop_mean_step_lsb', 0)
            if seam > max(8, 2 * step):       # a seam no bigger than the loop's own slope is not a click
                problems.append('%s: loop seam step %.1f LSB (mean step %.1f)' % (name, seam, step))
        if size != r['bytes']:
            problems.append('%s: size %d != manifest %d' % (name, size, r['bytes']))
        try:
            with wave.open(str(path), 'rb') as w:
                if w.getnchannels() != 1:
                    problems.append('%s: %d channels' % (name, w.getnchannels()))
                if w.getsampwidth() != 1:
                    problems.append('%s: %d bytes per sample' % (name, w.getsampwidth()))
                if w.getframerate() != RATE:
                    problems.append('%s: rate %d' % (name, w.getframerate()))
                if w.getcomptype() != 'NONE':
                    problems.append('%s: compressed' % name)
                frames = w.getnframes()
                seconds = frames / RATE
                if frames != r['samples']:
                    problems.append('%s: %d frames != manifest %d' % (name, frames, r['samples']))
                if frames == 0:
                    problems.append('%s: empty' % name)
                raw = w.readframes(frames)
                if raw and max(raw) == min(raw):
                    problems.append('%s: silent' % name)
        except wave.Error as e:
            problems.append('%s: not a valid WAV (%s)' % (name, e))
            continue
        klass = r.get('loudness_class')
        limit = LIMITS.get(klass)
        if limit is None:
            problems.append('%s: unknown class %r' % (name, klass))
        elif seconds > limit + 0.5 / RATE:
            problems.append('%s: %.3f s exceeds %s limit %.2f s' % (name, seconds, klass, limit))
        if r.get('clipped_samples', 0) > 0:
            problems.append('%s: %d clipped samples' % (name, r['clipped_samples']))
        if klass != 'menu' and r.get('peak_dbfs', -99) < -12:
            problems.append('%s: peak %.1f dBFS is unexpectedly quiet' % (name, r['peak_dbfs']))
    stray = sorted(p.name for p in folder.glob('*.wav') if p.name not in {r['file'] for r in entries.values()})
    if stray:
        problems.append('stray WAVs not in manifest: %s' % ', '.join(stray))
    if total != manifest.get('total_bytes'):
        problems.append('total %d != manifest total %s' % (total, manifest.get('total_bytes')))
    if total > BUDGET:
        problems.append('total %d bytes exceeds %d budget' % (total, BUDGET))
    if not (folder / 'preview.html').is_file():
        problems.append('preview.html missing')
    ambient_path = folder / 'ambient.json'
    if not ambient_path.is_file():
        problems.append('ambient.json missing')
    else:
        amb = json.loads(ambient_path.read_text(encoding='utf-8'))
        sounds = amb.get('sounds', {})
        for key, s in sounds.items():
            if s.get('play') != 'shuffle_no_repeat':
                problems.append('ambient sound %r: play mode is %r' % (key, s.get('play')))
            perms = s.get('permutations', [])
            if len(perms) < 2:
                problems.append('ambient sound %r: fewer than 2 permutations' % key)
            for p in perms:
                r = entries.get(p.get('event'))
                if r is None or not r.get('chain') or r['file'] != p.get('file') or r['samples'] != p.get('samples'):
                    problems.append('ambient sound %r: permutation %r does not match a baked chained event' % (key, p.get('event')))
            if len({p.get('permutation') for p in perms}) != len(perms):
                problems.append('ambient sound %r: duplicate permutation indices' % key)
            expected = len(perms) ** 2
            if len(s.get('pair_seams_lsb', {})) != expected:
                problems.append('ambient sound %r: %d pair seams listed, expected %d' % (key, len(s.get('pair_seams_lsb', {})), expected))
            worst = s.get('worst_pair_seam_lsb')
            if worst is None or worst > CHAIN_PAIR_SEAM_LSB:
                problems.append('ambient sound %r: worst pair seam %s LSB exceeds %d' % (key, worst, CHAIN_PAIR_SEAM_LSB))
        for e in amb.get('emitters', []):
            if e.get('skipped'):
                continue
            if e.get('sound') not in sounds:
                problems.append('ambient emitter %d: sound %r is not a baked sound group' % (e.get('index'), e.get('sound')))
            if not (isinstance(e.get('position'), list) and len(e['position']) == 3):
                problems.append('ambient emitter %d: no position' % e.get('index'))
            if not (e.get('max_distance') or 0) > 0 or e.get('gain') is None:
                problems.append('ambient emitter %d: missing distance/gain' % e.get('index'))
        for b in amb.get('background_sounds', []):
            if b.get('loop_tag') and b.get('sound') not in sounds:
                problems.append('ambient background %r: sound %r is not a baked sound group' % (b.get('name'), b.get('sound')))
        for cl in amb.get('clusters', []):
            if not 0 <= cl['background_sound'] < max(1, len(amb.get('background_sounds', []))) and cl['background_sound'] != -1:
                problems.append('cluster background sound index out of range')
        if len(amb.get('emitters', [])) == 0:
            problems.append('ambient.json lists no emitters')
    print('%d events checked, %d missing listed, %d bytes (%.1f KB of %d KB)' % (
        len(entries), len(missing), total, total / 1024, BUDGET // 1024))
    return problems


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--dir', type=Path, default=ROOT / 'assets-local' / 'baked' / 'audio')
    args = ap.parse_args()
    problems = check(args.dir.resolve())
    for p in problems:
        print('FAIL', p)
    print('OK' if not problems else '%d problem(s)' % len(problems))
    return 1 if problems else 0


if __name__ == '__main__':
    sys.exit(main())

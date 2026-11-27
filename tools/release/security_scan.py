"""Release security/privacy scan for a staged source tree.

    python -I security_scan.py --root TREE [--patterns FILE] [--json OUT] [--quiet]

Fails (exit 1) on any finding. Findings name the file, line and category but
never print the matched text, so a report is safe to keep or share.

Categories
  personal      user-profile paths, e-mail addresses other than the project's
                noreply identity, identity patterns from a local patterns file
  local-path    absolute drive paths outside the allowlisted tool locations
  credential    tokens, keys, private keys, credential files, secret assignments
  aimeta        wording that names coding helpers, model vendors, work-log or
                session metadata
  internal      internal work-log/status document names and private-folder paths
  binary        any binary content or binary/media file type
  retail        retail-derived content signatures (cache headers, audio, mesh
                blobs, game file types, large numeric tables, embedded data)
  generated     files whose header marks them as generated output

Identity-specific patterns (a name, a local account name, a personal e-mail)
are never written into this file. Supply them from a local, untracked file:
one regular expression per line, '#' comments allowed. The file is looked up
in --patterns, $HCE_PRIVACY_PATTERNS, <root>/.privacy-patterns.local, then
the local git config value hce.privacyPattern (one pattern per entry) of --root or
--patterns-repo.
"""
import argparse
import codecs
import hashlib
import json
import os
import re
import sys
from pathlib import Path


def r13(text):
    """Decode a rot13-stored pattern (keeps word lists from matching this file)."""
    return codecs.decode(text, 'rot13')


def w(*parts):
    """Join word fragments, so this file never matches its own patterns."""
    return ''.join(parts)


SKIP_DIRS = {'.git'}
MAX_TEXT_BYTES = 1_000_000

# ---------------------------------------------------------------- personal
PROFILE_PATH = re.compile(w(r'(?i)\b[a-z]:[\\/]+', r'(?:users|documents and settings)[\\/]+', r'(?!public\b|default\b)[^\s\\/"\'<>]+'))
UNIX_HOME = re.compile(w(r'(?<![\w.])/', r'(?:home|Users)/', r'(?!runner\b|user\b|<)[A-Za-z0-9][\w.-]*'))
EMAIL = re.compile(r'[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}')
EMAIL_ALLOW = {w('7498313+ChaoticSPARTAN1', '@users.noreply.github.com')}
EMAIL_ALLOW_DOMAINS = ('example.com', 'example.org', 'example.net')

# --------------------------------------------------------------- local-path
DRIVE_PATH = re.compile(r'(?<![\w%$])[A-Za-z]:[\\/]{1,2}[^\s"\'<>|*?]*')
DRIVE_ALLOW = re.compile(r'(?i)^c:[\\/]{1,2}(?:msys64|devkitpro|program files)(?:[\\/]|$)')
INTERNAL_PROJECT_DIR = re.compile(r'(?i)\b' + r13('pynhqrcebwrpgf') + r'\b')

# --------------------------------------------------------------- credential
SECRETS = [re.compile(p) for p in (
    w('gh[pousr]_', '[A-Za-z0-9]{36}'),
    w('github_pat_', '[A-Za-z0-9_]{40,}'),
    w('AK', 'IA[0-9A-Z]{16}'),
    w('-----BEGIN ', '[A-Z ]*PRIVATE KEY-----'),
    w('xox', '[baprs]-[A-Za-z0-9-]{10,}'),
    w('sk-', '(?:ant-|proj-)?[A-Za-z0-9_-]{30,}'),
    w('AI', 'za[0-9A-Za-z_-]{35}'),
    w('glpat-', '[A-Za-z0-9_-]{20}'),
    w(r'(?i)\b(?:pass', r'word|passwd|secret|api[_-]?key|auth[_-]?token|access[_-]?token)\b\s*[:=]\s*["\'][^"\'\s]{8,}["\']'),
)]
CREDENTIAL_NAMES = re.compile(w(r'(?i)(^|/)(\.env(\..*)?|\.netrc|\.git-cred', r'entials|id_(rsa|dsa|ecdsa|ed25519)(\.pub)?|',
                                r'.*\.(pem|key|p12|pfx|keystore|jks)|credentials(\.json)?|auth\.json|token(s)?\.(txt|json)|',
                                r'.*\.local\.txt|\.privacy-patterns\.local)$'))

# ------------------------------------------------------------------- aimeta
HELPER_WORDS = re.compile(r'(?i)\b(?:' + r13('pynhqr|pbqrk|naguebcvp|bcranv|pungtcg|tcg-?[345]|pbcvybg|trzvav|yynzn|snoyr|fhontragf?|unaq-?bssf?|yyzf?|ynathntr zbqryf?|nv[ -](?:nffvfgnag|ntrag|zbqry|trarengrq|gbby)f?|nffvfgnagf?|pb-nhguberq-ol|cebzcgf?') + r')\b')
AGENT_WORD = re.compile(w(r'(?i)(?<!user-)\b', 'agen', r'ts?\b'))
LANE_WORD = re.compile(w(r'(?i)\b', 'la', r'nes?\b'))
SPATIAL_WORD_FILES = {
    # Reviewed physical firing corridors and geometry locals, not work metadata.
    # Only these exact reviewed LF-normalized content revisions are exempt from the spatial pattern.
    'tools/vehicle_spawn_layout.py': frozenset({
        'b58765cc3acd58580e1675dee698785cc65bbd978c2218b6837fab07cde96ec5',
        '395e237526f3825904685f615e3e4fcc87a94c05e196e8273a560be36e683036',
    }),
}
SESSION_ID = re.compile(r'\b[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}\b')

# ----------------------------------------------------------------- internal
INTERNAL_NAMES = re.compile(w(r'(?i)(?:\b', 'hand', r'off[\w-]*\.md|\b', 'agen', r'ts\.md|\b', 'cla', r'ude\.md|',
                              r'\bport-plan\.md|\bpreparation-status\.json|\bquick-battle-hello-world\.md|',
                              r'\bbake-round-\d|\bquick-battle-results\.md|\brelease-readiness\.md|',
                              r'\bgithub-release-plan\.md|\b[\w-]*-status\.md|\.github-account\.local)'))
PRIVATE_SUBPATH = re.compile(w(r'\bpriv', r'ate[\\/][\w.-]{2,}'))
INTERNAL_FILE = re.compile(w(r'(?i)(^|/)(', 'hand', r'off[^/]*|', 'agen', r'ts\.md|', 'cla', r'ude\.md|',
                             r'[^/]*-status\.(md|json)|port-plan\.md|preparation-status\.json)$'))

# ------------------------------------------------------------------- retail
BINARY_EXT = {'.png', '.gif', '.jpg', '.jpeg', '.bmp', '.ico', '.webp', '.tga', '.dds', '.tif', '.tiff', '.psd',
              '.wav', '.pcm', '.brr', '.adpcm', '.xma', '.ogg', '.mp3', '.flac', '.aif', '.aiff',
              '.map', '.iso', '.xiso', '.xbe', '.rvz', '.gba', '.sav', '.srm', '.state', '.sfc', '.smc', '.nes',
              '.bin', '.elf', '.o', '.obj', '.a', '.lib', '.exe', '.dll', '.so', '.dylib', '.pyc', '.pyo',
              '.zip', '.7z', '.rar', '.gz', '.tgz', '.xz', '.bz2', '.tar', '.cab', '.msi',
              '.mp4', '.mkv', '.avi', '.mov', '.webm', '.pkl', '.npz', '.npy', '.dat', '.sqlite', '.db'}
MAGIC = [(b'daeh', 'game cache header'), (b'RIFF', 'RIFF audio/media'), (b'HCEMESH1', 'extracted mesh blob'),
         (b'HFXMESH1', 'extracted mesh blob'), (b'\x7fELF', 'ELF binary'), (b'MZ', 'executable'),
         (b'PK\x03\x04', 'archive'), (b'\x89PNG', 'image')]
SOURCE_EXT = {'.c', '.h', '.cpp', '.hpp', '.inc', '.s', '.S', '.py'}
ARRAY_LIMIT = 4096
NUM = re.compile(rb'(?<![\w.])-?(?:0x[0-9a-fA-F]+|\d+(?:\.\d*)?(?:[eE][-+]?\d+)?)[uUlLfF]*(?![\w.])')
LONG_BLOB = re.compile(rb'[A-Za-z0-9+/=]{2000,}|(?:\\x[0-9a-fA-F]{2}){400,}|[0-9a-fA-F]{2000,}')
GENERATED_HDR = re.compile(r'(?i)auto-?generated|generated by|do not edit')


def biggest_initialiser(data):
    best, n = 0, len(data)
    for m in re.finditer(rb'(?:=\s*[\{\[\(])', data):
        open_c = data[m.end() - 1]
        close_c = {0x7b: 0x7d, 0x5b: 0x5d, 0x28: 0x29}[open_c]
        depth, i = 1, m.end()
        while i < n and depth:
            c = data[i]
            if c == open_c:
                depth += 1
            elif c == close_c:
                depth -= 1
            i += 1
        best = max(best, len(NUM.findall(data, m.end(), i)))
    return best


def git_patterns(root):
    """Identity patterns from local git config (hce.privacyPattern, multi-valued)."""
    import subprocess
    try:
        out = subprocess.run(['git', '-C', str(root), 'config', '--get-all', 'hce.privacyPattern'],
                             capture_output=True, text=True, encoding='utf-8')
    except OSError:
        return []
    return [line.strip() for line in out.stdout.splitlines() if line.strip()] if out.returncode == 0 else []


def load_patterns(root, explicit, repo=None):
    """Identity regexes from --patterns, $HCE_PRIVACY_PATTERNS, <root>/.privacy-patterns.local,
    then local git config (hce.privacyPattern). Returns (compiled list, source name)."""
    candidates = [explicit, os.environ.get('HCE_PRIVACY_PATTERNS'), root / '.privacy-patterns.local']
    for c in candidates:
        if c and Path(c).is_file():
            pats = []
            for line in Path(c).read_text(encoding='utf-8').splitlines():
                line = line.strip()
                if line and not line.startswith('#'):
                    pats.append(re.compile(line, re.I))
            return pats, str(Path(c).name)
    pats = git_patterns(repo or root)
    if pats:
        return [re.compile(p, re.I) for p in pats], 'git config hce.privacyPattern'
    return [], None


def scan_text(rel, text, identity):
    found = []
    spatial_words = (rel in SPATIAL_WORD_FILES and
                     hashlib.sha256(text.replace('\r\n', '\n').encode('utf-8')).hexdigest() in SPATIAL_WORD_FILES[rel])
    for no, line in enumerate(text.splitlines(), 1):
        def hit(cat, detail):
            found.append((rel, no, cat, detail))
        if PROFILE_PATH.search(line) or UNIX_HOME.search(line):
            hit('personal', 'user-profile path')
        for m in EMAIL.finditer(line):
            addr = m.group(0)
            if addr in EMAIL_ALLOW or addr.lower().endswith(EMAIL_ALLOW_DOMAINS):
                continue
            hit('personal', 'e-mail address')
        if any(p.search(line) for p in identity):
            hit('personal', 'local identity pattern')
        for m in DRIVE_PATH.finditer(line):
            if not DRIVE_ALLOW.match(m.group(0)):
                hit('local-path', 'absolute drive path outside the tool allowlist')
                break
        if INTERNAL_PROJECT_DIR.search(line):
            hit('local-path', 'local project-folder name')
        if any(p.search(line) for p in SECRETS):
            hit('credential', 'token, key or secret assignment')
        if HELPER_WORDS.search(line):
            hit('aimeta', 'helper/model/session wording')
        if AGENT_WORD.search(line):
            hit('aimeta', w('ag', 'ent wording'))
        if LANE_WORD.search(line) and not spatial_words:
            hit('aimeta', w('work-la', 'ne wording'))
        if SESSION_ID.search(line):
            hit('aimeta', 'session/UUID identifier')
        if INTERNAL_NAMES.search(line):
            hit('internal', 'internal document name')
        if PRIVATE_SUBPATH.search(line):
            hit('internal', 'private-folder path')
    return found


def tracked_files(root):
    """Files Git tracks under root (what a push would carry)."""
    import subprocess
    out = subprocess.check_output(['git', '-C', str(root), 'ls-files', '-z'])
    return [root / p for p in out.decode('utf-8').split('\0') if p]


ORIGINAL_DOC_IMAGES = {'docs/controls-gba-sp.png', 'docs/controls-gba-taco.png', 'docs/link-multiplayer.png'}


def scan_file(rel, data, identity):
    """Every check for one file (path + content). Returns [(rel, line, category, detail)]."""
    findings = []
    ext = Path(rel).suffix.lower()
    size = len(data)
    head = data[:8192]
    if rel in ORIGINAL_DOC_IMAGES and head.startswith(b'\x89PNG\r\n\x1a\n') and size <= 160 * 1024:
        return findings
    if CREDENTIAL_NAMES.search(rel):
        findings.append((rel, 0, 'credential', 'credential-type file name'))
    if INTERNAL_FILE.search(rel):
        findings.append((rel, 0, 'internal', w('internal hand', 'off/status document')))
    if '__pycache__' in rel.split('/'):
        findings.append((rel, 0, 'binary', 'bytecode cache folder'))
    if ext in BINARY_EXT:
        findings.append((rel, 0, 'binary', 'binary/media/game file type %s' % ext))
    for magic, what in MAGIC:
        if head.startswith(magic):
            if magic == b'daeh' and not (size >= 2048 and data[2044:2048] == b'toof'):
                continue
            if magic == b'RIFF' and head[8:12] != b'WAVE':
                what = 'RIFF container'
            findings.append((rel, 0, 'retail' if magic in (b'daeh', b'RIFF', b'HCEMESH1', b'HFXMESH1') else 'binary', what))
    if b'\0' in head:
        findings.append((rel, 0, 'binary', 'binary content (NUL bytes)'))
        return findings
    if size > MAX_TEXT_BYTES:
        findings.append((rel, 0, 'retail', 'text file over %d bytes (embedded data?)' % MAX_TEXT_BYTES))
    if ext in SOURCE_EXT:
        if ext != '.py' and b'.inc' + b'bin' in data:
            findings.append((rel, 0, 'retail', w('.inc', 'bin of binary data')))
        n = biggest_initialiser(data)
        if n > ARRAY_LIMIT:
            findings.append((rel, 0, 'retail', 'generated data table (%d numeric literals)' % n))
    if LONG_BLOB.search(data):
        findings.append((rel, 0, 'retail', 'long encoded blob (base64/hex)'))
    text = data.decode('utf-8', 'replace')
    if ext not in ('.md', '.txt') and not rel.startswith('third_party/'):
        first = '\n'.join(text.splitlines()[:12])
        if GENERATED_HDR.search(first):
            findings.append((rel, 0, 'generated', 'header marks a generated file'))
    findings.extend(scan_text(rel, text, identity))
    return findings


def scan(root, identity, git=False):
    root = Path(root).resolve()
    findings, files = [], 0
    for path in sorted(tracked_files(root) if git else root.rglob('*')):
        rel = path.relative_to(root).as_posix()
        if any(part in SKIP_DIRS for part in rel.split('/')) or not path.is_file():
            continue
        files += 1
        findings.extend(scan_file(rel, path.read_bytes(), identity))
    return files, findings


def main(argv=None):
    ap = argparse.ArgumentParser(description='Release security/privacy scan (reports locations, never values).')
    ap.add_argument('--root', type=Path, default=Path.cwd())
    ap.add_argument('--patterns', help='local file of identity regexes (never commit it)')
    ap.add_argument('--json', type=Path, help='write the findings here as JSON')
    ap.add_argument('--quiet', action='store_true')
    ap.add_argument('--git', action='store_true', help='scan only the files Git tracks')
    ap.add_argument('--patterns-repo', type=Path, help='read hce.privacyPattern from the git config of this repository (default: --root)')
    a = ap.parse_args(argv)
    root = a.root.resolve()
    identity, source = load_patterns(root, a.patterns, a.patterns_repo)
    files, findings = scan(root, identity, a.git)
    findings = sorted(set(findings))
    by_cat = {}
    for f in findings:
        by_cat[f[2]] = by_cat.get(f[2], 0) + 1
    if not a.quiet:
        for rel, no, cat, detail in findings:
            print('FAIL %-10s %s%s: %s' % (cat, rel, ':%d' % no if no else '', detail))
    summary = dict(tree=root.name, files=files, findings=len(findings), by_category=by_cat,
                   identity_patterns=len(identity), identity_source=source)
    if a.json:
        a.json.write_text(json.dumps(dict(summary, items=[dict(path=r, line=n, category=c, detail=d)
                                                          for r, n, c, d in findings]), indent=2) + '\n',
                          encoding='utf-8')
    if not identity:
        print('note: no local identity patterns loaded; only generic personal-data rules ran')
    print('security_scan: %s: %d files, %d findings %s' % (root.name, files, len(findings), json.dumps(by_cat)))
    return 1 if findings else 0


if __name__ == '__main__':
    sys.exit(main())

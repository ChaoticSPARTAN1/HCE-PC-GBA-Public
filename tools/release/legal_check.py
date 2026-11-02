"""Release legal/notice check for a staged source tree.

    python -I legal_check.py --root TREE [--json OUT]

Exit 1 on any failure; warnings are listed but do not fail.

Checks
  files       required licence, notice and policy files are present
  license     LICENSE is the unmodified GNU GPL version 3 text
  copyright   COPYRIGHT names the licence, the credited author and its terms
  statements  README.md and NOTICE.md carry the required disclaimers: free fan
              project, no money, no affiliation with, endorsement or
              sponsorship by the rights holders or Nintendo, trademarks belong
              to their owners, no game assets in the repository, assets only
              from the user's own legally acquired copies (backed up by the
              user) read locally, the Game Content Usage Rules statement and
              link, no game files distributed
  thirdparty  every vendored component has its licence and notice, and is
              credited in NOTICE.md; reference-only sources are disclosed
  assets      no game-asset or binary files, no game cache signatures
  naming      Markdown prose names the franchise only inside marked legal or
              provenance blocks; code mentions are reported as warnings
  hold        PUBLICATION-HOLD.json and the pre-push hook (hold + full-history
              guard) are in place
"""
import argparse
import codecs
import hashlib
import json
import re
import sys
from pathlib import Path

def r13(text):
    return codecs.decode(text, 'rot13')


GPL3_SHA256 = '3972dc9744f6499f0f9b2dbf76696f2ae7ad8af9b23dde66d6af86c9dfb36986'
REQUIRED = ['README.md', 'LICENSE', 'COPYRIGHT', 'NOTICE.md', 'AUTHORS', 'CONTRIBUTING.md', 'CODE_OF_CONDUCT.md',
            'SECURITY.md', '.gitignore', '.gitattributes', 'PUBLICATION-HOLD.json', '.githooks/pre-push',
            'docs/BUILDING.md', 'tools/release/security_scan.py', 'tools/release/legal_check.py',
            'tools/release/history_guard.py', 'docs/INSTALLER.md', '.github/CODEOWNERS',
            '.github/pull_request_template.md', '.github/workflows/checks.yml']
CREDIT = 'ChaoticSPARTAN1'
GCUR_URL = 'https://www.xbox.com/en-US/developers/rules'

STATEMENTS = {
    'free fan project': r'\bfree,? (?:non-commercial )?fan project\b',
    'no money asked or accepted': r'\bno money is (?:asked for|requested) or accepted\b',
    "user's own legally obtained copies": r'\byour own legally (?:obtained|acquired) cop(?:y|ies)\b',
    'installer reads the copies locally': r'\binstaller reads (?:them|your copies)\b[^.]*\b(?:locally|on your (?:own )?computer)\b',
    'Game Content Usage Rules statement': r'\brestrict reverse engineering used to access game assets\b',
    'no claimed permission under the rules': r'\bdoes not claim permission under those rules\b',
    'authorization unresolved': r'\bauthorization for this installer and its derived local builds remains unresolved\b',
    'publication decision recorded': r'\b(?:publication is on hold pending owner review of these legal findings|the owner has acknowledged these unresolved findings and authorized source-only distribution to these private repositories)\b',
    'not endorsed by or affiliated with Microsoft': r'\bnot endorsed by or affiliated with microsoft\b',
    'Game Content Usage Rules link': re.escape(GCUR_URL.lower()),
    'not affiliated with, endorsed or sponsored by the rights holders or Nintendo':
        r'\bnot affiliated with, endorsed by or sponsored by microsoft, ' + r13(r'kobk tnzr fghqvbf, unyb fghqvbf, 343 vaqhfgevrf, ohatvr') + r' or nintendo\b',
    'trademarks belong to their owners': r'\ball trademarks belong to their respective owners\b',
    'no game files distributed': r'\bno game files (?:are|is) (?:distributed|included)\b',
    'repository contains no game assets': r'\bthis repository contains no game assets\b',
    "assets come from the user's own copies, backed up by the user":
        r'\bevery asset the tools use comes from your own legally acquired copies, which you back up yourself\b',
    'tools only read the user\'s files locally': r'\bthe tools only read your own files, locally\b',
}
README_NEEDS = list(STATEMENTS)
NOTICE_NEEDS = ['Game Content Usage Rules statement', 'no claimed permission under the rules', 'authorization unresolved', 'publication decision recorded', 'not endorsed by or affiliated with Microsoft',
                'Game Content Usage Rules link', 'not affiliated with, endorsed or sponsored by the rights holders or Nintendo',
                'trademarks belong to their owners', 'no game files distributed', 'repository contains no game assets',
                "assets come from the user's own copies, backed up by the user", "tools only read the user's files locally",
                'no money asked or accepted']

# Vendored components: folder -> (licence file, notice file, name NOTICE.md must mention)
VENDORED = {
    'third_party/gba-link-connection': ('LICENSE', 'NOTICE.md', 'gba-link-connection'),
    'tools/bake/cc0': ('LICENSE-CC0.md', 'NOTICE.txt', 'CC0'),
}
# External, not included: names NOTICE.md must still credit.
EXTERNAL = ['Invader', 'devkitARM', 'Pillow', 'numpy', 'mGBA']
REFERENCE_DISCLOSURE = r'reference[- ]only'

ASSET_EXT = {'.map', '.iso', '.xiso', '.xbe', '.rvz', '.gba', '.sav', '.srm', '.wav', '.pcm', '.brr', '.adpcm',
             '.xma', '.ogg', '.mp3', '.flac', '.png', '.jpg', '.jpeg', '.gif', '.bmp', '.dds', '.tga', '.bin',
             '.elf', '.o', '.zip', '.7z', '.rar', '.cab'}

# Term lists are stored rot13-encoded so this file does not match its own checks.
FRANCHISE = re.compile(r'(?i)\b(?:' + r13('unyb|pbzong ribyirq|znfgre ?puvrs|fcnegnaf?|pbiranag|hafp|pbegnan|ohatvr|343 vaqhfgevrf|unyb fghqvbf|zwbyave|jnegubtf?|thvygl fcnex') + r')\b')
ALWAYS_FAIL = re.compile(r'(?i)\b(?:' + r13('znfgre ?puvrs|pbegnan|thvygl fcnex|ohatvr|343 vaqhfgevrf|unyb fghqvbf') + r')\b')
WORDMARK = re.compile(r13('PBZONG RIBYIRQ'))
EXEMPT_PREFIX = ('third_party/', 'tools/bake/cc0/')
TEXT_EXT = {'.md', '.txt', '.py', '.c', '.h', '.cpp', '.hpp', '.cmd', '.json', '.sh', '', '.s', '.inc', '.yml', '.yaml'}
BLOCK = re.compile(r'<!--\s*(legal-notice|provenance):start\s*-->.*?<!--\s*\1:end\s*-->', re.S)


def norm(text):
    text = re.sub(r'(?m)^[ \t]*>[ \t]?', '', text)
    text = text.replace('’', "'").replace('‘', "'").replace('“', '"').replace('”', '"')
    text = re.sub(r'\*\*|__|(?<!\w)\*(?!\s)|(?<!\s)\*(?!\w)', '', text)
    return re.sub(r'\s+', ' ', text).lower()


def prose_only(md):
    """Blank out marked blocks, fenced code, inline code and link targets, keeping line numbers."""
    def blank(m):
        return re.sub(r'[^\n]', ' ', m.group(0))
    md = BLOCK.sub(blank, md)
    md = re.sub(r'```.*?```', blank, md, flags=re.S)
    md = re.sub(r'`[^`\n]*`', blank, md)
    md = re.sub(r'\]\([^)\s]*\)', blank, md)
    md = re.sub(r'<https?://[^>]*>', blank, md)
    return md


def check(root, git=False):
    root = Path(root).resolve()
    fails, warns, info = [], [], {}

    def fail(area, msg):
        fails.append((area, msg))

    def warn(area, msg):
        warns.append((area, msg))

    # files
    for rel in REQUIRED:
        if not (root / rel).is_file():
            fail('files', 'missing %s' % rel)

    # license
    lic = root / 'LICENSE'
    if lic.is_file():
        data = lic.read_bytes().replace(b'\r\n', b'\n')
        if hashlib.sha256(data).hexdigest() != GPL3_SHA256:
            fail('license', 'LICENSE is not the unmodified GPL-3.0 text')
        info['license'] = 'GPL-3.0 text verified (sha256 %s...)' % GPL3_SHA256[:12]

    # copyright
    cp = root / 'COPYRIGHT'
    if cp.is_file():
        t = cp.read_text(encoding='utf-8')
        for need, what in (('SPDX-License-Identifier: GPL-3.0-only', 'SPDX identifier'), (CREDIT, 'credited author'),
                           ('section 7', 'section 7 additional terms'), ('7(b)', 'attribution term 7(b)'),
                           ('7(c)', 'origin term 7(c)')):
            if need not in t:
                fail('copyright', 'COPYRIGHT lacks the %s' % what)
    au = root / 'AUTHORS'
    if au.is_file() and CREDIT not in au.read_text(encoding='utf-8'):
        fail('copyright', 'AUTHORS does not credit %s' % CREDIT)

    # statements
    for name, needs in (('README.md', README_NEEDS), ('NOTICE.md', NOTICE_NEEDS)):
        p = root / name
        if not p.is_file():
            continue
        t = norm(p.read_text(encoding='utf-8'))
        for key in needs:
            if not re.search(STATEMENTS[key], t):
                fail('statements', '%s lacks: %s' % (name, key))
    notice = (root / 'NOTICE.md').read_text(encoding='utf-8') if (root / 'NOTICE.md').is_file() else ''

    # third-party
    for folder, (lic_name, notice_name, credit) in VENDORED.items():
        d = root / folder
        if not d.is_dir():
            continue
        for f in (lic_name, notice_name):
            if not (d / f).is_file():
                fail('thirdparty', '%s lacks %s' % (folder, f))
        if credit.lower() not in notice.lower():
            fail('thirdparty', 'NOTICE.md does not credit %s (%s)' % (credit, folder))
    tp = root / 'third_party'
    if tp.is_dir():
        for comp in sorted(p for p in tp.iterdir() if p.is_dir()):
            if not any(comp.glob('LICENSE*')) and not any(comp.glob('COPYING*')):
                fail('thirdparty', 'third_party/%s has no licence file' % comp.name)
            if comp.name.lower() not in notice.lower():
                fail('thirdparty', 'NOTICE.md does not list third_party/%s' % comp.name)
    for name in EXTERNAL:
        if name.lower() not in notice.lower():
            fail('thirdparty', 'NOTICE.md does not credit external dependency %s' % name)

    # walk files once for assets, naming, references
    decomp_refs, code_mentions, wordmarks = [], {}, []
    if git:
        import subprocess
        listing = subprocess.check_output(['git', '-C', str(root), 'ls-files', '-z']).decode('utf-8')
        paths = [root / p for p in listing.split('\0') if p]
    else:
        paths = root.rglob('*')
    for path in sorted(paths):
        rel = path.relative_to(root).as_posix()
        if '.git' in rel.split('/') or not path.is_file():
            continue
        ext = path.suffix.lower()
        head = path.read_bytes()[:4096]
        if ext in ASSET_EXT:
            fail('assets', '%s: game-asset/binary file type' % rel)
        if head[:4] == b'daeh' or (head[:4] == b'RIFF' and head[8:12] == b'WAVE') or b'\0' in head:
            fail('assets', '%s: binary or game data signature' % rel)
            continue
        if ext not in TEXT_EXT and path.name not in ('Makefile', 'AUTHORS', 'COPYRIGHT', 'LICENSE', 'pre-push'):
            warn('assets', '%s: unrecognised file type, review manually' % rel)
        text = path.read_text(encoding='utf-8', errors='replace')
        exempt = rel.startswith(EXEMPT_PREFIX) or rel == 'LICENSE'
        if r13('tah nssreb trareny choyvp yvprafr') in text.lower() and not exempt:
            fail('thirdparty', '%s: contains AGPL licence text; derived code must not be included' % rel)
        if re.search(r'(?i)\bdecomp\w*', text) and not rel.startswith(EXEMPT_PREFIX) and ext != '.md':
            decomp_refs.append(rel)
        if exempt:
            continue
        if ext == '.md':
            prose = prose_only(text)
            for no, line in enumerate(prose.splitlines(), 1):
                for m in FRANCHISE.finditer(line):
                    fail('naming', '%s:%d: franchise term in prose outside a marked legal/provenance block' % (rel, no))
                    break
        else:
            for no, line in enumerate(text.splitlines(), 1):
                if ALWAYS_FAIL.search(line):
                    fail('naming', '%s:%d: character/studio name' % (rel, no))
                if WORDMARK.search(line):
                    wordmarks.append('%s:%d' % (rel, no))
            n = len(FRANCHISE.findall(text))
            if n:
                code_mentions[rel] = n
    if decomp_refs:
        if not re.search(REFERENCE_DISCLOSURE, notice, re.I) or 'decompil' not in notice.lower():
            fail('thirdparty', 'code cites decompilation references but NOTICE.md has no reference-only disclosure')
        info['decomp_citations'] = decomp_refs
    if code_mentions:
        warn('naming', 'franchise terms in code/data (functional identifiers, comments, UI text): %d files, %d mentions'
             % (len(code_mentions), sum(code_mentions.values())))
        info['code_mentions'] = code_mentions
    for loc in wordmarks:
        warn('naming', '%s: renders the original game subtitle/wordmark (owner decision)' % loc)

    # hold
    hold = root / 'PUBLICATION-HOLD.json'
    if hold.is_file():
        try:
            h = json.loads(hold.read_text(encoding='utf-8'))
            if not isinstance(h.get('push_allowed'), bool):
                fail('hold', 'PUBLICATION-HOLD.json push_allowed must be true or false')
            elif h['push_allowed']:
                warn('hold', 'publication hold is lifted (push_allowed true)')
            info['hold'] = 'active' if h.get('push_allowed') is False else 'lifted'
            if h.get('schema') == 'HCE-PUBLICATION-HOLD-2':
                if (h.get('publication_policy') != 'owner-acknowledged-private-source-only' or
                        h.get('intended_visibility') != 'private' or h.get('source_only') is not True or
                        h.get('game_assets_included') is not False or h.get('owner_source_only_approval') is not True or
                        h.get('owner_acknowledged_unresolved_findings') is not True or
                        h.get('legal_authorization_cleared') is not False):
                    fail('hold', 'source-only owner acknowledgement must preserve the unresolved authorization finding')
                info['legal_authorization'] = 'unresolved; owner acknowledged private source-only distribution'
                if h.get('push_allowed') and h.get('technical_validation_complete') is not True:
                    fail('hold', 'publication enabled before reviewed technical validation completed')
        except ValueError:
            fail('hold', 'PUBLICATION-HOLD.json is not valid JSON')
    hook = root / '.githooks' / 'pre-push'
    if hook.is_file() and 'PUBLICATION-HOLD.json' not in hook.read_text(encoding='utf-8'):
        fail('hold', '.githooks/pre-push does not read PUBLICATION-HOLD.json')
    if hook.is_file() and 'history_guard.py' not in hook.read_text(encoding='utf-8'):
        fail('hold', '.githooks/pre-push does not run the full-history guard (history_guard.py)')
    return fails, warns, info


def main(argv=None):
    ap = argparse.ArgumentParser(description='Release legal/notice check.')
    ap.add_argument('--root', type=Path, default=Path.cwd())
    ap.add_argument('--json', type=Path)
    ap.add_argument('--git', action='store_true', help='check only the files Git tracks')
    a = ap.parse_args(argv)
    fails, warns, info = check(a.root, a.git)
    for area, msg in fails:
        print('FAIL %-10s %s' % (area, msg))
    for area, msg in warns:
        print('warn %-10s %s' % (area, msg))
    root = Path(a.root).resolve()
    if a.json:
        a.json.write_text(json.dumps(dict(tree=root.name, failures=[dict(area=x, message=m) for x, m in fails],
                                          warnings=[dict(area=x, message=m) for x, m in warns], info=info),
                                     indent=2) + '\n', encoding='utf-8')
    print('legal_check: %s: %d failures, %d warnings' % (root.name, len(fails), len(warns)))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())

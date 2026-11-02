"""Full-history release guard: checks every commit a push would publish.

    python -I tools/release/history_guard.py --pre-push REMOTE URL < refs     (run by .githooks/pre-push)
    python -I tools/release/history_guard.py --range REV-RANGE               (e.g. HEAD, or origin/main..HEAD)

A file removed in a later commit is still published by the push, so the tree
checks at the tip are not enough. For every commit in the range this checks:

  identity   neither the author's nor the committer's name or e-mail may
             match an identity pattern; with hce.requireNoreply set (the
             owner's clones) the e-mail must also be a GitHub noreply address
             or listed in hce.allowedIdentity
  message    the commit message passes the same text rules as the files
             (personal data, helper/tool wording, trailers, internal names)
  files      every file added or changed by the commit passes every file
             check of security_scan.py (types, signatures, tables, text)
  hold       (--pre-push) PUBLICATION-HOLD.json at each pushed tip has
             "push_allowed": true

Identity patterns come only from local git config, never from a tracked file:

    git config --add hce.privacyPattern '<regex>'      # one entry per pattern
    git config hce.requirePatterns true                # refuse when none are set
    git config hce.requireNoreply true                 # noreply / allowlisted e-mails only
    git config --add hce.allowedIdentity '<e-mail>'    # allowlist for requireNoreply

Findings name the commit, file, line and category, never the matched text.
Exit 1 on any finding.
"""
import argparse
import json
import re
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import security_scan as ss  # noqa: E402

ZERO = re.compile(r'^0+$')
NOREPLY = re.compile(r'^(?:\d+\+)?[A-Za-z0-9-]+@users\.noreply\.github\.com$')


def git(*args, check=True, data=None):
    r = subprocess.run(['git'] + list(args), capture_output=True, input=data)
    if check and r.returncode != 0:
        raise SystemExit('history_guard: git %s failed: %s' % (' '.join(args[:2]), r.stderr.decode('utf-8', 'replace').strip()))
    return r.stdout


def config_all(key):
    r = subprocess.run(['git', 'config', '--get-all', key], capture_output=True, text=True, encoding='utf-8')
    return [v.strip() for v in r.stdout.splitlines() if v.strip()] if r.returncode == 0 else []


def flag(key):
    return (config_all(key) or ['false'])[-1].lower() in ('true', 'yes', '1', 'on')


def commits_for_push(remote, refs_text):
    """[(tip, [commits])] for each pushed ref, from git's pre-push stdin."""
    out = []
    for line in refs_text.splitlines():
        parts = line.split()
        if len(parts) != 4:
            continue
        local_ref, local_sha, remote_ref, remote_sha = parts
        if ZERO.match(local_sha):
            continue                                   # a branch deletion publishes nothing
        known = not ZERO.match(remote_sha) and subprocess.run(
            ['git', 'cat-file', '-e', remote_sha + '^{commit}'], capture_output=True).returncode == 0
        if known:
            revs = git('rev-list', '%s..%s' % (remote_sha, local_sha))
        else:
            # New branch, or a remote tip we do not have: everything not already on that remote.
            revs = git('rev-list', local_sha, '--not', '--remotes=%s' % remote)
        out.append((local_sha, revs.decode().split()))
    return out


def commits_for_range(rev_range):
    return git('rev-list', *rev_range.split()).decode().split()


def parse_commit(sha):
    raw = git('cat-file', 'commit', sha).decode('utf-8', 'replace')
    head, _, message = raw.partition('\n\n')
    people = []
    for line in head.splitlines():
        m = re.match(r'^(author|committer) (.*) <([^>]*)> \d+ [+-]\d{4}$', line)
        if m:
            people.append((m.group(1), m.group(2), m.group(3)))
    return people, message


def changed_blobs(sha):
    """[(path, blob)] added or modified by the commit, against every parent (root: everything)."""
    out = git('diff-tree', '-r', '-m', '--root', '--no-commit-id', '--no-renames', '-z', sha)
    items = out.split(b'\0')
    result, i = [], 0
    while i < len(items) - 1:
        meta = items[i].decode()
        if not meta.startswith(':'):
            i += 1
            continue
        fields = meta[1:].split()
        path = items[i + 1].decode('utf-8', 'replace')
        i += 2
        new_mode, new_sha, status = fields[1], fields[3], fields[4]
        if status[0] in 'AMT' and not ZERO.match(new_sha) and new_mode != '160000':
            result.append((path, new_sha))
    return result


class BlobReader:
    def __init__(self):
        self.p = subprocess.Popen(['git', 'cat-file', '--batch'], stdin=subprocess.PIPE, stdout=subprocess.PIPE)

    def read(self, sha):
        self.p.stdin.write(sha.encode() + b'\n')
        self.p.stdin.flush()
        header = self.p.stdout.readline().split()
        size = int(header[2])
        data = self.p.stdout.read(size)
        self.p.stdout.read(1)
        return data

    def close(self):
        self.p.stdin.close()
        self.p.wait()


def hold_allows(tip):
    r = subprocess.run(['git', 'show', '%s:PUBLICATION-HOLD.json' % tip], capture_output=True)
    if r.returncode != 0:
        return False, 'PUBLICATION-HOLD.json is missing at the pushed tip'
    try:
        h = json.loads(r.stdout.decode('utf-8'))
    except ValueError:
        return False, 'PUBLICATION-HOLD.json at the pushed tip is not valid JSON'
    if h.get('push_allowed') is not True:
        return False, 'the publication hold is active at the pushed tip'
    if h.get('schema') == 'HCE-PUBLICATION-HOLD-2':
        if (h.get('publication_policy') != 'owner-acknowledged-private-source-only' or
                h.get('intended_visibility') != 'private' or
                h.get('source_only') is not True or
                h.get('game_assets_included') is not False or
                h.get('owner_source_only_approval') is not True or
                h.get('owner_acknowledged_unresolved_findings') is not True or
                h.get('legal_authorization_cleared') is not False):
            return False, 'private source-only owner acknowledgement is missing or inconsistent'
        if h.get('technical_validation_complete') is not True:
            return False, 'the reviewed technical validation is not complete'
    return True, ''


def check(commits, identity, allowed, strict):
    findings, seen = [], {}
    reader = BlobReader()
    try:
        for sha in commits:
            short = sha[:10]
            people, message = parse_commit(sha)
            for role, name, email in people:
                if any(p.search(name) or p.search(email) for p in identity):
                    findings.append((short, role, 0, 'personal', 'identity pattern in the %s name or e-mail' % role))
                if strict:
                    ok = email in allowed or bool(NOREPLY.match(email)) or email in ss.EMAIL_ALLOW
                    if not ok:
                        findings.append((short, role, 0, 'personal', '%s e-mail is not an allowed or noreply address' % role))
            for rel, no, cat, detail in ss.scan_text('message', message, identity):
                findings.append((short, 'message', no, cat, detail))
            for path, blob in changed_blobs(sha):
                if blob not in seen:
                    seen[blob] = ss.scan_file(path, reader.read(blob), identity)
                for rel, no, cat, detail in seen[blob]:
                    findings.append((short, path, no, cat, detail))
    finally:
        reader.close()
    return findings


def main(argv=None):
    ap = argparse.ArgumentParser(description='Check every commit a push would publish.')
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument('--pre-push', nargs=2, metavar=('REMOTE', 'URL'))
    g.add_argument('--range', help='git rev-list arguments, e.g. HEAD or origin/main..HEAD')
    ap.add_argument('--quiet', action='store_true')
    a = ap.parse_args(argv)

    root = Path(git('rev-parse', '--show-toplevel').decode().strip())
    patterns = config_all('hce.privacyPattern')
    identity = [re.compile(p, re.I) for p in patterns]
    allowed = set(config_all('hce.allowedIdentity'))
    require = flag('hce.requirePatterns')
    strict = flag('hce.requireNoreply')
    if not identity:
        if require:
            print('history_guard: no hce.privacyPattern entries in the local git config (hce.requirePatterns is set)')
            return 1
        print('history_guard: note: no hce.privacyPattern entries in the local git config; generic rules only')

    problems, commits = [], []
    if a.pre_push:
        for tip, revs in commits_for_push(a.pre_push[0], sys.stdin.read()):
            ok, why = hold_allows(tip)
            if not ok:
                problems.append((tip[:10], 'PUBLICATION-HOLD.json', 0, 'hold', why))
            commits += [c for c in revs if c not in commits]
    else:
        commits = commits_for_range(a.range)
    problems += check(commits, identity, allowed, strict)
    problems = sorted(set(problems))
    if not a.quiet:
        for c, where, no, cat, detail in problems:
            print('FAIL %-10s %s %s%s: %s' % (cat, c, where, ':%d' % no if no else '', detail))
    print('history_guard: %s: %d commits, %d findings, %d identity patterns'
          % (root.name, len(commits), len(problems), len(identity)))
    return 1 if problems else 0


if __name__ == '__main__':
    sys.exit(main())

# Security policy

## Supported versions

Only the latest commit on the default branch is supported. There are no
binary releases.

## Reporting a problem

Please report security problems privately, not in a public issue:

- use the repository's **Security** tab, **Report a vulnerability** (GitHub
  private vulnerability reporting); or
- if that is unavailable, open a minimal public issue that asks the
  maintainer for a private contact, without any details.

Maintainer: ChaoticSPARTAN1 (commit identity
`7498313+ChaoticSPARTAN1@users.noreply.github.com`; this GitHub noreply
address does not receive mail).

Include what is affected, how to reproduce it with synthetic data, and the
impact you expect. **Never attach game files or data extracted from them**,
even to demonstrate a parser problem; describe the input or build a small
synthetic file instead.

## In scope

- The installer and tools that read user-supplied files: path handling,
  bounds checks on cache, tag and bitmap parsing, resource exhaustion, and
  anything that could write outside `assets-local/` and `build/`, or modify
  the user's source folders.
- The optional SD-card copy step: anything that could overwrite or lose files.
- The ROM's link protocol: memory safety against a malicious or faulty link
  partner.
- Accidental publication of secrets, personal data or game-derived data in
  the repository or its history.
- The vendored third-party code, as used here.

## Response

The maintainer aims to acknowledge a report within two weeks and will credit
reporters who want credit once a fix is available. This is a free hobby
project, so there is no bug bounty.

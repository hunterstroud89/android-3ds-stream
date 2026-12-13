"""Semver compare matching the 3DS client's a3ds_semver_cmp()."""

from __future__ import annotations

from typing import List, Tuple


def _parse(v: str) -> Tuple[int, int, int]:
    if not v:
        return (0, 0, 0)
    s = v.strip()
    if s[:1] in ("v", "V"):
        s = s[1:]
    parts: List[int] = []
    for chunk in s.split("."):
        digits = ""
        for ch in chunk:
            if ch.isdigit():
                digits += ch
            else:
                break
        parts.append(int(digits) if digits else 0)
        if len(parts) == 3:
            break
    while len(parts) < 3:
        parts.append(0)
    return (parts[0], parts[1], parts[2])


def semver_cmp(a: str, b: str) -> int:
    """Return <0 if a<b, 0 if equal, >0 if a>b."""
    aa, bb = _parse(a), _parse(b)
    if aa < bb:
        return -1
    if aa > bb:
        return 1
    return 0


def is_newer(remote: str, local: str) -> bool:
    """True when remote tag is strictly newer than local APP_VERSION."""
    return semver_cmp(remote, local) > 0

#!/usr/bin/env python3
"""Fetch fixed full-size test data, never packaged as runtime protection rules."""
import hashlib
from pathlib import Path
import sys
from urllib.error import HTTPError, URLError
from urllib.request import urlopen

FEEDS = [
    ('hagezi.txt', 'hagezi/dns-blocklists', 'a4ed692a06f6a7144e245d965e48ecb02c120fc1',
     'wildcard/tif.mini-onlydomains.txt', 'b72f362ab292edfd75a8ba912559a29e1b66eb6a5e2b3a086b7c16aa95a03fda',
     'https://gitlab.com/hagezi/mirror/-/raw/main/dns-blocklists/wildcard/tif.mini-onlydomains.txt',
     'https://gitlab.com/hagezi/mirror/-/raw/main/LICENSE', 50000),
    ('phishdestroy.txt', 'phishdestroy/destroylist', '458be8e3f3f6c4aa028a1d772ecf3a5a107053a8',
     'dns/content_active.txt', '5e44dc561ec077f135a429c5c31aaff67c15a789791f24c1b9cedbdb3794afa6',
     None, None, 50000),
]


def count_records(raw: bytes) -> int:
    text = raw.decode('utf-8')
    if text.startswith('\ufeff'):
        text = text[1:]
    return sum(1 for line in text.splitlines() if line.strip() and not line.strip().startswith('#'))


root = Path(sys.argv[1])
root.mkdir(parents=True, exist_ok=True)
for name, repo, revision, path, expected, mirror_url, mirror_license_url, min_records in FEEDS:
    url = f'https://raw.githubusercontent.com/{repo}/{revision}/{path}'
    license_url = f'https://raw.githubusercontent.com/{repo}/{revision}/LICENSE'
    used_mirror = False
    try:
        with urlopen(url, timeout=45) as response:
            raw = response.read(16 * 1024 * 1024 + 1)
        if hashlib.sha256(raw).hexdigest() != expected:
            raise SystemExit(f'Pinned benchmark digest mismatch: {name}')
    except (HTTPError, URLError) as exc:
        if not mirror_url:
            raise
        print(f'Primary pinned feed unavailable for {name} ({exc}); falling back to official mirror {mirror_url}')
        with urlopen(mirror_url, timeout=45) as response:
            raw = response.read(16 * 1024 * 1024 + 1)
        license_url = mirror_license_url
        used_mirror = True
    records = count_records(raw)
    if records < min_records:
        raise SystemExit(f'Benchmark feed too small for {name}: {records} < {min_records}')
    (root / name).write_bytes(raw)
    (root / (name + '.count')).write_text(f'{records}\n', encoding='utf-8')
    # Keep the upstream license alongside benchmark data. No rule modifications.
    with urlopen(license_url, timeout=45) as response:
        (root / (name + '.LICENSE')).write_bytes(response.read(65536))
    source_tag = 'mirror' if used_mirror else 'pinned'
    print(f'Verified full benchmark {name} ({source_tag}): {len(raw)} bytes, {records} records')

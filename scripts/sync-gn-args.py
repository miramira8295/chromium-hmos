#!/usr/bin/env python3
"""Synchronize selected GN arguments from config/args.plan_kirin_pc.gn into out/args.gn."""
import json
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
MANAGED_KEYS = ('use_icf', 'enable_oop_printing')
REMOVED_KEYS = ('enable_background_mode',)


def setting(text, name, value):
    pattern = rf'(?m)^[ \t]*{re.escape(name)}[ \t]*=.*$'
    if len(re.findall(pattern, text)) > 1:
        raise ValueError(f'Duplicate GN argument: {name}')
    line = f'{name} = {value}'
    if re.search(pattern, text):
        return re.sub(pattern, lambda _: line, text)
    return text.rstrip() + '\n' + line + '\n'


def remove_setting(text, name):
    pattern = rf'(?m)^[ \t]*{re.escape(name)}[ \t]*=.*(?:\n|$)'
    return re.sub(pattern, '', text)


def parse_managed_args(config_text, keys=MANAGED_KEYS):
    parsed = {}
    for key in keys:
        pattern = rf'(?m)^[ \t]*{re.escape(key)}[ \t]*=[ \t]*([^\s#]+)[ \t]*(?:#.*)?$'
        matches = re.findall(pattern, config_text)
        if not matches:
            raise ValueError(f'Missing GN argument in config: {key}')
        if len(matches) > 1:
            raise ValueError(f'Duplicate GN argument in config: {key}')
        parsed[key] = matches[0]
    return parsed


def write_changed(path, content):
    if not path.exists() or path.read_bytes() != content:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(content)


def sync_args(src, out, status_dir, config_path=None):
    src = Path(src)
    status_dir = Path(status_dir)
    config_file = Path(config_path) if config_path is not None else ROOT / 'config/args.plan_kirin_pc.gn'
    desired = parse_managed_args(config_file.read_text(encoding='utf-8'))

    args_path = src / out / 'args.gn'
    if not args_path.exists():
        raise FileNotFoundError(f'Missing GN args file: {args_path}')

    original = args_path.read_text(encoding='utf-8')
    updated = original
    changed_keys = []
    removed_keys = []
    for key in MANAGED_KEYS:
        next_text = setting(updated, key, desired[key])
        if next_text != updated:
            changed_keys.append(key)
        updated = next_text

    for key in REMOVED_KEYS:
        next_text = remove_setting(updated, key)
        if next_text != updated:
            removed_keys.append(key)
            changed_keys.append(key)
        updated = next_text

    write_changed(args_path, updated.encode('utf-8'))

    gn_gen_ran = False
    if updated != original or not (src / out / 'build.ninja').exists():
        subprocess.run([str(src / 'buildtools/linux64/gn'), 'gen', out], cwd=src, check=True)
        gn_gen_ran = True

    report = {
        'synced': desired,
        'changed': changed_keys,
        'removed': removed_keys,
        'gn_gen_ran': gn_gen_ran,
    }
    status_dir.mkdir(parents=True, exist_ok=True)
    (status_dir / 'gn-args-sync.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    print('GN args sync: ' + json.dumps(report), flush=True)
    return report


def main():
    src, out, status = Path(sys.argv[1]), sys.argv[2], Path(sys.argv[3])
    sync_args(src, out, status)


if __name__ == '__main__':
    main()

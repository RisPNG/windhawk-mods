import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import re
import secrets
import subprocess
import sys

from compile_mod import Architecture, compile_mod, get_mod_info


ROOT = Path(__file__).resolve().parents[1]
SOURCES = {
    'ItsProfessional': ('my-windhawk-mods', ''),
    'realgam3': ('dot-hide-wh', ''),
    'm417z': ('my-windhawk-mods', 'mods/'),
    'VasherMC': ('windhawk-mods', 'mods/'),
    'aubymori': ('windhawk-mods', 'mods/'),
    'easyatm': ('windhawk-mods', 'mods/'),
    'RisPNG': ('windhawk-mods', 'mods/'),
}


def check_source(mod_id, installed, stage):
    filename = f'{mod_id}.wh.cpp'
    original = installed.read_text(encoding='utf-8-sig')
    header = original.split('// ==/WindhawkMod==', 1)[0]
    author, = re.findall(r'(?m)^//\s*@github\s+https://github.com/([\w-]+)/?[ \t]*$', header)
    if author not in SOURCES:
        raise ValueError(f'Confirm the development repository for {author}')
    repo, folder = SOURCES[author]
    path = folder + filename
    branch = 'main'
    if author == 'RisPNG':
        if subprocess.run(['git', 'show-ref', '--verify', '--quiet', f'refs/remotes/origin/{mod_id}'],
                          cwd=ROOT).returncode == 0:
            branch = mod_id
    base = f'repos/{author}/{repo}'
    history = json.loads(subprocess.check_output(
        ['gh', 'api', f'{base}/commits?sha={branch}&path={path}&per_page=1'], timeout=45))
    if not history:
        raise ValueError(f'No commits for {author}/{repo}/{branch}/{path}')
    if (history[0].get('author') or {}).get('login') != author:
        raise ValueError(f'Unconfirmed contributor at {author}/{repo}/{branch}/{path}')
    revision = history[0]['sha']
    url = f'https://github.com/{author}/{repo}/blob/{revision}/{path}'
    content = subprocess.check_output(
        ['gh', 'api', f'{base}/contents/{path}?ref={revision}',
         '-H', 'Accept: application/vnd.github.raw+json'], timeout=45)
    source = content.decode('utf-8-sig').replace('\r\n', '\n')
    header = source.split('// ==/WindhawkMod==', 1)[0]
    if (re.findall(r'(?m)^//\s*@id\s+(\S+)', header) != [mod_id] or
            re.findall(r'(?m)^//\s*@github\s+https://github.com/([\w-]+)', header) != [author]):
        raise ValueError(f'Author or ID mismatch at {url}')
    (stage / 'author' / filename).write_bytes(content)
    tracked = ROOT / 'mods' / filename
    integrated = tracked.read_text(encoding='utf-8-sig') if tracked.exists() else None
    status = []
    if source != integrated:
        message = subprocess.check_output(
            ['git', 'log', '-1', '--format=%B', '--', f'mods/{filename}'], cwd=ROOT)
        status.append('patched' if url.encode() in message else 'review')
    if integrated != original:
        status.append('installed source differs')
    if not installed.name.startswith('local@'):
        status.append('remote')
    return f'{mod_id}: {", ".join(status) or "current"} {url}'


def build_local(mod_id, windhawk, stage):
    path = ROOT / 'mods' / f'{mod_id}.wh.cpp'
    info = get_mod_info(path)
    if info.id != mod_id or Architecture.x86_64 not in info.architectures:
        raise ValueError(f'Expected an x64 mod with ID {mod_id}')
    if not re.fullmatch(r'[\w.+-]+', info.version):
        raise ValueError('Invalid mod version')
    name = f'local@{mod_id}_{info.version}_{100000 + secrets.randbelow(900000)}.dll'
    files = {Architecture.x86: stage / '32' / name, Architecture.x86_64: stage / '64' / name}
    snapshot = stage / 'source' / path.name
    snapshot.write_bytes(path.read_bytes())
    if not compile_mod(snapshot, windhawk, files, local=True):
        raise RuntimeError('Compilation failed')


def main():
    parser = argparse.ArgumentParser(description='Check author sources or build reviewed local Windhawk mods')
    parser.add_argument('action', choices=['scan', 'build'])
    parser.add_argument('mods', nargs='*')
    parser.add_argument('--windhawk', type=Path, required=True)
    parser.add_argument('--stage', type=Path, required=True)
    args = parser.parse_args()
    windhawk = args.windhawk.resolve()
    stage = args.stage.resolve()
    app = windhawk / 'AppData'
    installed = {}
    enabled = set()
    conflicts = set()
    for config in sorted((app / 'Engine/Mods').glob('*.ini')):
        key = config.stem.removeprefix('local@')
        active = 'Disabled=0' in config.read_text(encoding='utf-16').partition('[Settings]')[0].splitlines()
        if active and key in enabled:
            conflicts.add(key)
        if active or key not in installed:
            installed[key] = app / 'ModsSource' / f'{config.stem}.wh.cpp'
        if active:
            enabled.add(key)
    mods = args.mods or sorted(installed)
    if not installed or any(m not in installed or not re.fullmatch('[a-z0-9-]+', m) for m in mods):
        parser.error('Expected installed Windhawk mod IDs')
    if conflicts.intersection(mods):
        parser.error(f'Both copies enabled: {sorted(conflicts.intersection(mods))}')
    if args.action == 'scan':
        (stage / 'author').mkdir(parents=True, exist_ok=True)
        with ThreadPoolExecutor(max_workers=3) as pool:
            checks = {m: pool.submit(check_source, m, installed[m], stage) for m in mods}
            failed = False
            for mod_id, result in checks.items():
                try:
                    print('' if mod_id in enabled else 'disabled ', result.result(), sep='')
                except (OSError, ValueError, subprocess.SubprocessError) as exc:
                    failed = True
                    print(f'{mod_id}: {exc}', file=sys.stderr)
            return int(failed)

    if not args.mods:
        parser.error('Specify reviewed mod IDs to build')
    if set(mods) - enabled:
        parser.error('Only enabled mods can be replaced')
    for folder in ('source', '32', '64'):
        (stage / folder).mkdir(parents=True, exist_ok=True)
    for mod_id in mods:
        if any((stage / '64').glob(f'local@{mod_id}_*.dll')):
            parser.error(f'Use a fresh staging directory for {mod_id}')
        build_local(mod_id, windhawk, stage)
    subprocess.run(['pwsh', '-NoProfile', '-CommandWithArgs',
                    '& ./scripts/cache_symbols.ps1 -Windhawk $args[0] -Stage $args[1] -Mods $args[2..($args.Count-1)]',
                    str(windhawk), str(stage), *mods], cwd=ROOT, check=True)
    return 0


if __name__ == '__main__':
    sys.exit(main())

import argparse
import ctypes
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import time


def commit_staged(staged, path, *, replace=False):
    for attempt in range(6):
        try:
            if replace:
                os.replace(staged, path)
            else:
                os.rename(staged, path)
            return
        except PermissionError:
            if attempt == 5:
                raise
            time.sleep(0.2)


def publish(path: Path, data: bytes):
    output = tempfile.NamedTemporaryFile(dir=path.parent, delete=False)
    try:
        with output:
            output.write(data)
        commit_staged(output.name, path, replace=True)
    finally:
        Path(output.name).unlink(missing_ok=True)


def update_config(data, changes):
    header, section, settings = data.decode('utf-16').partition('[Settings]')
    for key, value in changes.items():
        header, count = re.subn(rf'(?m)^{key}=[^\r\n]*', lambda _: f'{key}={value}', header)
        if count != 1:
            raise ValueError(f'Expected one {key} in Windhawk configuration')
    return (header + section + settings).encode('utf-16')


def trial_fingerprint(path, data):
    if path.parent.name == 'Mods':
        data = update_config(data, {'Disabled': 1})
    return hashlib.sha256(data).hexdigest()


def retire_library(mods, mod_id, library):
    if not re.fullmatch(rf'local@{mod_id}_[\w.+-]+_\d+\.dll', library):
        raise ValueError('Invalid local library name')
    for arch in ('32', '64'):
        for attempt in range(10):
            try:
                (mods / arch / library).unlink(missing_ok=True)
                break
            except PermissionError:
                if attempt == 9:
                    raise
                time.sleep(1)


def restore(app, backup, mod_id):
    mods = app / 'Engine/Mods'
    local = f'local@{mod_id}'
    config = mods / f'{local}.ini'
    library = (backup / 'library').read_text()
    expected = json.loads((backup / 'trial.json').read_bytes())
    paths = (app / f'ModsSource/{local}.wh.cpp', config, mods / f'{mod_id}.ini')
    for path in paths:
        if str(path.relative_to(app)) not in expected:
            continue
        saved = backup / path.relative_to(app)
        if not path.exists():
            if saved.exists():
                raise ValueError(f'{path.name} was removed during the trial')
            continue
        data = path.read_bytes()
        current = trial_fingerprint(path, data)
        if saved.exists() and current == trial_fingerprint(path, saved.read_bytes()):
            continue
        if current != expected.get(str(path.relative_to(app))):
            raise ValueError(f'{path.name} changed during the trial, backup retained')
    if config.exists():
        publish(config, update_config(config.read_bytes(), {'Disabled': 1}))
        time.sleep(1)
    storage = app / f'Engine/ModsWritable/{local}.ini'
    copied = backup / 'copied-storage'
    if copied.exists() and storage.exists() and copied.read_bytes() == storage.read_bytes():
        storage.unlink()
    for path in paths:
        saved = backup / path.relative_to(app)
        if saved.exists():
            publish(path, saved.read_bytes())
        elif path.name.startswith('local@'):
            path.unlink(missing_ok=True)
    retire_library(mods, mod_id, library)
    shutil.rmtree(backup)


def trial(app, backup, mod_id, stage):
    local = f'local@{mod_id}'
    mods = app / 'Engine/Mods'
    remote = mods / f'{mod_id}.ini'
    config = mods / f'{local}.ini'
    source = app / f'ModsSource/{local}.wh.cpp'
    storage = app / f'Engine/ModsWritable/{local}.ini'
    active = [path for path in (config, remote) if path.exists()
              and 'Disabled=0' in path.read_text(encoding='utf-16').partition('[Settings]')[0].splitlines()]
    if len(active) > 1:
        raise ValueError('Both copies are enabled')
    if not active:
        raise ValueError(f'{mod_id} is disabled')
    current, = active
    original = current.read_bytes()
    candidate = (stage / f'source/{mod_id}.wh.cpp').read_bytes()
    installed = source.with_name(f'{current.stem}.wh.cpp').read_text(encoding='utf-8-sig')
    code = candidate.decode('utf-8-sig').replace('\r\n', '\n')
    settings = re.compile(r'(?ms)^//[ \t]+==WindhawkModSettings==.*?^//[ \t]+==/WindhawkModSettings==')
    if settings.findall(installed) != settings.findall(code):
        raise ValueError('Mod settings changed, review defaults before installing')
    header = code.split('// ==/WindhawkMod==', 1)[0]
    metadata = {}
    for key, value in re.findall(r'(?m)^//[ \t]+@(\w+)[ \t]+([^\r\n]+)', header):
        metadata.setdefault(key, []).append(value.strip())
    if metadata['id'] != [mod_id]:
        raise ValueError('Source ID mismatch')
    version, = metadata['version']
    library, = (stage / '64').glob(f'{local}_*.dll')
    if not re.fullmatch(re.escape(f'{local}_{version}_') + r'\d+\.dll', library.name):
        raise ValueError('Library version mismatch')
    architectures = metadata.get('architecture', [])
    if architectures and not set(architectures).intersection(('x86-64', 'amd64')):
        raise ValueError('This installer targets x64 Windows')
    targets = ['64'] if architectures and 'x86' not in architectures else ['32', '64']
    binaries = {mods / arch / library.name: (stage / arch / library.name).read_bytes()
                for arch in targets}
    if any(path.exists() for path in binaries):
        raise FileExistsError('Rebuild with a fresh Windhawk library name')
    ini = update_config(original, {
        'LibraryFileName': library.name,
        'Version': version,
        'Include': '|'.join(metadata.get('include', [])),
        'Exclude': '|'.join(metadata.get('exclude', [])),
        'Architecture': '|'.join(architectures),
        'SettingsChangeTime': int(time.time()),
    })
    changes = {config: ini, source: candidate}
    if current == remote:
        changes[remote] = update_config(original, {'Disabled': 1})
    backup.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=backup.parent) as temp:
        pending = Path(temp)
        expected = {}
        for path, data in changes.items():
            relative = path.relative_to(app)
            expected[str(relative)] = trial_fingerprint(path, data)
            if path.exists():
                saved = pending / relative
                saved.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(path, saved)
        (pending / 'library').write_text(library.name)
        (pending / 'trial.json').write_text(json.dumps(expected))
        commit_staged(pending, backup)
    try:
        for path, data in binaries.items():
            publish(path, data)
        if remote in changes:
            publish(remote, changes[remote])
        if current == config:
            publish(config, update_config(original, {'Disabled': 1}))
        time.sleep(1)
        previous = storage if storage.exists() else storage.with_name(current.name)
        values = previous.read_text(encoding='utf-16') if previous.exists() else ''
        original_values = values
        symbols = stage / f'{mod_id}.symbols.json'
        entries = json.loads(symbols.read_bytes()) if symbols.exists() else {}
        cache = re.search(r'(?ms)^\[SymbolCache\]\n(.*?)(?=^\[|\Z)', values)
        if cache or entries:
            body = cache[1] if cache else ''
            body = re.sub(r'(?m)^pdb_[A-Fa-f0-9]+=error:.*\n?', '', body)
            for key, value in entries.items():
                if not re.fullmatch(r'pdb_[A-Fa-f0-9]+', key) or '\n' in value or '\r' in value:
                    raise ValueError('Invalid symbol cache entry')
                body = re.sub(rf'(?m)^{key}=.*\n?', '', body)
                body = f'{key}={value}\n' + body
            if cache:
                values = values[:cache.start(1)] + body + values[cache.end(1):]
            else:
                values += '\n[SymbolCache]\n' + body
        if values and (previous != storage or values != original_values):
            data = values.replace('\n', '\r\n').encode('utf-16')
            if not storage.exists():
                (backup / 'copied-storage').write_bytes(data)
            publish(storage, data)
        publish(source, candidate)
        publish(config, ini)
    except Exception:
        restore(app, backup, mod_id)
        raise


def main():
    parser = argparse.ArgumentParser(description='Try, accept or undo a portable Windhawk local mod')
    parser.add_argument('action', choices=['trial', 'accept', 'restore'])
    parser.add_argument('mods', nargs='+')
    parser.add_argument('--windhawk', type=Path, required=True)
    parser.add_argument('--stage', type=Path)
    parser.add_argument('--log', nargs=2, help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.action == 'trial' and not args.stage:
        parser.error('trial requires --stage')
    if not all(re.fullmatch('[a-z0-9-]+', m) for m in args.mods):
        parser.error('Invalid mod ID')
    app = args.windhawk.resolve(strict=True) / 'AppData'
    if not (app / 'Engine/Mods/64').is_dir():
        parser.error('Expected the portable Windhawk installation')
    if args.stage:
        args.stage = args.stage.resolve(strict=True)
    if not ctypes.windll.shell32.IsUserAnAdmin():
        with tempfile.TemporaryDirectory() as temp:
            log = Path(temp).resolve() / 'result'
            log.touch(exist_ok=False)
            info = log.stat()
            command = ['-I', '-B', str(Path(__file__).resolve()), args.action, *args.mods,
                       '--windhawk', str(app.parent), '--log', str(log), f'{info.st_dev}:{info.st_ino}']
            if args.stage:
                command += ['--stage', str(args.stage)]
            env = dict(os.environ, WH_PYTHON=sys.executable,
                       WH_ARGS=subprocess.list2cmdline(command))
            result = subprocess.run([
                Path(os.environ['SystemRoot']) / 'System32/WindowsPowerShell/v1.0/powershell.exe',
                '-NoProfile', '-NonInteractive', '-Command',
                '$p = Start-Process -FilePath $env:WH_PYTHON -ArgumentList $env:WH_ARGS '
                '-Verb RunAs -WindowStyle Hidden -PassThru -Wait -ErrorAction Stop; exit $p.ExitCode'
            ], env=env)
            if log.exists():
                print(log.read_text(encoding='utf-8'), end='')
            sys.exit(result.returncode)

    if args.log:
        log = Path(args.log[0])
        info = log.lstat()
        if (log.resolve(strict=True) != log or info.st_file_attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT
                or info.st_nlink != 1 or info.st_size or args.log[1] != f'{info.st_dev}:{info.st_ino}'):
            parser.error('Invalid installer log')
        output = log.open('r+', encoding='utf-8')
        if not os.path.samestat(info, os.fstat(output.fileno())):
            parser.error('Installer log changed')
        sys.stdout = sys.stderr = output
    failures = 0
    for mod_id in args.mods:
        backup = app / 'ModTrials' / mod_id
        try:
            if args.action == 'trial':
                trial(app, backup, mod_id, args.stage)
            elif args.action == 'restore':
                if not (backup / 'library').exists():
                    raise ValueError('No trial to restore')
                restore(app, backup, mod_id)
            else:
                dll = (backup / 'library').read_text()
                mods = app / 'Engine/Mods'
                config = mods / f'local@{mod_id}.ini'
                local = config.read_text(encoding='utf-16').partition('[Settings]')[0].splitlines()
                if 'Disabled=0' not in local or f'LibraryFileName={dll}' not in local:
                    raise ValueError('Local trial changed')
                source = app / f'ModsSource/local@{mod_id}.wh.cpp'
                expected = json.loads((backup / 'trial.json').read_bytes())
                if trial_fingerprint(source, source.read_bytes()) != expected[str(source.relative_to(app))]:
                    raise ValueError('Local source changed')
                remote = mods / f'{mod_id}.ini'
                if remote.exists():
                    if 'Disabled=1' not in remote.read_text(encoding='utf-16').partition('[Settings]')[0].splitlines():
                        raise ValueError('Remote copy enabled')
                    profile = app / 'userprofile.json'
                    data = json.loads(profile.read_bytes())
                    if mod_id in data['mods'] and not data['mods'][mod_id].get('disabled'):
                        data['mods'][mod_id]['disabled'] = True
                        publish(profile, json.dumps(data, ensure_ascii=False, indent=2).encode())
                previous = backup / config.relative_to(app)
                old = None
                if previous.exists():
                    header = previous.read_text(encoding='utf-16').partition('[Settings]')[0]
                    old, = re.findall(r'(?m)^LibraryFileName=(.+)$', header)
                shutil.rmtree(backup)
                if old and old != dll:
                    try:
                        retire_library(mods, mod_id, old)
                    except (OSError, ValueError) as exc:
                        print(f'Could not remove superseded library {old}: {exc}')
            print(args.action, mod_id)
        except Exception as exc:
            print(mod_id, exc)
            failures += 1
    sys.exit(int(bool(failures)))


if __name__ == '__main__':
    main()

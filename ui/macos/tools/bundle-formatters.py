#!/usr/bin/env python3
"""Bundle a pinned executable and relocate its Mach-O dylib closure."""
from pathlib import Path
import shutil
import subprocess
import sys

out = Path(sys.argv[1])
if out.exists():
    shutil.rmtree(out)
out.mkdir(parents=True)
copied = {}


def resolve_dependency(source, dependency):
    if dependency.startswith('/nix/store/'):
        return Path(dependency)
    if dependency.startswith('@rpath/'):
        commands = subprocess.check_output(['/usr/bin/otool', '-l', str(source)], text=True)
        for command in commands.split('cmd LC_RPATH')[1:]:
            directory = command.split('path ', 1)[1].split(' (offset', 1)[0]
            candidate = Path(directory.replace('@loader_path', str(source.parent))) / dependency[7:]
            if candidate.is_absolute() and candidate.is_file():
                return candidate
        raise RuntimeError(f'Unresolved {dependency} in {source}')
    return None


def bundle(source, name):
    source = Path(source).resolve()
    if source in copied:
        return copied[source]
    target = out / name
    copied[source] = target
    shutil.copy2(source, target)
    target.chmod(0o755)
    dependencies = subprocess.check_output(['/usr/bin/otool', '-L', str(source)], text=True)
    # The first entry on a dylib is its own install name.
    for line in dependencies.splitlines()[2 if source.suffix == '.dylib' else 1:]:
        dependency = line.strip().split(' (', 1)[0]
        path = resolve_dependency(source, dependency)
        if path is None or path.resolve() == source:
            continue
        # Include the store hash to keep equally named libraries distinct.
        libname = path.resolve().parts[3].split('-', 1)[0] + '-' + path.name
        library = bundle(path, libname)
        subprocess.run(['/usr/bin/install_name_tool', '-change', dependency,
                        '@loader_path/' + library.name, str(target)], check=True)
    if source.suffix == '.dylib':
        subprocess.run(['/usr/bin/install_name_tool', '-id', '@loader_path/' + target.name, str(target)], check=True)
    subprocess.run(['/usr/bin/strip', '-S', str(target)], check=True)
    subprocess.run(['/usr/bin/codesign', '--force', '--sign', '-', str(target)], check=True)
    return target


bundle(sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else "nixfmt")

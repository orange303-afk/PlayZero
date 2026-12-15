#!/usr/bin/env python3
"""Copy non-system dylib dependencies next to the app executable and rewrite
their install names to @rpath so PlayZero.app is self-contained."""
import os
import shutil
import subprocess
import sys
from pathlib import Path


def run(args):
    subprocess.run(args, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def otool_deps(path):
    out = subprocess.check_output(["/usr/bin/otool", "-L", str(path)], text=True)
    deps = []
    for line in out.splitlines()[1:]:
        line = line.strip()
        if not line:
            continue
        name = line.split(" (compatibility", 1)[0].strip()
        if name:
            deps.append(name)
    return deps


def is_system(name):
    return (name.startswith("/usr/lib/") or name.startswith("/System/Library/")
            or name.startswith("@executable_path/") or name.startswith("@loader_path/")
            or name.startswith("@rpath/"))


def main():
    app = Path(sys.argv[1])
    exe = app / "Contents" / "MacOS" / "PlayZero"
    frameworks = app / "Contents" / "Frameworks"
    if frameworks.exists():
        shutil.rmtree(frameworks)
    frameworks.mkdir(parents=True)

    pending = []          # (source absolute path, bundled basename)
    bundled = {}          # basename -> source path
    root_deps = [d for d in otool_deps(exe) if not is_system(d)]
    for dep in root_deps:
        base = os.path.basename(dep)
        bundled.setdefault(base, os.path.realpath(dep))
        pending.append(base)
        run(["/usr/bin/install_name_tool", "-change", dep, f"@rpath/{base}", str(exe)])
    run(["/usr/bin/install_name_tool", "-add_rpath", "@executable_path/../Frameworks", str(exe)])

    processed = set()
    while pending:
        base = pending.pop()
        if base in processed:
            continue
        processed.add(base)
        source = bundled[base]
        target = frameworks / base
        shutil.copy2(source, target)
        deps = otool_deps(source)
        for dep in deps:
            if is_system(dep):
                continue
            dep_base = os.path.basename(dep)
            if dep_base == base:
                continue
            if dep_base not in bundled:
                resolved = os.path.realpath(dep)
                if not os.path.exists(resolved):
                    raise RuntimeError(f"missing dependency: {dep}")
                bundled[dep_base] = resolved
                pending.append(dep_base)
            run(["/usr/bin/install_name_tool", "-change", dep, f"@rpath/{dep_base}", str(target)])
        run(["/usr/bin/install_name_tool", "-id", f"@rpath/{base}", str(target)])

    print(f"Bundled {len(processed)} libraries into {frameworks}")


if __name__ == "__main__":
    main()

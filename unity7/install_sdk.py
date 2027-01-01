#!/usr/bin/env python3
"""Puts the patched IL2CPP of one Unity version into a Unity project.

  install_sdk.py <Unity project> --editor <folder of the Unity version> [--android] [--ios] [--package <folder of the HybridCLR package>]

--editor   the folder that holds the version, for example ~/Unity/Hub/Editor/7000.0.0b2 (macOS: /Applications/Unity/Hub/Editor/7000.0.0b2)
--android  also takes in what Unity's Android module needs there
--ios      also takes in the Mac tools and class libraries of the iOS module, which an exported Xcode project carries
--package  writes this repository's commit into that package's Data~/unity7_runtime.json (only after changes of your own)

It writes <project>/Library/HybridCLR/LocalIl2CppData-<system>Editor/il2cpp: a copy of the editor's il2cpp folder in the layout that
UNITY_IL2CPP_PATH selects, Unity's runtime sources with the patches from unity7/<version>/, and the interpreter. The Unity installation
itself is only read. Sources that are not exactly those of the version the patches were made for are refused.
"""
import argparse, hashlib, json, os, platform, shutil, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
SYSTEM = {'linux': 'Linux', 'darwin': 'OSX', 'win32': 'Windows'}[sys.platform]
LIBRARIES = ['Unity.Options', 'Unity.Linker.Api', 'Unity.IL2CPP.Api', 'Unity.Api.Attributes',
             'Unity.IL2CPP.Bee.IL2CPPExeCompileCppBuildProgram.Data', 'Unity.IL2CPP.Bee.BuildLogic']
PROGRAM_STARTS = (b'\x7fELF', b'\xcf\xfa\xed\xfe', b'\xca\xfe\xba\xbe')


def tree_hash(root):
    """(SHA-256 over names and contents, number of files), as the package's installer counts it"""
    files = sorted(os.path.relpath(os.path.join(d, f), root).replace('\\', '/') for d, _, names in os.walk(root) for f in names)
    total = hashlib.sha256()
    for name in files:
        total.update(name.encode() + b'\0')
        with open(os.path.join(root, name), 'rb') as f:
            total.update(hashlib.sha256(f.read()).digest())
    return total.hexdigest(), len(files)


def merge(source, target, replace=True):
    """copies a folder into another; links stay links"""
    for folder, folders, files in os.walk(source):
        to = os.path.join(target, os.path.relpath(folder, source))
        os.makedirs(to, exist_ok=True)
        for name in files + [d for d in folders if os.path.islink(os.path.join(folder, d))]:
            a, b = os.path.join(folder, name), os.path.join(to, name)
            if os.path.lexists(b):
                if not replace:
                    continue
                os.remove(b)
            shutil.copy2(a, b, follow_symlinks=False)


def first_folder(*candidates):
    return next((c for c in candidates if os.path.isdir(c)), None)


def is_program(path):
    if sys.platform == 'win32':
        return path.lower().endswith('.exe')
    if os.path.exists(path + '.runtimeconfig.json'):
        return True
    if os.path.basename(path) == 'createdump' or not os.path.isfile(path) or not os.access(path, os.X_OK):
        return False
    with open(path, 'rb') as f:
        return f.read(4) in PROGRAM_STARTS


def development_layout(sdk):
    """UNITY_IL2CPP_PATH selects the layout Unity's own developers have: every program in <name>/bin/Release/net10.0"""
    deploy = os.path.join(sdk, 'build', 'deploy')
    machine = 'arm64' if platform.machine().lower() in ('arm64', 'aarch64') else 'x86_64'
    if os.path.isdir(f'{deploy}_{machine}'):
        merge(f'{deploy}_{machine}', deploy)
    files = [f for f in os.listdir(deploy) if os.path.isfile(os.path.join(deploy, f))]
    for program in [f for f in files if is_program(os.path.join(deploy, f))]:
        name = program[:-4] if sys.platform == 'win32' else program
        to = os.path.join(sdk, name, 'bin', 'Release', 'net10.0')
        os.makedirs(to, exist_ok=True)
        for f in files:
            shutil.copy2(os.path.join(deploy, f), os.path.join(to, f))
    for library in LIBRARIES:
        root = os.path.join(sdk, 'external', 'UnityOptions') if library == 'Unity.Options' else sdk
        framework = 'net10.0' if library == 'Unity.IL2CPP.Bee.BuildLogic' else 'netstandard2.0'
        to = os.path.join(root, library, 'bin', 'Release', framework)
        os.makedirs(to, exist_ok=True)
        shutil.copy2(os.path.join(deploy, library + '.dll'), to)
    extensions = os.path.join(sdk, 'BCLExtensions')
    if os.path.isdir(extensions):
        merge(extensions, os.path.join(sdk, 'build', 'tests', 'BCLExtensions', 'net471'))


def apply_patches(sdk, version):
    folder = os.path.join(HERE, version)
    # git must not find a repository around the project: it would skip every file as "outside"
    env = dict(os.environ, GIT_CEILING_DIRECTORIES=os.path.dirname(os.path.realpath(sdk)))
    for patch in sorted(f for f in os.listdir(folder) if f.endswith('.patch')):
        # Applying outside a repository still reads the host's Git config. Preserve the bytes
        # of the pinned SDK on hosts configured to write CRLF.
        subprocess.run(['git', '-c', 'core.autocrlf=false', '-c', 'core.eol=lf',
                        'apply', '--unidiff-zero', '--whitespace=nowarn', os.path.join(folder, patch)],
                       cwd=sdk, env=env, check=True)


def same_sources(version, commit):
    """whether the files here are those of a commit; True where git cannot tell (a downloaded archive)"""
    if subprocess.run(['git', '-C', REPO, 'cat-file', '-e', commit + '^{commit}'], capture_output=True).returncode:
        return not os.path.exists(os.path.join(REPO, '.git'))
    return subprocess.run(['git', '-C', REPO, 'diff', '--quiet', commit, '--', 'hybridclr', f'unity7/{version}']).returncode == 0


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('project'); p.add_argument('--editor', required=True); p.add_argument('--package')
    p.add_argument('--android', action='store_true'); p.add_argument('--ios', action='store_true')
    a = p.parse_args()
    project = os.path.abspath(a.project)
    with open(os.path.join(project, 'ProjectSettings', 'ProjectVersion.txt')) as f:
        version = next(l.split(':', 1)[1].strip() for l in f if l.startswith('m_EditorVersion:'))
    if not os.path.isfile(os.path.join(HERE, version, 'manifest.json')):
        sys.exit(f'The project uses Unity {version}; there are no patches for it here.')
    with open(os.path.join(HERE, version, 'manifest.json')) as f:
        manifest = json.load(f)
    editor = os.path.abspath(os.path.expanduser(a.editor))
    data = first_folder(f'{editor}/Editor/Data', f'{editor}/Unity.app/Contents/Resources/Scripting', f'{editor}/Unity.app/Contents') or sys.exit(f'{editor} holds no Unity editor.')
    source = os.path.join(data, 'il2cpp')
    engines = first_folder(f'{editor}/Editor/Data/PlaybackEngines', f'{editor}/PlaybackEngines')
    stock = tree_hash(os.path.join(source, 'libil2cpp'))
    if stock != (manifest['source_tree_sha256'], manifest['source_file_count']):
        sys.exit(f"{source}/libil2cpp is not the unchanged source of Unity {version}; the patches do not fit it.")
    # the package's build check compares its Data~/unity7_runtime.json with the receipt written at the end
    package = os.path.abspath(a.package) if a.package else os.path.join(project, 'Packages', 'com.code-philosophy.hybridclr')
    pin_path = os.path.join(package, 'Data~', 'unity7_runtime.json')
    with open(pin_path, encoding='utf-8') as f:
        pin = json.load(f)
    if a.package:
        if not same_sources(version, 'HEAD'):
            sys.exit('Commit your changes first: the package names the commit it was built with.')
    elif not same_sources(version, pin['hybridclr_revision']):
        sys.exit(f"The project's HybridCLR package wants commit {pin['hybridclr_revision']} of this repository, and the files here are not the same.\n"
                 'Check that commit out, or use --package after changes of your own.')
    local = os.path.join(project, 'Library', 'HybridCLR', f'LocalIl2CppData-{SYSTEM}Editor')
    sdk = os.path.join(local, 'il2cpp')
    if os.path.exists(local):
        shutil.rmtree(local)
    merge(source, sdk)
    if a.ios:
        merge(os.path.join(engines or '', 'iOSSupport', 'il2cpp'), sdk, replace=False)
    development_layout(sdk)
    apply_patches(sdk, version)
    if tree_hash(os.path.join(sdk, 'libil2cpp')) != (manifest['patched_tree_sha256'], manifest['patched_file_count']):
        sys.exit('The patched sources are not the expected ones. Changed a patch on purpose? Then update manifest.json.')
    interpreter = os.path.join(sdk, 'libil2cpp', 'hybridclr')
    merge(os.path.join(REPO, 'hybridclr'), interpreter)
    shutil.copy2(os.path.join(REPO, 'LICENSE'), os.path.join(interpreter, 'LICENSE'))
    shutil.copy2(os.path.join(HERE, 'LICENSE'), os.path.join(interpreter, 'il2cpp_plus-LICENSE'))
    generated = os.path.join(interpreter, 'generated')
    os.makedirs(generated, exist_ok=True)
    with open(os.path.join(generated, 'UnityVersion.inc'), 'w', newline='\n') as f:
        f.write('#define HYBRIDCLR_UNITY_VERSION 70000000\n#define HYBRIDCLR_UNITY7_EXPERIMENTAL 1\n')
    open(os.path.join(generated, 'AssemblyManifest.inc'), 'w').close()
    if a.android:
        merge(os.path.join(engines or '', 'AndroidPlayer', 'il2cpp'), sdk, replace=False)
        merge(os.path.join(sdk, 'Platforms', 'Android'), os.path.join(sdk, 'CI', 'artifacts', 'publish', 'Platforms', 'Android'))
    # The out-of-process compiler looks for Bee beside il2cpp in the development layout.
    backend = os.path.join(sdk, 'build', 'deploy', 'bee_backend')
    if os.path.isdir(backend):
        merge(backend, os.path.join(sdk, 'il2cpp', 'bin', 'Release', 'net10.0', 'bee_backend'))
    with open(os.path.join(package, 'package.json'), encoding='utf-8') as f, open(os.path.join(generated, 'libil2cpp-version.txt'), 'w', encoding='utf-8') as g:
        g.write(json.load(f)['version'])
    if a.package:
        commit = subprocess.run(['git', '-C', REPO, 'rev-parse', 'HEAD'], capture_output=True, text=True, check=True).stdout.strip()
        pin.update(unity_version=version, source_tree_sha256=stock[0], source_file_count=stock[1], hybridclr_revision=commit, il2cpp_plus_revision=commit)
        with open(pin_path, 'w', encoding='utf-8', newline='\n') as f:
            json.dump(pin, f, indent=2); f.write('\n')
    with open(os.path.join(sdk, 'unity7-runtime.json'), 'w', encoding='utf-8', newline='\n') as f:
        json.dump(pin, f, indent=4)
    print(f'Ready. Build with\n  UNITY_IL2CPP_PATH={sdk}')


main()

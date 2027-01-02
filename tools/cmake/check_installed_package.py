#!/usr/bin/env python3
"""install先を移動し、依存を別prefixへ分離してAHO::AHOLiだけの利用を検証する。--gpuでGPU転送と描画も検証する。"""

import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[2]


def run(*arguments):
    subprocess.run(arguments, check=True)


def copy_gpu_sources(work):
    """consumerとTypedサンプルを一時領域へ写し、開発ツリーを参照せずにビルドできるようにする。"""
    source = work / 'consumer-source'
    shutil.copytree(ROOT / 'tools/cmake/consumer', source)
    shutil.copytree(ROOT / 'AHOLi/AHO/examples/typed', source / 'typed')
    return source


def normalize_path_text(text):
    """Ninjaのエスケープを戻し、区切りを/へ揃える。Windowsでは大文字小文字も区別しない。"""
    text = re.sub(r'\$([ :$])', r'\1', text.replace('$\n', '')).replace('\\', '/')
    return text.casefold() if os.name == 'nt' else text


def check_isolated(consumer, build, cache):
    """生成したビルド規則に製品のソース・private include・ビルド成果物のディレクトリが無いことを確かめる。"""
    text = normalize_path_text((consumer / 'build.ninja').read_text())
    sources = {ROOT} | ({Path(cache['CMAKE_HOME_DIRECTORY'])} if cache.get('CMAKE_HOME_DIRECTORY') else set())
    forbidden = [source / name for source in sources for name in ('AHOLi', 'VSLi', 'tools')]
    forbidden += [build / name for name in ('AHOLi', 'VSLi', 'lib')]
    for path in forbidden:
        if re.search(re.escape(normalize_path_text(str(path))) + r'(?=[/"\'\s]|$)', text, re.MULTILINE):
            raise RuntimeError(f'GPU consumerが開発ツリーを参照しています: {path}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build-dir', type=Path, required=True)
    parser.add_argument('--cmake-arg', action='append', default=[])
    parser.add_argument('--gpu', action='store_true',
                        help='GPUのBuffer転送とTypedサンプルの--verifyも、一時領域へ写したソースからビルドして実行する')
    args = parser.parse_args()
    build = args.build_dir.resolve()
    cache = {}
    for line in (build / 'CMakeCache.txt').read_text().splitlines():
        if line and not line.startswith(('#', '//')) and '=' in line:
            name, value = line.split('=', 1)
            cache[name.split(':', 1)[0]] = value

    work = Path(tempfile.mkdtemp(prefix='package-check-', dir=build))
    original, relocated, dependency = (work / name for name in ('original', 'relocated', 'dependency'))
    run('cmake', '--install', str(build), '--prefix', str(original), '--config', cache.get('CMAKE_BUILD_TYPE') or 'Release')
    original.rename(relocated)
    header = Path('include/saitekikuukan.hpp')
    (dependency / header.parent).mkdir(parents=True)
    shutil.move(relocated / header, dependency / header)
    config = next(relocated.rglob('saitekikuukanConfig.cmake')).parent
    destination = dependency / config.relative_to(relocated)
    destination.parent.mkdir(parents=True, exist_ok=True)
    shutil.move(config, destination)

    for package in ('AHO', 'VSL'):
        for export in (relocated / 'share' / package / 'cmake').glob('*Targets*.cmake'):
            text = export.read_text()
            if str(build) in text or cache.get('CMAKE_HOME_DIRECTORY', '\0') in text:
                raise RuntimeError(f'開発ディレクトリがexportに残っています: {export}')

    prefixes = [str(relocated), str(dependency), cache.get('CMAKE_PREFIX_PATH', '')]
    source = copy_gpu_sources(work) if args.gpu else Path(__file__).resolve().parent / 'consumer'
    consumer = work / 'consumer'
    layout = cache.get('VSL_STATIC_LAYOUT', 'OFF')
    options = [f'-DCMAKE_PREFIX_PATH={";".join(prefixes)}', f'-DCHECK_STATIC_LAYOUT={layout}',
               f'-DCHECK_GPU={"ON" if args.gpu else "OFF"}']
    for name in ('CMAKE_CXX_COMPILER', 'CMAKE_BUILD_TYPE', 'CMAKE_OSX_SYSROOT', 'CMAKE_OSX_ARCHITECTURES'):
        if cache.get(name):
            options.append(f'-D{name}={cache[name]}')
    run('cmake', '-S', str(source), '-B', str(consumer), '-G', 'Ninja', *options, *args.cmake_arg)
    if args.gpu:
        check_isolated(consumer, build, cache)
    run('cmake', '--build', str(consumer), '--parallel', '2')
    run('ctest', '--test-dir', str(consumer), '--output-on-failure')
    if layout == 'ON':
        # インストールしたテスト用コピーだけの版・寸法を変え、リンク時に取り違えを検出する。
        header = relocated / 'include/vsl-layout/VSL/utils/static_layout.hpp'
        original_text = header.read_text()
        try:
            for kind in ('Buffer', 'Image', 'Sampler'):
                declaration = re.search(rf'ImplLayout<impl::{kind}Impl, (\d+), (\d+), (\d+)>', original_text)
                revision, size, alignment = map(int, declaration.groups())
                for version, stride in ((revision + 1, size), (revision, size + alignment)):
                    changed = f'ImplLayout<impl::{kind}Impl, {version}, {stride}, {alignment}>'
                    header.write_text(original_text.replace(declaration.group(), changed))
                    result = subprocess.run(['cmake', '--build', str(consumer), '--target', 'layout-consumer'],
                                            capture_output=True, text=True)
                    if not result.returncode or 'SlotOperations' not in result.stdout + result.stderr:
                        raise RuntimeError(f'{kind} の配置の不一致をリンク時に拒否できませんでした\n{result.stdout}{result.stderr}')
        finally:
            header.write_text(original_text)
    print(f'Relocated package verified: {work}')


if __name__ == '__main__':
    main()

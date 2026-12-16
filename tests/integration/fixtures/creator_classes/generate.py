"""Regenerate ABC-only preparation fixtures; never imported by production."""
from pathlib import Path
import argparse
import subprocess
compiler=Path('/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc')
root=Path(__file__).resolve().parent
parser = argparse.ArgumentParser()
parser.add_argument('--opt-level', type=int, choices=(0, 1), default=0)
level = parser.parse_args().opt_level
output = root / 'O1' if level else root
output.mkdir(exist_ok=True)


def compile_module(name):
    subprocess.run([str(compiler), '--module', '--merge-abc', f'--opt-level={level}',
                    f'--record-name={name}', f'--source-file={name}.js',
                    '--output', str(output / f'{name}.abc'), str(root / f'{name}.js')], check=True)


for shape in ('width','depth'):
    for count in (200,201,400,800):
        name=f'{shape}{count}'
        if shape=='width':
            source='export function run() {\n'+''.join(f'class C{i} {{}}\n' for i in range(count))+f'return C{count-1};\n}}\n'
        else:
            source='export '+''.join(f'function f{i}() {{\n' for i in range(count))+'class End {}\nreturn End;\n}\n'+''.join(f'return f{i+1};\n}}\n' for i in reversed(range(count-1)))
        path=root/(name+'.js');path.write_text(source)
        compile_module(name)

# A class-member family root is also a normal descendant creator.
compile_module('member')

# Requirements-only proof fixtures; these do not authorize source publication.
for shape in ('forwardwidth','forwarddepth'):
    for count in (200,201,400,800):
        name=f'{shape}{count}'
        if shape=='forwardwidth':
            body=''.join(f'class C{i} {{ read() {{ return value; }} }}\n' for i in range(count))+f'return C{count-1};\n'
        else:
            nested=''.join(f'function f{i}() {{\n' for i in range(count))+'return value;\n}\n'+''.join(f'return f{i+1};\n}}\n' for i in reversed(range(count-1)))
            body='return class { read() {\n'+nested+'return f0;\n} };\n'
        path=root/(name+'.js');path.write_text('export function outer(value) { return function factory() {\n'+body+'}; }\n')
        compile_module(name)
compile_module('forward')

# Production closed descendant classes and explicit unsupported obligations.
for name in ('closed', 'deferred', 'heritage', 'nested'):
    compile_module(name)

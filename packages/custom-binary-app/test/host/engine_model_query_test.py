#!/usr/bin/env python3
"""Compile the engine's synchronous read wrappers against local model API mocks."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile


def substitute_model_api(source):
    replacements = {
        'OFF_ParamList_ctor': 'construct',
        'OFF_ParamList_dtor': 'destroy',
        'OFF_ParamList_add': 'add',
        'OFF_IntParam_ctor': 'integer',
        'OFF_getModelInfo': 'query',
        'OFF_ParamList_get': 'get',
    }
    for symbol, function in replacements.items():
        expression = r'\(\((?:libObj_|libObj|vu_|vu)\s*\+\s*' + symbol + r'\)\s*\|\s*1\)'
        source, replaced = re.subn(expression, f'(reinterpret_cast<unsigned long>(&fake::{function}))', source)
        if not replaced and symbol != 'OFF_ParamList_get':
            raise ValueError(f'Native call binding not found for {symbol}')
    source = re.sub(r'\(\(vu_ \+ \(boolean \? OFF_BoolParam_get : OFF_ParamList_get\)\) \| 1\)',
                    '(reinterpret_cast<unsigned long>(boolean ? &fake::getBool : &fake::get))', source)
    getter = '((vu_ + getter) | 1)'
    if getter not in source:
        raise ValueError('Native typed getter binding not found')
    return source.replace(getter, '(reinterpret_cast<unsigned long>('
                          'getter == OFF_BoolParam_get ? &fake::getBool : &fake::get))')


def main():
    tests = Path(__file__).resolve().parent
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--package', type=Path, default=tests.parents[1])
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    package = args.package.resolve()
    source = (package / 'platform/a5000-inproc/engine.h').read_text()
    with tempfile.TemporaryDirectory(prefix='a5k-model-query-') as tmp:
        tmp = Path(tmp)
        (tmp / 'engine_fake.h').write_text(substitute_model_api(source))
        program = tmp / 'engine-model-query-test'
        flags = ['-fsanitize=address,undefined', '-fno-omit-frame-pointer'] if args.sanitize else []
        subprocess.run([os.environ.get('CXX', 'g++'), '-std=c++11', '-O1', '-g', *flags,
                        '-I', str(tmp), '-I', str(package / 'uicore/include'),
                        str(tests / 'engine_model_query_test.cpp'), '-o', str(program)], check=True)
        env = dict(os.environ)
        if args.sanitize:
            env['ASAN_OPTIONS'] = 'detect_leaks=1'
        subprocess.run([str(program)], check=True, env=env)


if __name__ == '__main__':
    main()

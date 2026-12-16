#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Check original Ark spread dispatch when recompiling a recovered script."""

import argparse
import json
from pathlib import Path
import re
import subprocess
import tempfile


COMPILER = ("/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/ets/"
            "build-tools/ets-loader/bin/ark/build-mac/bin/es2abc")
SPREAD = '''"use strict";
function constructParam(ctor, values) { return new ctor(...values); }
function constructMember(provider, values) { return new provider.ctor(...values); }
function constructCaught(ctor, values) {
  try { return new ctor('prefix', ...values); }
  catch (error) { return error; }
}
function constructCaptured(ctor) {
  return function (values) { return new ctor(...values); };
}
function constructSelected(choose, first, second, values) {
  return new (choose ? first : second)(...values);
}
class Factory {
  construct(ctor, values) { return new ctor(...values); }
}
'''
ORDINARY = '''"use strict";
function constructOrdinary(ctor, value) { return new ctor(value); }
'''
TDZ = '''
function checkTdz(visit) {
  try { return waiting; let waiting; }
  catch (error) { return visit(error); }
}
'''
ENTRY = '''"use strict";
new globalThis.constructEntry(...globalThis.constructArguments);
'''
ENTRY_SETUP = '''
globalThis.constructEntry = function (value) {
  globalThis.abcdOracleTrace = JSON.stringify([value, new.target === globalThis.constructEntry]);
};
globalThis.constructArguments = [17];
'''
OBSERVE = '''
const events = [];
const failure = {};
function Known(...values) {
  events.push(['construct', new.target === Known, values]);
  this.values = values;
}
function iterable(fail) {
  return {
    [Symbol.iterator]() {
      events.push('iterator');
      let done = false;
      return {next() {
        events.push('next');
        if (fail) throw failure;
        const result = {done, value: 7};
        done = true;
        return result;
      }};
    },
  };
}
const provider = {get ctor() { events.push('read'); return Known; }};
const badProvider = {get ctor() { events.push('throw-read'); throw failure; }};
const arrow = () => {};
const proxy = new Proxy(arrow, {
  get construct() {
    events.push('trap');
    return (target, args, newTarget) => ({target: target === arrow, args, self: newTarget === proxy});
  },
});
const constructed = [constructParam(Known, iterable(false)).values,
  constructMember(provider, iterable(false)).values,
  constructCaught(Known, iterable(false)).values,
  constructCaught(Known, iterable(true)) === failure,
  constructCaptured(Known)(iterable(false)).values,
  constructSelected(false, arrow, Known, iterable(false)).values,
  new Factory().construct(Known, iterable(false)).values];
try { constructMember(badProvider, iterable(false)); }
catch (error) { constructed.push(error === failure); }
try { constructed.push(constructParam(proxy, iterable(false))); }
catch (error) { constructed.push(error.name); }
globalThis.abcdOracleTrace = JSON.stringify({constructed, events});
'''
OBSERVE_TDZ = '''
const originalReferenceError = globalThis.ReferenceError;
globalThis.ReferenceError = () => { throw new Error('unexpected constructor lookup'); };
try {
  const result = JSON.parse(globalThis.abcdOracleTrace);
  result.tdz = checkTdz(error => [error instanceof originalReferenceError,
    error.message.includes('waiting')]);
  globalThis.abcdOracleTrace = JSON.stringify(result);
} finally { globalThis.ReferenceError = originalReferenceError; }
'''


def run(*command):
    return subprocess.run(command, check=True, text=True, capture_output=True,
                          timeout=30).stdout


def compile_script(source, abc, optimization):
    extension = 'js' if source.suffix == '.js' else 'ts'
    return run(COMPILER, f'--extension={extension}', '--target-api-version=24',
               f'--opt-level={optimization}', '--dump-assembly', f'--output={abc}', source)


def read_record(engine, abc, output):
    run(engine, abc, output, '--debug-artifacts', '--workers', '8')
    records = [row for row in json.loads((output / 'manifest.json').read_text())['records']
               if row['source_status'] != 2]
    assert len(records) == 1, records
    return records[0]


def observe(node, oracle, source, optimization, setup='', tail=OBSERVE):
    combined = source.with_name(source.stem + '-observe' + source.suffix)
    script = '"use strict";\n' + setup + source.read_text() + tail
    combined.write_text(script)
    node_trace = json.loads(run(node, '-e', script + '\nconsole.log(abcdOracleTrace);\n'))
    if not oracle:
        return node_trace, None
    abc = combined.with_suffix('.abc')
    compile_script(combined, abc, optimization)
    prefix = 'ABCD-ARK-TRACE '
    traces = [json.loads(line.removeprefix(prefix)) for line in run(oracle, abc).splitlines()
              if line.startswith(prefix)]
    assert len(traces) == 1, traces
    return node_trace, traces[0]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('engine', type=Path)
    parser.add_argument('node')
    parser.add_argument('output', type=Path)
    parser.add_argument('--ark-oracle', type=Path)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    spreads = re.compile(r'^\s*newobjapply\b', re.MULTILINE)
    named_tdz = re.compile(r'throw\.undefinedifholewithname[^\n]*waiting')
    with tempfile.TemporaryDirectory(dir=args.output) as tmp:
        root = Path(tmp)
        for optimization in (0, 1, 2):
            for label, source, extension, language, spread_count in (
                ('spread', SPREAD, '.ts', 'arkts', 6),
                ('spread-tdz', SPREAD + TDZ, '.ts', 'arkts', 6),
                ('entry', ENTRY, '.ts', 'arkts', 1),
                ('ordinary', ORDINARY, '.js', 'javascript-script', 0),
            ):
                directory = root / f'{label}-O{optimization}'
                directory.mkdir()
                original = directory / ('input' + extension)
                original.write_text(source)
                abc = directory / 'input.abc'
                assert len(spreads.findall(compile_script(original, abc, optimization))) == spread_count
                output = directory / 'export'
                row = read_record(args.engine, abc, output)
                assert row['source_complete'] and row['source_language'] == language, row
                emitted = output / row['source']
                assert emitted.suffix == ('.ets' if spread_count else '.js'), emitted
                emitted_assembly = compile_script(emitted, directory / 'out.abc', optimization)
                assert len(spreads.findall(emitted_assembly)) == spread_count
                if not spread_count:
                    continue
                if label == 'entry':
                    for source_path in (original, emitted):
                        node_trace, ark_trace = observe(args.node, args.ark_oracle, source_path,
                                                       optimization, ENTRY_SETUP, '')
                        assert node_trace == [17, True], node_trace
                        if args.ark_oracle:
                            assert ark_trace == node_trace, ark_trace
                    continue
                tail = OBSERVE
                if label == 'spread-tdz':
                    assert named_tdz.search(emitted_assembly), emitted_assembly
                    tail += OBSERVE_TDZ
                original_trace, ark_original = observe(args.node, args.ark_oracle, original, optimization, tail=tail)
                emitted_trace, ark_emitted = observe(args.node, args.ark_oracle, emitted, optimization, tail=tail)
                expected = [[7], [7], ['prefix', 7], True, [7], [7], [7], True]
                assert original_trace == emitted_trace and original_trace['constructed'] == expected + ['TypeError'], original_trace
                if label == 'spread-tdz':
                    assert emitted_trace['tdz'] == [True, True], emitted_trace
                if args.ark_oracle:
                    assert ark_original == ark_emitted, (ark_original, ark_emitted)
                    assert ark_original['constructed'] == expected + [{'target': True, 'args': [7], 'self': True}], ark_original
                    assert 'trap' in ark_original['events'] and 'trap' not in original_trace['events']
                    if label == 'spread-tdz':
                        assert ark_emitted['tdz'] == [True, True], ark_emitted
                print(json.dumps({'optimization': optimization, 'native_spread_sites': spread_count,
                                  'node': original_trace, 'ark_previewer': ark_original}))


if __name__ == '__main__':
    main()

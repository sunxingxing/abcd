#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Check original proof invocations from the actual source export path."""
import argparse
from collections import Counter
from hashlib import sha256
import json
from pathlib import Path
import statistics
import subprocess
import tempfile


PROOF_PHASES = {'close_solve', 'port_solve', 'close_reuse', 'close_entries'}


def export(tool, source, method, output, entities=None):
    command = [tool, source, output, '--value-source', '--performance-method', str(method)]
    if entities:
        command.extend(('--entities', entities))
    result = subprocess.run(command, capture_output=True, text=True, check=True)
    rows = [json.loads(line) for line in result.stderr.splitlines() if '"method_performance"' in line]
    assert len(rows) == 1, result.stderr
    profile = rows[0]
    assert profile['method_performance'] == method and not profile['dropped'], profile
    assert profile['samples'], profile
    assert profile['method_wall_ns'] == sum(row['wall_ns'] for row in profile['samples']
                                            if row['phase'] == 'method') > 0, profile
    assert not any({'accounted_peak_bytes', 'retained_bytes', 'charged_work'} & row.keys()
                   for row in profile['samples']), profile
    assert all(row['wall_ns'] >= row['exclusive_wall_ns'] for row in profile['samples']), profile
    assert all(row['cpu_ns'] is None or row['cpu_ns'] >= row['exclusive_cpu_ns']
               for row in profile['samples']), profile
    manifest = json.loads((output / 'manifest.json').read_text())
    record = next(row for row in manifest['records'] if row['entity'] == profile['record'])
    return profile, record, json.loads(result.stdout).get('peak_rss_bytes')


def census(profile):
    return Counter((row['phase'], json.dumps(row['input'], sort_keys=True), row['verification'])
                   for row in profile['samples'] if row['phase'] in PROOF_PHASES and 'input' in row)


def artifacts(output):
    return {str(path.relative_to(output)): sha256(path.read_bytes()).hexdigest()
            for path in sorted(output.rglob('*')) if path.is_file()}


def summarize(profile, rss):
    phases = {}
    for row in profile['samples']:
        stats = phases.setdefault(row['phase'], Counter())
        for key in ('wall_ns', 'exclusive_wall_ns', 'cpu_ns', 'exclusive_cpu_ns'):
            if row.get(key) is not None:
                stats[key] += row[key]
    return {'phases': phases, 'peak_rss_bytes': rss, 'counts': [
        {'phase': key[0], 'identity': json.loads(key[1]), 'verification': key[2], 'count': count}
        for key, count in sorted(census(profile).items())]}


def check(tool, source, method):
    with tempfile.TemporaryDirectory(prefix='abcd-for-of-check-') as directory:
        output = Path(directory) / 'record'
        profile, record, rss = export(tool, source, method, output)
        assert record['source_complete'] and profile['source_status'] == 'complete', record
        counts = census(profile)
        solves = {key: count for key, count in counts.items() if key[0] in ('close_solve', 'port_solve')}
        assert any(key[0] == 'close_solve' and not key[2] for key in solves), solves
        assert any(key[0] == 'close_solve' and key[2] for key in solves), solves
        assert all(count == 1 for count in solves.values()), solves
        # Entry equations depend on the original replay mode and input, not
        # on whether port composition already ran. Count the actual solver.
        entries = {key: count for key, count in counts.items() if key[0] == 'close_entries'}
        assert entries, entries
        if any(key[0] == 'port_solve' for key in solves):
            composed = {key: count for key, count in entries.items() if json.loads(key[1])['replay'] == 1}
            assert composed and all(count == 1 and ('close_entries', key[1], not key[2]) in composed
                                    for key, count in composed.items()), composed
        reused = [key for key in counts if key[0] == 'close_reuse']
        assert reused and all(solves['close_solve', key[1], True] == 1 for key in reused), reused
        print(json.dumps(summarize(profile, rss)))


def compare(baseline, candidate, source, method, out, entities):
    out.mkdir(parents=True, exist_ok=False)
    tools = {'baseline': baseline, 'candidate': candidate}
    samples = {name: [] for name in tools}
    expected_hashes = None
    for index in range(6):  # One untimed warmup, then five interleaved measurements.
        order = list(tools) if index % 2 == 0 else list(reversed(tools))
        for name in order:
            result = out / f'{index}-{name}'
            profile, record, rss = export(tools[name], source, method, result, entities)
            hashes = artifacts(result)
            assert expected_hashes is None or expected_hashes == hashes, (name, index, record)
            expected_hashes = hashes
            (out / f'{index}-{name}.json').write_text(json.dumps(profile, indent=2) + '\n')
            if index:
                samples[name].append(summarize(profile, rss))
    medians = {}
    for name, runs in samples.items():
        observations = {}
        if all(run['peak_rss_bytes'] is not None for run in runs):
            observations['peak_rss_bytes'] = [run['peak_rss_bytes'] for run in runs]
        for phase in sorted(set.union(*(set(run['phases']) for run in runs))):
            for key in ('wall_ns', 'exclusive_wall_ns', 'cpu_ns', 'exclusive_cpu_ns'):
                values = [run['phases'].get(phase, {}).get(key) for run in runs]
                if all(value is not None for value in values):
                    observations[f'{phase}.{key}'] = values
        medians[name] = {key: {'median': statistics.median(values), 'min': min(values), 'max': max(values)}
                         for key, values in observations.items()}
    report = {'method': method, 'record': record['entity'], 'status': profile['source_status'],
              'sha256': profile['sha256'], 'profile': profile['profile'], 'workers': profile['workers'],
              'binary_sha256': {name: sha256(tool.read_bytes()).hexdigest() for name, tool in tools.items()},
              'medians': medians, 'samples': samples, 'artifact_hashes': expected_hashes}
    (out / 'comparison.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps({'status': report['status'], 'method': method, 'medians': medians}))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('tool', type=Path)
    parser.add_argument('source', type=Path)
    parser.add_argument('method', type=int)
    parser.add_argument('--baseline', type=Path)
    parser.add_argument('--output', type=Path)
    parser.add_argument('--entities', type=Path)
    args = parser.parse_args()
    if args.baseline:
        if not args.output:
            parser.error('--baseline requires --output')
        compare(args.baseline, args.tool, args.source, args.method, args.output, args.entities)
    else:
        check(args.tool, args.source, args.method)


if __name__ == '__main__':
    main()

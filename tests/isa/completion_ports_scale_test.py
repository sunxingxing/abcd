#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Owned-body invariance and geometric completion-port proof admission."""
import json
import math
import os
from pathlib import Path
import re
import subprocess
import time
import unittest

from isa_paths import build_dir, tool
ROOT = Path(__file__).resolve().parents[2]
BINARY = Path(os.environ.get('ABCD_COMPLETION_PORTS_TEST', tool(build_dir(), "completion_ports_test")))
FIXTURE = ROOT / 'tests/fixtures/isa/completion_ports/ports-O0.abc'
RETHROWS = FIXTURE.with_name('forwarded_close-O0.abc')

class CompletionPortScale(unittest.TestCase):
 def test_growth_and_invariance(self):
  rows = []
  def run(*args):
   start = time.monotonic()
   result = subprocess.run([str(BINARY), *map(str, args)], capture_output=True, text=True, check=True)
   match = re.search(r'^method=(\d+) entries=(\d+) exits=(\d+) resumes=(\d+) work=(\d+) bytes=(\d+) nodes=(\d+) qualified=(\d+)$', result.stdout, re.M)
   self.assertIsNotNone(match, result.stdout)
   row = dict(zip(('method','entries','exits','resumes','work','bytes','nodes','qualified'), map(int, match.groups())))
   row['seconds'] = round(time.monotonic() - start, 4)
   return row
  base = run()
  forwarded = run(RETHROWS, 'forwardedBranch', 0, 'forward')
  for fixture, target, mode in ((FIXTURE, base, ''), (RETHROWS, forwarded, 'forward')):
   for count in (100, 200, 201, 400, 800):
    row = run(fixture, target['method'], count, mode)
    row['padding'] = count
    for field in ('entries','exits','resumes','qualified'):
     self.assertEqual(row[field], target[field], (field, row, target))
    # Include the failed legacy-control work grant in charged work.
    bound = 4 * target['work'] * row['nodes'] * math.log2(row['nodes'] + 1) / (target['nodes'] * math.log2(target['nodes'] + 1))
    self.assertLessEqual(row['work'], bound, row)
    rows.append(row)
  for count in (200, 201):
   run(FIXTURE, 'caught', count, 'control-structure')
  for variant in ('registers', 'copies', 'split'):
   row = run(FIXTURE, base['method'], 0, variant)
   self.assertEqual(row['entries'], base['entries'], (variant,row))
   row['variant'] = variant
   rows.append(row)
  print(json.dumps({'base':base,'forwarded':forwarded,'measurements':rows}, sort_keys=True))

if __name__ == '__main__': unittest.main()

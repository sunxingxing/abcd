#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Geometric growth of the same certified CFG; includes the 200/201 boundary."""
import json
from pathlib import Path
import re
import subprocess
import unittest
from isa_paths import build_dir, tool
ROOT=Path(__file__).resolve().parents[2]
class Scaling(unittest.TestCase):
    def test_growth(self):
        rows=[]
        for padding in (100, 200, 201, 400, 800):
            text=subprocess.check_output([tool(build_dir(), "iterator_continuation_test"),
                ROOT/'tests/fixtures/isa/iterator_continuation/choose-O0.abc', 'choose', str(padding)],text=True)
            row={k:int(v) for k,v in re.findall(r'(\w+)=(\d+)',text)}
            row['padding'] = padding
            rows.append(row)
        for a,b in zip(rows,rows[1:]):
            # Padding cannot turn ordinary control into a continuation retry.
            self.assertEqual(a['continuations'], b['continuations'])
            self.assertEqual(a['cuts'], b['cuts'])
            self.assertEqual(b['nodes'] - a['nodes'], 2 * (b['padding'] - a['padding']))
            # The direct proof emits no continuation plan or retry metrics.
            if not a['continuations']:
                self.assertEqual(a['cuts'], 0)
                continue
            # A sparse constant-domain query plus shared sorting/indexing.
            ratio=b['nodes']/a['nodes']
            self.assertLessEqual(b['work'],a['work']*max(1.1,ratio*1.35))
            self.assertLessEqual(b['bytes'],a['bytes']*max(1.1,ratio*1.15))
        print(json.dumps(rows))
if __name__=='__main__': unittest.main()

#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Compile authored loops and check how renewal evidence grows with lexical cells."""
import json
from pathlib import Path
import subprocess
import tempfile
import time
import argparse
from isa_paths import build_dir, tool
ROOT = Path(__file__).resolve().parents[2]
BUILD = build_dir()
from sdk_tools import COMPILER
if not COMPILER.is_file():
    print(f'Missing SDK tool: {COMPILER}')
    raise SystemExit(77)
parser = argparse.ArgumentParser()
parser.add_argument('--opt-level', type=int, choices=(0, 1), default=0)
level = parser.parse_args().opt_level
rows = []
with tempfile.TemporaryDirectory() as temporary:
 directory = Path(temporary)
 for count in (100, 200, 201, 400, 800):
  source, abc = directory / 'scale.js', directory / 'scale.abc'
  declarations = ''.join(f'let x{i} = {i};' for i in range(count))
  captures = ','.join(f'x{i}' for i in range(count))
  source.write_text(f'export async function scale(keep){{for(let i=0;i<3;i++){{{declarations}keep(()=>[{captures}]);}}await 0;}}\n')
  subprocess.run([COMPILER,'--module','--merge-abc','--extension=js','--record-name=renewal_scale','--source-file=scale.js','--output='+str(abc),f'--opt-level={level}',str(source)],check=True,capture_output=True)
  start = time.monotonic()
  output = subprocess.check_output([tool(BUILD, "environment_renewal_test"),abc],text=True)
  elapsed = time.monotonic() - start
  records = [dict(item.split('=',1) for item in line.split()) for line in output.splitlines() if 'frame_phases=' in line]
  assert len(records) == 1, output
  record = records[0]
  assert int(record['events']) == 1, record
  assert int(record['transfers']) == int(record['resets']) == count, record
  assert int(record['frame_phases']) == int(record['flow_phases']) > 0, record
  rows.append({'cells':count,'frame_phases':int(record['frame_phases']),
               'token_inputs':int(record['token_inputs']),'seconds':round(elapsed,4)})
 first = rows[0]
 for row in rows:
  assert row['token_inputs'] == first['token_inputs'] > 0, rows
print(json.dumps({'optimization':level,'cases':len(rows),'rows':rows}))

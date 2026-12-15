// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import {pathToFileURL} from 'node:url';

const {run} = await import(pathToFileURL(process.argv[2]));
globalThis.abcdOracleConstructor = run;
await import('./relay_closed_gate.js');
await new Promise(resolve => setImmediate(resolve));
console.log(globalThis.abcdOracleTrace);

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import {readFileSync} from 'node:fs';
import {verifyNavigationBatch} from './navigation_graph_state.mjs';

const {sources, reference, request} = JSON.parse(readFileSync(0, 'utf8'));
process.stdout.write(JSON.stringify(await verifyNavigationBatch(sources, reference, request)));

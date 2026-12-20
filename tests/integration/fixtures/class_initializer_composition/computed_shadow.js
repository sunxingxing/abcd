// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import {Reflect} from 'external-key-provider';
export class C {
  [Reflect.select()] = 3;
}

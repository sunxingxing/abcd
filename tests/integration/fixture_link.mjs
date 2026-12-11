// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

// SDK-resolved fixture OHMURLs map to source package paths.
export function fixtureRequest(request) {
  const match = /^@normalized:N&&&([^&]+)&[^&]*$/.exec(request);
  return match ? match[1] : request;
}
export function fixtureRequestAliases(requests) {
  // Only a unique request can be abbreviated. Keep versions and an existing
  // bare request distinct even when they have the same package path.
  const aliases = new Map();
  const occupied = new Set();
  for (const request of new Set(requests)) {
    const path = fixtureRequest(request);
    if (occupied.has(path)) aliases.delete(path);
    else if (path !== request) aliases.set(path, request);
    occupied.add(path);
  }
  return aliases;
}
export function linkFixture(module, resolve) {
  return module.link((request, ...args) => resolve(fixtureRequest(request), ...args));
}

// SDK-resolved fixture OHMURLs map to source package paths.
export function fixtureRequest(request) {
  const match = /^@normalized:N&&&([^&]+)&[^&]*$/.exec(request);
  return match ? match[1] : request;
}
export function linkFixture(module, resolve) {
  return module.link((request, ...args) => resolve(fixtureRequest(request), ...args));
}

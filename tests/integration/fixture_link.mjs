// Some paired fixture sources retain SDK-resolved OHMURLs. Resolve those
// fixture requests and the emitted package paths against the same test modules.
export function linkFixture(module, resolve) {
  return module.link((request, ...args) => {
    const match = /^@normalized:N&&&([^&]+)&[^&]*$/.exec(request);
    return resolve(match ? match[1] : request, ...args);
  });
}

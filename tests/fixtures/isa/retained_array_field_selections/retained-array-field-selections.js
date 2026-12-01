export function build(cfg) {
  const cap = cfg.first ? null : 224;
  cfg.observe(cap);
  return [
    {label: "first", group: {kind: "token", get tag() { return typeof globalThis.echoToken === "function" ? globalThis.echoToken(this) : -1; }, entries: ["a"]}, style: cfg.theme.a},
    {label: "middle", group: cfg.first
      ? {kind: "token", get tag() { return typeof globalThis.echoToken === "function" ? globalThis.echoToken(this) : -1; }, entries: ["b"]}
      : {kind: "token", get tag() { return typeof globalThis.echoToken === "function" ? globalThis.echoToken(this) : -1; }, entries: ["c"]}, style: cfg.theme.b},
    {label: "last", group: {kind: "token", get tag() { return typeof globalThis.echoToken === "function" ? globalThis.echoToken(this) : -1; }, entries: ["e"]}, style: cfg.theme.c},
  ];
}

export class Derived extends GlobalBase {
  constructor(cfg) {
    super();
    this.first = cfg.first;
    this.options = [
      {label: "first", group: {kind: "token", get tag() { return typeof globalThis.echoToken === "function" ? globalThis.echoToken(this) : -1; }, entries: ["a"]}, style: cfg.theme.a},
      {label: "middle", group: this.first
        ? {kind: "token", get tag() { return typeof globalThis.echoToken === "function" ? globalThis.echoToken(this) : -1; }, entries: ["b"]}
        : {kind: "token", get tag() { return typeof globalThis.echoToken === "function" ? globalThis.echoToken(this) : -1; }, entries: ["c"]}, style: cfg.theme.b},
      {label: "last", group: {kind: "token", get tag() { return typeof globalThis.echoToken === "function" ? globalThis.echoToken(this) : -1; }, entries: ["e"]}, style: cfg.theme.c},
    ];
  }
}

export function completeLiteral(cfg) {
  return [
    {label: "first", group: cfg.first ? {tag: 1, entries: [1, 2]} : {tag: 2, entries: [3, 4]}, style: cfg.theme.a},
    {label: "second", group: cfg.second ? {tag: 3, entries: [5, 6]} : {tag: 4, entries: [7, 8]}, style: cfg.theme.b},
  ];
}

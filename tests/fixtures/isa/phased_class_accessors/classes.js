// Classes with accessors and static fields in a module entry that also has a
// top-level try/catch (a phased creator, like injected module prologues).
export class Result {
  get size() { return Result.SUCCESS + this.extra; }
  set size(v) { this.extra = v; }
  get ok() { return this.size > Result.SUCCESS; }
  static SUCCESS = 100;
}
export class Plain { get name() { return 'plain'; } static k = 1; }
export const state = [];
try { state.push(Result.SUCCESS, Plain.k); } catch (e) { state.push('caught'); }

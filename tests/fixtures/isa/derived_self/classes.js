// Derived classes that refer to their own name. The heritage is evaluated
// inside the fresh class scope, before the class binding is initialized.
class Base { constructor(...args) { this.args = args; } static tag() { return 'base'; } }
export class Plain extends Base { static kind = 'plain'; static make(x) { return new Plain(x); } }
export class Two extends Base { static k = 2; m() { return Two; } }

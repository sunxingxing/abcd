// A static field that calls an inherited static method through its own name.
class Base { constructor(...args) { this.args = args; } static tag() { return 'base'; } }
export class Tagged extends Base { static made = Tagged.tag(); static make() { return new Tagged(3); } }

import { first, second } from "./dependency.js";

export async function run(input, owner, n) {
  try {
    await input.wait();
    let flag = input.flag;
    return owner.call({
      before: input.start,
      rows: [
        {
          value: !flag || flag === "x" || flag === "y"
            ? { a: -n, tail: ["yes"], last: input.yes }
            : { a: -n, tail: ["no"], last: input.no, first, second },
          action: () => flag,
        },
        { value: { a: -n, tail: ["end"], last: input.end }, action: () => flag },
      ],
      after: input.stop,
    });
  } catch (error) {
    return error;
  }
}

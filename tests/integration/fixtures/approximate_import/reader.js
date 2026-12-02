import { table } from '@normalized:N&&&approx_exporter&1.0.0';

export function read(index) {
  return table[index];
}

export function guarded(index) {
  return table[index];
}

export function caught(index) {
  try {
    return table[index];
  } catch (error) {
    return error.name;
  }
}

export async function later(index) {
  return table[index];
}

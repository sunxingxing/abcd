class Marker {
  #seen = true;
  static contains(candidate) { return #seen in candidate; }
}
export function create() { return Marker; }

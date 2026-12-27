// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "routes.h"

Word travel_time(const Road* road) { return road->time; }
Word economical(const Road* road) { return road->time + 4 * road->toll; }
Word avoid_tolls(const Road* road) { return road->toll ? ~0u : road->time; }
Word next_seed(Word state) { return state * 1103515245u + 12345u; }
Word distance_hash(Word city, Word distance) { return (city * 65537u) ^ (distance * 257u); }
Word safe_sum(Word distance, Word cost) {
  return cost > ~distance ? ~0u : distance + cost;
}
Word preferred(Word a, Word b) { return a > b ? a : b; }

void record_distance(Summary* summary, Word city, Word distance) {
  ++summary->reached;
  summary->total += distance;
  summary->farthest = preferred(distance, summary->farthest);
  summary->checksum ^= distance_hash(city, distance);
}

// The destination can alias either input.
void merge_summary(Summary* out, const Summary* left, const Summary* right) {
  out->reached = left->reached + right->reached;
  out->total = left->total + right->total;
  out->farthest = preferred(left->farthest, right->farthest);
  out->checksum = left->checksum ^ right->checksum;
}

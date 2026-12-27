// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "routes.h"

Word network_open(Network* network, Word cities) {
  network->cities = cities;
  network->count = 0;
  network->capacity = 6 * cities;
  void* heads = allocate_pages(cities * sizeof(Word));
  if (!heads) return 0;
  void* roads = allocate_pages(network->capacity * sizeof(Road));
  if (!roads) {
    release_pages(heads, cities * sizeof(Word));
    return 0;
  }
  network->heads = ARRAY(Word, heads, cities);
  network->roads = ARRAY(Road, roads, network->capacity);
  for (Word i = 0; i < cities; ++i) network->heads[i] = ~0u;
  return 1;
}

void network_close(Network* network) {
  release_pages(network->roads, network->capacity * sizeof(Road));
  release_pages(network->heads, network->cities * sizeof(Word));
}

Word connect_road(Network* network, Word from, Word to, Word time, Word toll) {
  if (network->count == network->capacity || from >= network->cities ||
      to >= network->cities || time == 0) return 0;
  Road* edge = network->roads + network->count;
  edge->destination = to;
  edge->time = time;
  edge->toll = toll;
  edge->next = network->heads[from];
  network->heads[from] = network->count++;
  return 1;
}

Word build_region(Network* network, Word first, Word count, Word seed) {
  for (Word i = 0; i < count; ++i) {
    if (!connect_road(network, first + i, first + (i + 1) % count, 100, 0)) return 0;
    for (Word j = 0; j < 5; ++j) {
      seed = next_seed(seed);
      Word to = (seed >> 8) % count;
      if (!connect_road(network, first + i, first + to, 1 + (seed & 127), seed >> 28))
        return 0;
    }
  }
  return 1;
}

Word populate(Network* network, Word seed) {
  Word split = seed % 2 ? network->cities : network->cities / 2;
  return build_region(network, 0, split, seed) &&
         build_region(network, split, network->cities - split, seed + 1);
}

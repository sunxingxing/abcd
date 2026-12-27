// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "routes.h"

Word relax(Frontier* queue, const Road* road, Word distance, Cost cost) {
  return improve(queue, road->destination, safe_sum(distance, cost(road)));
}

void shortest_paths(const Network* network, Frontier* queue, Word start, Cost cost) {
  frontier_reset(queue);
  improve(queue, start, 0);
  while (queue->count != 0) {
    Word from = take_nearest(queue);
    Word distance = queue->distance[from];
    for (Word i = network->heads[from]; i != ~0u; i = network->roads[i].next)
      relax(queue, &network->roads[i], distance, cost);
  }
}

void summarize(const Frontier* queue, Summary* result, Visit visit) {
  result->reached = result->farthest = result->total = result->checksum = 0;
  for (Word i = 0; i < queue->capacity; ++i)
    if (queue->distance[i] != ~0u) visit(result, i, queue->distance[i]);
}

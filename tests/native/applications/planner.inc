// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "routes.h"

Word plan_routes(const Network* network, Word seed, Summary* result) {
  Frontier queue;
  if (!frontier_open(&queue, network->cities)) return 0;
  static const Cost policies[] = {travel_time, economical, avoid_tolls};
  for (Word i = 0; i < 3; ++i) {
    Word start = (seed + i * 97) % network->cities;
    shortest_paths(network, &queue, start, policies[i]);
    Summary current;
    summarize(&queue, &current, record_distance);
    if (i == 0) {
      result->reached = current.reached;
      result->total = current.total;
      result->farthest = current.farthest;
      result->checksum = current.checksum;
    } else if (i == 1) {
      merge_summary(result, result, &current);
    } else {
      merge_summary(result, &current, result);
    }
  }
  frontier_close(&queue);
  return 1;
}

Word simulate(Word batch, Summary* result) {
  Network network;
  if (!network_open(&network, 17 + batch * 113)) return 0;
  Word seed = batch * 991 + 37;
  Word ok = populate(&network, seed) && plan_routes(&network, seed, result);
  network_close(&network);
  return ok;
}

void run(Word* output) {
  for (Word i = 0; i < 16; ++i) {
    Summary result;
    output[0] = simulate(i, &result);
    if (!output[0]) return;
    output[1] = result.reached;
    output[2] = result.farthest;
    output[3] = result.total;
    output[4] = result.checksum;
    output += 5;
  }
}

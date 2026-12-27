// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "routes.h"

Word frontier_open(Frontier* queue, Word capacity) {
  void* arena = allocate_pages(3 * capacity * sizeof(Word));
  if (!arena) return 0;
  queue->items = ARRAY(Word, arena, 3 * capacity);
  queue->position = queue->items + capacity;
  queue->distance = queue->position + capacity;
  queue->capacity = capacity;
  return 1;
}

void frontier_close(Frontier* queue) {
  release_pages(queue->items, 3 * queue->capacity * sizeof(Word));
}

void frontier_reset(Frontier* queue) {
  queue->count = 0;
  for (Word i = 0; i < queue->capacity; ++i) {
    queue->position[i] = ~0u;
    queue->distance[i] = ~0u;
  }
}

Word precedes(const Frontier* queue, Word a, Word b) {
  return queue->distance[queue->items[a]] < queue->distance[queue->items[b]];
}

void swap_positions(Frontier* queue, Word a, Word b) {
  Word left = queue->items[a], right = queue->items[b];
  queue->items[a] = right;
  queue->items[b] = left;
  queue->position[left] = b;
  queue->position[right] = a;
}

void rise(Frontier* queue, Word index) {
  while (index) {
    Word parent = (index - 1) / 2;
    if (!precedes(queue, index, parent)) break;
    swap_positions(queue, index, parent);
    index = parent;
  }
}

void sink(Frontier* queue, Word index) {
  while (2 * index + 1 < queue->count) {
    Word child = 2 * index + 1;
    if (child + 1 < queue->count && precedes(queue, child + 1, child)) ++child;
    if (!precedes(queue, child, index)) break;
    swap_positions(queue, child, index);
    index = child;
  }
}

Word improve(Frontier* queue, Word city, Word distance) {
  if (distance >= queue->distance[city]) return 0;
  queue->distance[city] = distance;
  if (queue->position[city] == ~0u) {
    queue->position[city] = queue->count;
    queue->items[queue->count++] = city;
  }
  rise(queue, queue->position[city]);
  return 1;
}

Word take_nearest(Frontier* queue) {
  Word city = queue->items[0];
  --queue->count;
  swap_positions(queue, 0, queue->count);
  queue->position[city] = ~0u;
  sink(queue, 0);
  return city;
}

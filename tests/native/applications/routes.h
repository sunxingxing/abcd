// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#ifdef __cplusplus
inline void* operator new[](unsigned long, void* p) noexcept { return p; }
#define ARRAY(type, p, count) new (p) type[count]
extern "C" {
#else
#define ARRAY(type, p, count) ((type*)(p))
#endif

typedef unsigned Word;
typedef unsigned long Size;
typedef struct {
  Word destination, time, toll, next;
} Road;
typedef struct {
  Word* heads;
  Road* roads;
  Word cities, count, capacity;
} Network;
typedef struct {
  Word* items;
  Word* position;
  Word* distance;
  Word count, capacity;
} Frontier;
typedef struct {
  Word reached, farthest, total, checksum;
} Summary;
typedef Word (*Cost)(const Road*);
typedef void (*Visit)(Summary*, Word, Word);

void* allocate_pages(Size bytes);
void release_pages(void* p, Size bytes);
Word network_open(Network* network, Word cities);
void network_close(Network* network);
Word connect_road(Network* network, Word from, Word to, Word time, Word toll);
Word build_region(Network* network, Word first, Word count, Word seed);
Word populate(Network* network, Word seed);
Word frontier_open(Frontier* queue, Word capacity);
void frontier_close(Frontier* queue);
void frontier_reset(Frontier* queue);
Word precedes(const Frontier* queue, Word a, Word b);
void swap_positions(Frontier* queue, Word a, Word b);
void rise(Frontier* queue, Word index);
void sink(Frontier* queue, Word index);
Word improve(Frontier* queue, Word city, Word distance);
Word take_nearest(Frontier* queue);
Word travel_time(const Road* road);
Word economical(const Road* road);
Word avoid_tolls(const Road* road);
Word next_seed(Word state);
Word distance_hash(Word city, Word distance);
Word safe_sum(Word distance, Word cost);
Word preferred(Word a, Word b);
void record_distance(Summary* summary, Word city, Word distance);
void merge_summary(Summary* out, const Summary* left, const Summary* right);
Word relax(Frontier* queue, const Road* road, Word distance, Cost cost);
void shortest_paths(const Network* network, Frontier* queue, Word start, Cost cost);
void summarize(const Frontier* queue, Summary* result, Visit visit);
Word plan_routes(const Network* network, Word seed, Summary* result);
Word simulate(Word batch, Summary* result);
void run(Word* output);
#ifdef __cplusplus
}
#endif

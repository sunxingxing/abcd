# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Independent trap routing tables for generated memory operations."""
from pathlib import Path
import subprocess

import elf_cli as cli


# Four exception levels and eleven binary inputs. Each probe traverses
# the whole table, including combinations not present on a given device.
STATES = 1 << 13


def guarded_route(index, request):
    level = index & 3
    el2, route, el3, host, nv, nv1, uao, override, enabled, fine, trap = (
        bool(index & (1 << bit)) for bit in range(2, 13))
    privileged = (False, nv and nv1, not host, True)[level]
    effective = level if not request or privileged or uao and override else 0
    destination = 0
    if effective == level:
        if enabled:
            if level == 1 and el2 and trap and (fine or not el3):
                destination = 2
        else:
            destination = (2 if el2 and route else 1, 1, 2, 3)[level]
    return destination | (effective << 4)


def block_route(index, access_data):
    level = index & 3
    el2, route, el3, host, user1, user2, extended, guest, allow, priority, undef = (
        bool(index & (1 << bit)) for bit in range(2, 13))
    # Apply lower-priority decisions first. Four denotes UNDEFINED.
    restricted = access_data and el3 and level < 3 and not allow
    result = (4 if undef else 3) if restricted else 0
    if level in (0, 1) and el2 and not (extended and guest) and not (level == 0 and host):
        result = 2
    if level == 0 and not (user2 if host else user1):
        result = 2 if host or (el2 and route) else 1
    return 4 if restricted and priority else result


def run(compiler, name, route):
    table = bytes(route(index, flag) for flag in (False, True) for index in range(STATES))
    cli.call("ccache", compiler, "-std=c++20", "-I", str(Path(__file__).resolve().parents[2]/"include"),
             "-c", name+".cc", "-o", name+"_host.o")
    cli.call(compiler, name+"_host.o", "-o", name+"_host")
    subprocess.run(["./"+name+"_host"], cwd=cli.root, input=table, check=True)


HEADER = r"""
#include <cstdlib>
#include <array>
#include <cstdio>
#include "abcd/arm64/memory_controls.h"
using namespace abcd::arm64;
constexpr unsigned states = 8192;
unsigned char routes[2][states];
void read_routes() {
    if(std::fread(routes,1,sizeof(routes),stdin)!=sizeof(routes)) std::abort();
}
struct Mode {
    unsigned index;
    bool bit(unsigned n) const { return (index & (1u << n)) != 0; }
    AccessContext access() const {
        return {ExceptionLevel(index & 3),std::uint8_t((index>>6)&3),bit(5),bit(8),bit(9)};
    }
    MemoryTrapControls traps() const { return {bit(2),bit(3),bit(4)}; }
};
"""

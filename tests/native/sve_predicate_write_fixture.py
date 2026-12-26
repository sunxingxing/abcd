# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0


def partitions(count):
    if not count:
        yield ()
    else:
        for prefix in partitions(count - 1):
            for label in range(max(prefix, default=-1) + 2):
                yield (*prefix, label)

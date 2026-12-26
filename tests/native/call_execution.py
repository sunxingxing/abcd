# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Self-built statically linked calls. Compare return addresses as data too."""
from pathlib import Path
import shutil
import sys
import tempfile

import elf_cli as cli
import authenticated_branch_execution
import link_execution
import pointer_execution


if __name__ == "__main__":
    cli.cli = Path(sys.argv[1]).resolve()
    for tool in ("ccache","aarch64-linux-gnu-gcc","aarch64-linux-gnu-ld","qemu-aarch64"):
        if not shutil.which(tool):
            print("missing", tool)
            sys.exit(77)
    with tempfile.TemporaryDirectory() as work:
        cli.root = Path(work)
        pointer_execution.verify(sys.argv[2])
        link_execution.verify(sys.argv[2])
        authenticated_branch_execution.verify(sys.argv[2])

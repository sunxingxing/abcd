#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Fetch the pinned generator inputs for a clean release build."""

from argparse import ArgumentParser
from pathlib import Path
from urllib.request import urlopen


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    destination = parser.parse_args().directory
    # CMake checks the ISA generator and JSON implementation hashes against
    # the repository pins before it compiles anything.
    dependencies = (
        (
            "runtime-core", "arkcompiler_runtime_core", "3e147bb76e0b622cc2e4399ef954b030c0639691",
            ("isa/gen.rb", "isa/isapi.rb", "isa/isa.yaml"),
        ),
        (
            "json", "third_party_json", "82f689380591b58b99578e6744a4f5afd2162084",
            ("single_include/nlohmann/json.hpp", "single_include/nlohmann/json_fwd.hpp"),
        ),
    )
    for directory, repository, revision, files in dependencies:
        for file in files:
            path = destination / directory / file
            path.parent.mkdir(parents=True, exist_ok=True)
            url = f"https://raw.githubusercontent.com/openharmony/{repository}/{revision}/{file}"
            with urlopen(url, timeout=45) as response:
                path.write_bytes(response.read())


if __name__ == "__main__":
    main()

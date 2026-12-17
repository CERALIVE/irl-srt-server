#!/bin/sh
# LLVM 14's clang-tidy-diff.py forwards stderr but ignores the child exit code.
clang-tidy "$@" || {
    echo "clang-tidy: error: exited with status $?" >&2
    exit 1
}

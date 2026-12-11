#!/bin/sh
# Build Google TCMalloc (with Temeraire, its hugepage-aware allocator) as a
# shared library for LD_PRELOAD. TCMalloc has no releases, so we pin a commit.
# Upstream targets are static, so an extra BUILD file wraps //tcmalloc in a
# shared cc_binary.
#
#   scripts/build_tcmalloc.sh [SRC_DIR] [OUTPUT]
#
# Needs git and bazelisk (https://github.com/bazelbuild/bazelisk) in PATH or
# in $BAZELISK. Defaults: SRC_DIR=~/deps/tcmalloc,
# OUTPUT=~/deps/lib/libtcmalloc-google-0013495e.so (run_benchmark.py's default).
set -eu

COMMIT=0013495e3348be7488a2e2652ab8826a3bd40327
SRC=${1:-$HOME/deps/tcmalloc}
OUT=${2:-$HOME/deps/lib/libtcmalloc-google-0013495e.so}
BAZELISK=${BAZELISK:-bazelisk}

if [ ! -d "$SRC/.git" ]; then
	git clone https://github.com/google/tcmalloc.git "$SRC"
fi
git -C "$SRC" fetch --quiet origin
git -C "$SRC" checkout --quiet "$COMMIT"

mkdir -p "$SRC/preload"
cat > "$SRC/preload/BUILD" <<'EOF'
# Out-of-tree target (not part of upstream TCMalloc): shared object for LD_PRELOAD.
load("@rules_cc//cc:cc_binary.bzl", "cc_binary")
cc_binary(name = "libtcmalloc.so", linkshared = 1, deps = ["//tcmalloc"])
EOF

(cd "$SRC" && "$BAZELISK" build -c opt //preload:libtcmalloc.so)
mkdir -p "$(dirname "$OUT")"
cp "$SRC/bazel-bin/preload/libtcmalloc.so" "$OUT"
echo "built $OUT"

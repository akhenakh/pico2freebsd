#!/bin/bash
# Annotate the port-specific Pico2BSD C/header/assembly files using the same
# freebsd-src-comment annotator and local llama.cpp model used for the upstream
# FreeBSD browser. Sidecars are written under annotations/.
set -euo pipefail

here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/.." && pwd)
bin=${FREEDBSD_SRC_COMMENT_BIN:-"$root/../freebsd-src-comment/bin/freebsd-src-comment"}
model=${ANNOTATION_MODEL:-Qwen4-35B-A3B}
base_url=${ANNOTATION_BASE_URL:-http://127.0.0.1:11434/v1}
version=${ANNOTATION_VERSION:-"$model"}
index_dir=${ANNOTATION_INDEX_DIR:-"${TMPDIR:-/tmp}/pico2bsd-annotator-index"}
index=${ANNOTATION_INDEX:-"$index_dir/data/code.sqlite"}
priority=${ANNOTATION_PRIORITY:-"$root/scripts/annotator-content/priority.txt"}
content=${ANNOTATION_CONTENT:-"$root/scripts/annotator-content"}
annotations=${ANNOTATION_DIR:-"$root/annotations"}

if [ ! -x "$bin" ]; then
	echo "freebsd-src-comment binary not found at $bin (set FREEDBSD_SRC_COMMENT_BIN)" >&2
	exit 1
fi
mkdir -p "$index_dir" "$annotations"

# Build a small port-only symbol/call-graph index for the annotator prompt.
if [ ! -f "$index" ] || [ "${REBUILD_INDEX:-1}" = 1 ]; then
	"$bin" build \
		-src "$root" \
		-out "$index_dir" \
		-roots src,boards,freebsd \
		-exclude freebsd/include/opt \
		-annotations "$annotations" \
		-handbook=false \
		-sqlite=true \
		-clang-index=false \
		-clang-semantic=false \
		>/dev/null
fi

exec "$bin" annotate \
	-src "$root" \
	-annotations "$annotations" \
	-priority-file "$priority" \
	-provider openaicompat \
	-base-url "$base_url" \
	-model "$model" \
	-annotation-version "$version" \
	-index "$index" \
	-content "$content" \
	-clang-facts=false \
	-whole-file -whole-file-max-lines 20000 \
	-related-files-max-chars "${ANNOTATION_RELATED_MAX_CHARS:-600000}" \
	-review-coverage -max-review-rounds "${ANNOTATION_REVIEW_ROUNDS:-2}" \
	-review-min-gap-lines "${ANNOTATION_REVIEW_GAP:-35}" \
	-max-tokens "${ANNOTATION_MAX_TOKENS:-65536}" \
	-temperature "${ANNOTATION_TEMPERATURE:-0.2}" \
	-timeout "${ANNOTATION_TIMEOUT:-2h}" \
	-roots src,boards,freebsd -exclude freebsd/include/opt \
	"$@"

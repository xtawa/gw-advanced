#!/bin/bash
# auto-index-brain.sh — PostToolUse hook for Antigravity
# Regenerates brain/index.md when brain/ files are added or removed.
# Emits bare wikilinks — no LLM-generated descriptions.

cat > /dev/null

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BRAIN_DIR="${REPO_ROOT}/brain"
INDEX="${BRAIN_DIR}/index.md"

if [ ! -d "$BRAIN_DIR" ] || [ ! -f "$INDEX" ]; then
  echo '{}'
  exit 0
fi

# All .md files except index.md — relative paths without .md extension
disk=$(find "$BRAIN_DIR" -name "*.md" ! -name "index.md" -type f \
    | sed "s|^${BRAIN_DIR}/||; s|\.md$||" \
    | sort)

# Wikilinks in current index
indexed=$(sed -n 's/.*\[\[\([^]]*\)\]\].*/\1/p' "$INDEX" | sort)

# Exit fast if nothing changed (no new/removed files)
if [ "$disk" = "$indexed" ]; then
  echo '{}'
  exit 0
fi

# --- Drift detected, rebuild ---

emit_files() {
    while IFS= read -r f; do
        [ -z "$f" ] && continue
        echo "- [[$f]]"
    done
}

dirs=$(echo "$disk" | grep '/' | sed 's|/.*||' | sort -u)

{
    echo "# Brain"
    for section in $dirs; do
        files=$(echo "$disk" | grep "^${section}\(/\|$\)" || true)
        [ -z "$files" ] && continue
        header="$(echo "$section" | sed 's/./\U&/')"
        printf '\n## %s\n' "$header"
        echo "$files" | emit_files
    done

    standalone=$(echo "$disk" | grep -v '/' || true)
    if [ -n "$standalone" ]; then
        printf '\n## Other\n'
        echo "$standalone" | emit_files
    fi
    echo ""
} > "$INDEX"

echo '{}'

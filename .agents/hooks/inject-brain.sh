#!/bin/bash
# Inject brain index at session start in Antigravity JSON contract format.

cat > /dev/null

REPO_ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BRAIN_INDEX="$REPO_ROOT/brain/index.md"

if [ -f "$BRAIN_INDEX" ]; then
  python3 - "$BRAIN_INDEX" << 'EOF'
import json, sys

with open(sys.argv[1], "r", encoding="utf-8") as f:
    content = f.read()

msg = "Brain vault index — read the relevant files before acting:\n\n" + content
print(json.dumps({"injectSteps": [{"systemMessage": {"systemMessage": msg}}]}))
EOF
else
  echo '{}'
fi

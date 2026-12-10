#!/usr/bin/env bash
# One-command launcher: build + create disk + start the VM.
exec "$(dirname "$0")/scripts/run.sh" "$@"

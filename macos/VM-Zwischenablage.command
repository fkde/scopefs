#!/bin/bash
set -eu
exec "$(dirname "$0")/../macos/run" clipboard "$@"

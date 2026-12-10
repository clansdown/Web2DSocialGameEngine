#!/usr/bin/env bash
# Assarter / Wildlands Marche alias for reset_weeding_for_testing.sh.
# Usage: ./reset_assarter_for_testing.sh [db_url]
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
exec "$SCRIPT_DIR/reset_weeding_for_testing.sh" "$@"

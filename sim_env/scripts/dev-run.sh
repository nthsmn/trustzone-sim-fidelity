#!/usr/bin/env bash
# Run one non-interactive command in the dev container and make sure the
# container stops when the caller does.
#
# `docker compose run` with the service's `tty: true` does not forward signals,
# so the container outlives a caller that is interrupted or times out. This
# wrapper:
#   1. runs without a TTY (-T), so SIGINT/SIGTERM reach the container's init;
#   2. names the container and kills it by name on EXIT/INT/TERM/HUP;
#   3. starts a detached watchdog that kills it if the wrapper itself receives
#      SIGKILL, which no trap can catch.
# Interactive targets (make shell, run-optee) keep using `docker compose run`
# with a TTY.
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "${SCRIPT_DIR}/../.."

name="asilomar-run-$$-${RANDOM}"
cleanup() { docker kill "${name}" >/dev/null 2>&1 || true; }
trap cleanup EXIT
trap 'cleanup; exit 130' INT
trap 'cleanup; exit 143' TERM HUP

# Watchdog in its own session, so it survives a SIGKILL of this wrapper or of
# its process group.
wrapper=$$
setsid bash -c "while kill -0 ${wrapper} 2>/dev/null; do sleep 5; done; docker kill ${name} >/dev/null 2>&1 || true" \
    </dev/null >/dev/null 2>&1 &

docker compose run --rm -T --name "${name}" dev "$@" &
child=$!
wait "${child}"

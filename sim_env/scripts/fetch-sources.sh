#!/usr/bin/env bash
# Fetch third-party sources into sim_env/src/ at the revisions pinned in env.sh.
#
# Usage: fetch-sources.sh [gem5|qemu|optee|all]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=../../env.sh
source "${SCRIPT_DIR}/../../env.sh"

# clone_at_ref <url> <ref> <dest> [extra clone flags...]
# Branches and tags are cloned directly; a commit SHA needs a full clone and a
# detached checkout.
clone_at_ref() {
    local url="$1" ref="$2" dest="$3"
    shift 3
    if git ls-remote --exit-code --heads --tags "${url}" "${ref}" >/dev/null 2>&1; then
        git clone --branch "${ref}" "$@" "${url}" "${dest}"
    else
        echo ">> '${ref}' is not a branch/tag on ${url} — full clone + detached checkout"
        git clone "${url}" "${dest}"
        git -C "${dest}" checkout --detach "${ref}"
        git -C "${dest}" submodule update --init --recursive 2>/dev/null || true
    fi
}

fetch_gem5() {
    if [[ -d "${GEM5_DIR}/.git" ]]; then
        echo ">> gem5 already present at ${GEM5_DIR} (skipping)"
        return
    fi
    echo ">> Cloning gem5 (${GEM5_REF})..."
    clone_at_ref "${GEM5_REPO}" "${GEM5_REF}" "${GEM5_DIR}"
}

fetch_qemu() {
    if [[ -d "${QEMU_DIR}/.git" ]]; then
        echo ">> QEMU already present at ${QEMU_DIR} (skipping)"
        return
    fi
    echo ">> Cloning QEMU (${QEMU_REF})..."
    clone_at_ref "${QEMU_REPO}" "${QEMU_REF}" "${QEMU_DIR}" \
        --depth 1 --recurse-submodules --shallow-submodules
}

fetch_optee() {
    if [[ -d "${OPTEE_DIR}/.repo" ]]; then
        echo ">> OP-TEE tree already initialized at ${OPTEE_DIR}, syncing..."
    else
        echo ">> Initializing OP-TEE qemu_v8 tree (${OPTEE_MANIFEST_REF})..."
        mkdir -p "${OPTEE_DIR}"
        (cd "${OPTEE_DIR}" && repo init \
            -u "${OPTEE_MANIFEST_URL}" \
            -m "${OPTEE_MANIFEST}" \
            -b "${OPTEE_MANIFEST_REF}")
        # A pinned manifest fixes every project to a commit; repo reads it from
        # the manifest checkout, so it is copied there and selected by name.
        if [[ -n "${OPTEE_PINNED_MANIFEST}" ]]; then
            echo ">> Using pinned manifest ${OPTEE_PINNED_MANIFEST}"
            cp "${OPTEE_PINNED_MANIFEST}" "${OPTEE_DIR}/.repo/manifests/pinned.xml"
            (cd "${OPTEE_DIR}" && repo init -m pinned.xml)
        fi
    fi
    (cd "${OPTEE_DIR}" && repo sync -j"${NPROC}" --no-clone-bundle)
}

target="${1:-all}"
case "${target}" in
    gem5)  fetch_gem5 ;;
    qemu)  fetch_qemu ;;
    optee) fetch_optee ;;
    all)   fetch_gem5; fetch_qemu; fetch_optee ;;
    *)
        echo "Usage: $(basename "$0") [gem5|qemu|optee|all]" >&2
        exit 1
        ;;
esac

echo ">> Done."

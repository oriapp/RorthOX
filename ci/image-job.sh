#!/usr/bin/env bash
# Prepare a read-only candidate image, or publish a validated candidate on trusted pushes.
set -euo pipefail
cd "$(dirname "$0")/.."
image=ghcr.io/oriapp/rorthox-build
key=$(bash ci/image-key.sh)
tag=$image:$key
out=${GITHUB_OUTPUT:?GITHUB_OUTPUT is required}
archive=${RUNNER_TEMP:?RUNNER_TEMP is required}/candidate-image.tar.gz
fail() { echo "image: $*" >&2; exit 1; }
record() { printf '%s=%s\n' "$1" "$2" >> "$out"; }
# Docker pull resolves a tag to its registry digest, including an OCI index with attestations.
# Read that identity from the local image rather than a child of manifest inspect --verbose.
# Registry calls fail now and then (network, rate limits): try again after 10, 30 and 60 seconds, and
# say each time which command failed, with its exit status and the end of what it wrote to stderr.
# A registry that answers that the manifest doesn't exist has answered: that is not retried.
retry_registry() {
    local delay status errors
    errors=$(mktemp)
    for delay in 10 30 60 0; do
        if "$@" 2> "$errors"; then
            rm -f "$errors"
            return 0
        else
            status=$?
        fi
        echo "registry: '$*' exited with $status" >&2
        tail -n 5 "$errors" | sed 's/^/registry:   /' >&2
        if grep -Eiq 'manifest unknown|no such manifest' "$errors"; then
            break
        fi
        [ "$delay" -eq 0 ] || sleep "$delay"
    done
    rm -f "$errors"
    return 1
}
public_digest() {
    docker image inspect --format '{{json .RepoDigests}}' "$tag" | python3 -c '
import json, re, sys
refs = json.load(sys.stdin)
digests = set()
for ref in refs:
    match = re.fullmatch(r"ghcr\.io/oriapp/rorthox-build(?::[0-9a-f]{64})?@(sha256:[0-9a-f]{64})", ref)
    if match: digests.add(match.group(1))
if len(digests) != 1: sys.exit(1)
print("ghcr.io/oriapp/rorthox-build@" + digests.pop())
'
}
# Run only non-secret commands before acquiring registry write credentials.
validate() {
    local id=$1 hash revision
    hash=$(docker image inspect --format '{{index .Config.Labels "org.rorthox.image.input-hash"}}' "$id")
    [ "$hash" = "$key" ] || fail 'input hash label mismatch'
    revision=$(docker image inspect --format '{{index .Config.Labels "org.opencontainers.image.revision"}}' "$id")
    [ "$revision" = "$GITHUB_SHA" ] || fail 'revision label mismatch'
    docker run --rm --network none --cap-drop ALL --security-opt no-new-privileges --user "$(id -u):$(id -g)" "$id" bash -ec '
        i686-elf-gcc --version | head -n 1
        x86_64-elf-gcc --version | head -n 1
        nasm -v
        qemu-system-i386 --version | head -n 1
        grub-mkrescue --version
        xorriso -version | head -n 1
        python3 --version
    '
}
case "${1:-}" in
    prepare)
        record key "$key"
        if retry_registry docker manifest inspect "$tag" >/dev/null; then
            retry_registry docker pull "$tag"
            ref=$(public_digest) || fail 'public tag has no unambiguous digest'
            hash=$(docker image inspect --format '{{index .Config.Labels "org.rorthox.image.input-hash"}}' "$ref")
            [ "$hash" = "$key" ] || fail 'published image has the wrong input hash'
            record mode digest
            record ref "$ref"
            exit 0
        fi
        context=$(mktemp -d)
        trap 'rm -rf "$context"' EXIT
        bash ci/image-key.sh --context "$context"
        docker build --build-arg "RORTHOX_REVISION=$GITHUB_SHA" \
            --build-arg "RORTHOX_INPUT_HASH=$key" -t "$tag" \
            -f "$context/ci/Dockerfile" "$context"
        id=$(docker image inspect --format '{{.Id}}' "$tag")
        [[ "$id" =~ ^sha256:[0-9a-f]{64}$ ]] || fail 'invalid image ID'
        validate "$id"
        docker save "$id" | gzip -1 > "$archive"
        record mode archive
        record id "$id"
        record checksum "$(sha256sum "$archive" | cut -d' ' -f1)"
        ;;
    fetch)
        ref=${IMAGE_REF:?IMAGE_REF is required}
        [[ "$ref" =~ ^ghcr\.io/oriapp/rorthox-build@sha256:[0-9a-f]{64}$ ]] || fail 'invalid digest reference'
        retry_registry docker pull "$ref"
        id=$(docker image inspect --format '{{.Id}}' "$ref")
        [[ "$id" =~ ^sha256:[0-9a-f]{64}$ ]] || fail 'invalid image ID'
        hash=$(docker image inspect --format '{{index .Config.Labels "org.rorthox.image.input-hash"}}' "$id")
        [ "$hash" = "$key" ] || fail 'digest input hash mismatch'
        record id "$id"
        ;;
    receive)
        expected=${IMAGE_SHA256:?IMAGE_SHA256 is required}
        id=${IMAGE_ID:?IMAGE_ID is required}
        [[ "$expected" =~ ^[0-9a-f]{64}$ && "$id" =~ ^sha256:[0-9a-f]{64}$ ]] || fail 'invalid archive identity'
        printf '%s  %s\n' "$expected" "$archive" | sha256sum --check --status || fail 'archive checksum mismatch'
        gzip -dc "$archive" | docker load >/dev/null
        docker image inspect "$id" >/dev/null || fail 'image ID missing from archive'
        hash=$(docker image inspect --format '{{index .Config.Labels "org.rorthox.image.input-hash"}}' "$id")
        [ "$hash" = "$key" ] || fail 'archive input hash mismatch'
        validate "$id" # Run the tool checks before any publication credentials enter the environment.
        record id "$id"
        ;;
    publish)
        # A concurrent push of the same key is serialized by the workflow concurrency group.
        id=${IMAGE_ID:?IMAGE_ID is required}
        [[ "$id" =~ ^sha256:[0-9a-f]{64}$ ]] || fail 'invalid image ID'
        printf '%s' "${GHCR_TOKEN:?GHCR_TOKEN is required}" | docker login ghcr.io -u "${GITHUB_ACTOR:?}" --password-stdin >/dev/null
        # Never overwrite an existing content tag, including one hidden from anonymous users.
        error=$(mktemp)
        trap 'rm -f "$error"' EXIT
        if docker manifest inspect "$tag" >/dev/null 2>"$error"; then
            echo 'image: existing tag; publication skipped'
            docker pull "$tag"
            ref=$(public_digest) || fail 'existing tag has no unambiguous digest'
        elif grep -Eiq 'manifest unknown|no such manifest|denied' "$error"; then
            printf 'Registry lookup before publication: `%s`\n' "$(tr '\n' ' ' < "$error" | cut -c 1-400)" >> "${GITHUB_STEP_SUMMARY:-/dev/null}"
            docker tag "$id" "$tag"
            push_log=$(mktemp)
            trap 'rm -f "$error" "$push_log"' EXIT
            docker push "$tag" | tee "$push_log"
            digest=$(sed -nE 's/.*digest: (sha256:[0-9a-f]{64}).*/\1/p' "$push_log" | tail -n 1)
            [[ "$digest" =~ ^sha256:[0-9a-f]{64}$ ]] || fail 'registry push did not report a digest'
            ref=$image@$digest
        else
            fail 'registry lookup failed; refusing to overwrite an unverified tag'
        fi
        record ref "$ref"
        ;;
    *) fail 'usage: image-job.sh prepare|fetch|receive|publish' ;;
esac

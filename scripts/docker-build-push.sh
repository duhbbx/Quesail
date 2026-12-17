#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

REGISTRY="ghcr.io/duhbbx"
IMAGE_NAME="quesail-web"
VARIANT="full"
TAG=""
PLATFORMS=""
PUSH=false
TAG_LATEST=false
DRY_RUN=false

usage() {
  cat <<'EOF'
Build (and optionally multi-arch push) Quesail Web Platform Docker images.

Usage:
  scripts/docker-build-push.sh [options]

Options:
  --registry <prefix>     Registry namespace prefix (default: ghcr.io/duhbbx)
  --image <name>          Image repository name (default: quesail-web)
  --tag <version-tag>     Version tag (default: CMakeLists.txt version[-suffix])
  --variant <v>           Image variant: full | slim | all (default: full)
  --platforms <csv>       Target platforms (default: host arch locally, linux/amd64,linux/arm64 with --push)
  --push                  Push built image / multi-arch manifest to registry
  --latest                Also tag :latest (for full) and :full / :slim moving tags
  --dry-run               Print docker buildx commands without running them
  -h, --help              Show this help message

Examples:
  # Local host build of Full image (loads into local Docker daemon)
  scripts/docker-build-push.sh --variant full

  # Build and push multi-arch Full + Slim images to GHCR with :latest tag
  scripts/docker-build-push.sh --registry ghcr.io/yourname --variant all --tag v0.62.0 --push --latest
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --registry)
      REGISTRY="${2%/}"
      shift 2
      ;;
    --image)
      IMAGE_NAME="$2"
      shift 2
      ;;
    --tag)
      TAG="$2"
      shift 2
      ;;
    --variant)
      VARIANT="$2"
      shift 2
      ;;
    --platforms)
      PLATFORMS="$2"
      shift 2
      ;;
    --push)
      PUSH=true
      shift
      ;;
    --latest)
      TAG_LATEST=true
      shift
      ;;
    --dry-run)
      DRY_RUN=true
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      echo "Unknown option: $1" >&2
      usage >&2
      exit 1
      ;;
  esac
done

case "$VARIANT" in
  full|slim) VARIANTS=("$VARIANT") ;;
  all)       VARIANTS=("full" "slim") ;;
  *)
    echo "Invalid --variant '$VARIANT' (expected full, slim, or all)" >&2
    exit 1
    ;;
esac

if [[ -z "$TAG" ]]; then
  cmake_ver="$(sed -nE 's/^project\(Quesail VERSION ([0-9]+\.[0-9]+\.[0-9]+).*/\1/p' CMakeLists.txt)"
  cmake_suffix="$(sed -nE 's/^set\(QUESAIL_VERSION_SUFFIX "([^"]*)".*/\1/p' CMakeLists.txt | head -n 1)"
  TAG="v${cmake_ver}"
  if [[ -n "$cmake_suffix" ]]; then
    TAG="${TAG}-${cmake_suffix}"
  fi
fi

if [[ -z "$PLATFORMS" ]]; then
  if [[ "$PUSH" == "true" ]]; then
    PLATFORMS="linux/amd64,linux/arm64"
  else
    case "$(uname -m)" in
      arm64|aarch64) PLATFORMS="linux/arm64" ;;
      *)             PLATFORMS="linux/amd64" ;;
    esac
  fi
fi

if [[ "$PUSH" == "false" && "$PLATFORMS" == *","* ]]; then
  echo "Multi-platform builds require --push (cannot --load multiple architectures into local daemon)." >&2
  exit 1
fi

VCS_REF="$(git rev-parse --short HEAD 2>/dev/null || echo unknown)"
FULL_IMAGE="${REGISTRY}/${IMAGE_NAME}"

if [[ "$DRY_RUN" == "false" ]]; then
  if ! docker buildx ls 2>/dev/null | grep -q "quesail-multiarch"; then
    if [[ "$PUSH" == "true" ]]; then
      docker buildx create --name quesail-multiarch --driver docker-container --use >/dev/null
    fi
  elif [[ "$PUSH" == "true" ]]; then
    docker buildx use quesail-multiarch >/dev/null
  fi
fi

for v in "${VARIANTS[@]}"; do
  dockerfile="deploy/docker/Dockerfile.${v}"
  tag_args=(--tag "${FULL_IMAGE}:${TAG}-${v}")
  if [[ "$v" == "full" ]]; then
    tag_args+=(--tag "${FULL_IMAGE}:${TAG}")
    if [[ "$TAG_LATEST" == "true" ]]; then
      tag_args+=(--tag "${FULL_IMAGE}:full" --tag "${FULL_IMAGE}:latest")
    fi
  elif [[ "$TAG_LATEST" == "true" ]]; then
    tag_args+=(--tag "${FULL_IMAGE}:slim")
  fi

  output_flag="--load"
  if [[ "$PUSH" == "true" ]]; then
    output_flag="--push"
  fi

  cmd=(
    docker buildx build
    --file "$dockerfile"
    --platform "$PLATFORMS"
    --build-arg "QUESAIL_VERSION=${TAG}"
    --build-arg "VCS_REF=${VCS_REF}"
    "${tag_args[@]}"
    "$output_flag"
    .
  )

  echo ">>> ${cmd[*]}"
  if [[ "$DRY_RUN" == "false" ]]; then
    "${cmd[@]}"
  fi
done

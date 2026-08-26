#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
# shellcheck disable=SC1091
source "$SCRIPT_DIR/common.sh"

SOURCE_TAG=""
BRANCH_NAME=""
PUBLISH_REMOTE=""

while [[ $# -gt 0 ]]; do
	case "$1" in
	--dir)
		[[ $# -ge 2 ]] || die "--dir requires a source directory"
		SOURCE_DIR="$2"
		shift 2
		;;
	--source-tag)
		[[ $# -ge 2 ]] || die "--source-tag requires a tag"
		SOURCE_TAG="$2"
		shift 2
		;;
	--branch)
		[[ $# -ge 2 ]] || die "--branch requires a branch name"
		BRANCH_NAME="$2"
		shift 2
		;;
	--remote)
		[[ $# -ge 2 ]] || die "--remote requires a Git remote URL"
		PUBLISH_REMOTE="$2"
		shift 2
		;;
	*) die "unknown argument: $1" ;;
	esac
done

require_source_dir
[[ -n "$SOURCE_TAG" ]] || die "--source-tag is required"
[[ -n "$BRANCH_NAME" ]] || die "--branch is required"
[[ -n "$PUBLISH_REMOTE" ]] || die "--remote is required"
git check-ref-format "refs/tags/$SOURCE_TAG" >/dev/null || die "invalid source tag: $SOURCE_TAG"
git check-ref-format "refs/heads/$BRANCH_NAME" >/dev/null || die "invalid branch name: $BRANCH_NAME"

source_commit="$(git -C "$SOURCE_DIR" rev-parse "refs/tags/$SOURCE_TAG^{commit}")" ||
	die "source tag is not available in checkout: $SOURCE_TAG"
head_commit="$(git -C "$SOURCE_DIR" rev-parse HEAD)"
[[ "$head_commit" == "$source_commit" ]] ||
	die "prepared source HEAD does not match tag $SOURCE_TAG"

# Upstream workflow definitions are repository automation, not runtime source.
# GITHUB_TOKEN cannot publish new workflow files and release branches should not
# import executable CI definitions from another repository.
git -C "$SOURCE_DIR" rm -r --quiet --ignore-unmatch -- .github/workflows

git -C "$SOURCE_DIR" diff --quiet || die "prepared source has unexpected unstaged changes"
git -C "$SOURCE_DIR" diff --cached --quiet && die "prepared source has no staged patch changes"
git -C "$SOURCE_DIR" diff --cached --check

if git -C "$SOURCE_DIR" diff --cached --name-only |
	grep -Eq '(^|/)go_musl_cshared\.patch$|^src/runtime/'; then
	die "Go runtime patch content must not be published in the sing-box source branch"
fi
if git -C "$SOURCE_DIR" ls-files '.github/workflows/*' | grep -q .; then
	die "upstream GitHub workflows must not be published in the source branch"
fi

git -C "$SOURCE_DIR" switch -c "$BRANCH_NAME"
git -C "$SOURCE_DIR" \
	-c user.name=github-actions[bot] \
	-c user.email=41898282+github-actions[bot]@users.noreply.github.com \
	commit -m "Apply libbox C FFI patches for $SOURCE_TAG"

local_tree="$(git -C "$SOURCE_DIR" show -s --format=%T HEAD)"
remote_commit="$(git ls-remote --heads "$PUBLISH_REMOTE" "refs/heads/$BRANCH_NAME" | awk 'NR == 1 { print $1 }')"
if [[ -n "$remote_commit" ]]; then
	git -C "$SOURCE_DIR" fetch --quiet "$PUBLISH_REMOTE" "$remote_commit"
	remote_tree="$(git -C "$SOURCE_DIR" show -s --format=%T FETCH_HEAD)"
	[[ "$local_tree" == "$remote_tree" ]] ||
		die "remote branch already exists with different source content: $BRANCH_NAME"
	echo "patched source branch already exists with identical content: $BRANCH_NAME"
	exit 0
fi

git -C "$SOURCE_DIR" push "$PUBLISH_REMOTE" "HEAD:refs/heads/$BRANCH_NAME"
echo "published patched sing-box source branch: $BRANCH_NAME"

#!/usr/bin/env bash
# Brings the newest ZephCore release into this branch, as one commit on top of HEAD.
#   follow-upstream.sh <upstream git URL>
# Prints version=, upstream= and sdk= for $GITHUB_OUTPUT. version= is empty if there is nothing to release. Exit 1: conflicts.
#
# The commit has one parent and leaves .github/ alone: the token of a workflow may not push changes of workflows, not even upstream's
# own commits. So git does not know what was merged, and .github/upstream-release does.
set -euo pipefail

have=$(cat .github/upstream-release)
new=$(git ls-remote --tags --refs "$1" | sed -nE 's|.*refs/tags/([0-9]+\.[0-9]+\.[0-9]+-zephcore)$|\1|p' | sort -V | tail -1)
[[ -n $new ]] || { echo "no release tag found at $1" >&2; exit 1; }

if [[ $(printf '%s\n' "$have" "$new" | sort -V | tail -1) != "$have" ]]; then
    git fetch --quiet --no-tags "$1" "+refs/tags/$have:refs/upstream/$have" "+refs/tags/$new:refs/upstream/$new"
    old="refs/upstream/$have^{commit}" head="refs/upstream/$new^{commit}"
    result=$(git merge-tree --write-tree --name-only --no-messages --merge-base="$old" HEAD "$head") || [[ $? -eq 1 ]]
    conflicts=$(tail -n +2 <<<"$result" | grep -v '^\.github/' | grep . || true)
    if [[ -n $conflicts ]]; then
        echo "::error::$new conflicts with this fork; merge it by hand:" "$conflicts" >&2
        exit 1
    fi
    git read-tree -u --reset "$(head -1 <<<"$result")"
    git rm -rq --cached --ignore-unmatch .github
    git read-tree --prefix=.github/ HEAD:.github
    echo "$new" >"$RUNNER_TEMP/upstream-release"
    git update-index --cacheinfo "100644,$(git hash-object -w "$RUNNER_TEMP/upstream-release"),.github/upstream-release"
    git commit --quiet -m "ZephCore $new"
    git reset --quiet --hard
    have=$new
else
    git fetch --quiet --no-tags "$1" "+refs/tags/$have:refs/upstream/$have"
fi

version=${have%-zephcore}
grep -q "^set(ZEPHCORE_FIRMWARE_VERSION \"$have\")" zephcore/CMakeLists.txt || { echo "::error::the sources do not say $have" >&2; exit 1; }
if git ls-remote --exit-code --tags origin "$version-ota" >/dev/null; then
    version=
fi
echo "version=$version"
echo "upstream=$have"
echo "sdk=$(git show "refs/upstream/$have:.github/workflows/build.yml" | sed -nE 's/^ *zephyr_sdk: *([0-9.]+).*/\1/p' | head -1)"

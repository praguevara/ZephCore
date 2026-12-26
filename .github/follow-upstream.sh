#!/usr/bin/env bash
# Brings the newest release of ZephCore, or of ZephtaCore on its branch, into this branch, as one commit on top of HEAD.
#   follow-upstream.sh <upstream git URL> [again]
# Prints version=, revision=, upstream=, settings= (changed, or empty) and sdk= for $GITHUB_OUTPUT. version= is empty if there is nothing to release. Exit 1: conflicts.
# .github/upstream-release says what this branch has, and so whom it follows: 1.19.2-zephcore or 1.19.2-ztc.1.
# again: release also without news from upstream, as 1.19.2-1 (or 1.19.2-ztc.1.1), 1.19.2-2 and so on. An -ota release must never be deleted or replaced:
# nodes run it, and patches fit exactly that build.
#
# The commit has one parent and leaves .github/ alone: the token of a workflow may not push changes of workflows, not even upstream's
# own commits. So git does not know what was merged, and .github/upstream-release does.
set -euo pipefail

have=$(cat .github/upstream-release)
settings=
case $have in
    *-ztc.*) kind='ztc\.[0-9]+' dash=. ;;
    *) kind=zephcore dash=- ;;
esac
tags=$(git ls-remote --tags --refs "$1" | sed -n 's|.*refs/tags/||p')
new=$(grep -E "^[0-9]+\.[0-9]+\.[0-9]+-$kind\$" <<<"$tags" | sort -V | tail -1)
odd=$(grep -E "^[0-9]+\.[0-9]+\.[0-9]+[a-z]-$kind\$" <<<"$tags" | sort -V | tail -1 || true)
if [[ -n $odd && $(printf '%s\n' "$new" "$odd" | sort -V | tail -1) == "$odd" ]]; then
    echo "::warning::upstream has $odd, newer than $new; versions with a letter have to be merged by hand" >&2
fi
[[ -n $new ]] || { echo "no release tag found at $1" >&2; exit 1; }

if [[ $(printf '%s\n' "$have" "$new" | sort -V | tail -1) != "$have" ]]; then
    git fetch --quiet --no-tags "$1" "+refs/tags/$have:refs/upstream/$have" "+refs/tags/$new:refs/upstream/$new"
    old="refs/upstream/$have^{commit}" head="refs/upstream/$new^{commit}"
    # CONFIG_ZEPHCORE_MESHFW_SETTINGS goes up when older firmware would misread what the new one writes. Only a human can tell.
    git diff --quiet "$old" "$head" -- "zephcore/helpers/"{PrefsJson,NodePrefs,ClientACL,RegionMap}"*" zephcore/app/RepeaterDataStore.* || settings=changed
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
    git commit --quiet -m "merge $new"
    git reset --quiet --hard
    have=$new
else
    git fetch --quiet --no-tags "$1" "+refs/tags/$have:refs/upstream/$have"
fi

version=${have%-zephcore} revision=0
grep -q "^set(ZEPHCORE_FIRMWARE_VERSION \"$have\")" zephcore/CMakeLists.txt || { echo "::error::the sources do not say $have" >&2; exit 1; }
ours=$(git ls-remote --tags --refs origin | sed -nE "s|.*refs/tags/${version//./\\.}([$dash]([0-9]+))?-ota\$|0\2|p" | sort -n | tail -1)
if [[ -n $ours && ${2:-} == again ]]; then
    revision=$((10#$ours + 1)) version=$version$dash$((10#$ours + 1))
elif [[ -n $ours ]]; then
    version=
fi
echo "version=$version"
echo "revision=$revision"
echo "upstream=$have"
echo "settings=$settings"
echo "sdk=$(git show "refs/upstream/$have:.github/workflows/build.yml" | sed -nE 's/^ *zephyr_sdk: *([0-9.]+).*/\1/p' | head -1)"

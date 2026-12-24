#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# .github/follow-upstream.sh on small repositories: nothing new, two releases that touch the same lines, a conflict.
set -euo pipefail
here=$(cd "$(dirname "$0")/../.." && pwd)
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
export RUNNER_TEMP=$t GIT_AUTHOR_NAME=t GIT_AUTHOR_EMAIL=t@t GIT_COMMITTER_NAME=t GIT_COMMITTER_EMAIL=t@t GIT_CONFIG_GLOBAL=/dev/null
fail() { echo "FAIL $1"; exit 1; }

git init -qb master "$t/up"; cd "$t/up"; mkdir -p zephcore .github/workflows
release() { # version, line 5 of the source
    echo "set(ZEPHCORE_FIRMWARE_VERSION \"$1-zephcore\")" >zephcore/CMakeLists.txt
    printf '%s\n' a b c d "$2" f g h i j >code
    printf 'env:\n  zephyr_sdk: %s\n' "$1" >.github/workflows/build.yml
    git add -A; git commit -qm "$1"; git tag "$1-zephcore"
}
release 1.0.1 one
git init -q --bare "$t/origin.git"
git clone -q "$t/up" "$t/fork"; cd "$t/fork"; git remote set-url origin "$t/origin.git"
echo 1.0.1-zephcore >.github/upstream-release; sed -i 's/^j$/ours/' code; echo mine >>.github/workflows/build.yml
git add -A; git commit -qm fork; git push -q origin master
run() { "$here/.github/follow-upstream.sh" "$t/up" "$@" >"$t/out"; }

run; grep -qx version=1.0.1 "$t/out" || fail "the first release of the fork"
git push -q origin HEAD:refs/tags/1.0.1-ota
run; grep -qx version= "$t/out" || fail "nothing new"
[[ -z $(git status --porcelain) ]] || fail "nothing new, but changes"
run again; grep -qx version=1.0.1-1 "$t/out" && grep -qx revision=1 "$t/out" || fail "a release of our own"
git push -q origin HEAD:refs/tags/1.0.1-9-ota HEAD:refs/tags/1.0.1-10-ota
run again; grep -qx version=1.0.1-11 "$t/out" || fail "the next one: $(cat "$t/out")"

(cd "$t/up"; release 1.0.2 two; echo new >added; git rm -q --cached added 2>/dev/null || true; git add -A; release 1.0.3 three)
before=$(git rev-parse HEAD); run
grep -qx version=1.0.3 "$t/out" && grep -qx sdk=1.0.3 "$t/out" || fail "a new release: $(cat "$t/out")"
[[ $(sed -n 5p code) == three && $(tail -1 code) == ours && -f added ]] || fail "the merge"
[[ $(cat .github/upstream-release) == 1.0.3-zephcore ]] || fail "the note"
[[ -z $(git status --porcelain) && $(git rev-parse HEAD^) == "$before" ]] || fail "one clean commit"
[[ $(git diff --name-only HEAD^ HEAD -- .github) == .github/upstream-release ]] || fail "workflows must stay"

git push -q origin HEAD:master HEAD:refs/tags/1.0.3-ota
(cd "$t/up"; release 1.0.4 four)	# the same line again: no conflict, though git does not know about the merge
run; [[ $(sed -n 5p code) == four ]] || fail "a second merge"

(cd "$t/up"; release 1.0.5 five; sed -i 's/^j$/theirs/' code; git commit -qam x; git tag -f 1.0.5-zephcore >/dev/null)
before=$(git rev-parse HEAD)
if run 2>/dev/null; then fail "a conflict must stop it"; fi
[[ -z $(git status --porcelain) && $(git rev-parse HEAD) == "$before" ]] || fail "a conflict must change nothing"
echo "follow-upstream: ok"

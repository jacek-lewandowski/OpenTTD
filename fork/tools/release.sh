#!/usr/bin/env bash
# Build a package to give to players, only from a clean tree at a bigmaps-<number> tag: builds of anything
# else either refuse each other in network play or, worse, accept each other while they differ.
#
#   fork/tools/release.sh            build; the package appears in <build>/bundles
#   fork/tools/release.sh --check    only say whether this tree may be built
#
# BUILD (default <tree>/build-release), JOBS (default 3), CC and CXX (default gcc-12, g++-12 if present).
set -euo pipefail

tree=$(cd "$(dirname "$0")/../.." && pwd)

refuse() {
	echo "release.sh: refused: $*" >&2
	exit 1
}

check_only=
case "${1-}" in
	'') ;;
	--check) check_only=1 ;;
	*) refuse "unknown argument $1" ;;
esac

[ -e "$tree/.git" ] || refuse "no version data: $tree is not a git checkout, so the build would not know its tag (or be norev0000)"
status=$(git -C "$tree" status --porcelain)
[ -z "$status" ] || refuse "the tree is not clean:"$'\n'"$status"
# The version string is made from a tag on the commit, so there must be no second one to choose.
tag=$(git -C "$tree" tag --points-at HEAD)
[[ $tag =~ ^bigmaps-[0-9]+$ ]] || refuse "HEAD needs exactly one tag, bigmaps-<number>; it has: ${tag:-none}"

echo "release.sh: $tree is clean at $tag"
[ -z "$check_only" ] || exit 0

build=${BUILD:-$tree/build-release}
if command -v gcc-12 > /dev/null && command -v g++-12 > /dev/null; then
	export CC=${CC:-gcc-12} CXX=${CXX:-g++-12}
fi
generator=()
if [ ! -e "$build/CMakeCache.txt" ] && command -v ninja > /dev/null; then
	generator=(-G Ninja)
fi

# FHS off gives a flat archive that runs from where it is unpacked.
cmake -S "$tree" -B "$build" "${generator[@]}" -DCMAKE_BUILD_TYPE=RelWithDebInfo -DOPTION_INSTALL_FHS=OFF
cmake --build "$build" -j "${JOBS:-3}" --target openttd
grep -qF "_openttd_revision = \"$tag\";" "$build/generated/rev.cpp" || refuse "the build's version string is not $tag"
rm -rf "$build/bundles"
(cd "$build" && cpack)
ls "$build/bundles/openttd-$tag-"*

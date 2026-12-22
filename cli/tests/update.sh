#!/bin/sh
#
# The updater against feeds served on the loopback: builds one feed directory per
# case, signed with the test key or deliberately wrong, then runs update.qdc
# over them.
#
# Usage: update.sh <qdc> <update-feed> <tests directory>
#
# Needs xxd and OpenSSL 3's command line for the case signed by sign-feed.sh; without
# them that case is signed by update-feed instead.
#
# The test channel has an ML-DSA-87 key, so its feeds are signed with both. A build
# whose TLS library has no ML-DSA (OpenSSL before 3.5) cannot check that, and
# update-nomldsa.qdc then shows it refusing even a feed signed as it should be.

set -eu

qdc="$1"
feeder="$2"
tests="$3"

work=$(mktemp -d "${TMPDIR:-/tmp}/qdc-update-XXXXXX")
trap 'rm -rf "$work"' EXIT

case "$(uname -s)" in
	Linux)  kind=.AppImage ;;
	Darwin) kind=.zip ;;
	*)      kind=.exe ;;
esac

package="$work/package$kind"
head -c 200000 /dev/urandom > "$package"

mldsa="--mldsa-seed $tests/updates/test-mldsa.seed"
status=0
"$feeder" --seed "$tests/updates/test.seed" $mldsa --channel test --version 1 --url x --package "$package" \
	> /dev/null 2>&1 || status=$?
case $status in
	0) scenario=update.qdc ;;
	3) scenario=update-nomldsa.qdc mldsa= ;;
	*) echo "update.sh: update-feed failed ($status)" >&2; exit 1 ;;
esac

# One case: <name> <version> [update-feed options...]; MLDSA= signs with Ed25519 alone.
feed() {
	name=$1 version=$2
	shift 2
	file="QuickDC-$version$kind"
	mkdir -p "$work/feeds/$name/test/$version"
	cp "$package" "$work/feeds/$name/test/$version/$file"
	"$feeder" --seed "$tests/updates/test.seed" ${MLDSA-$mldsa} --channel test --version "$version" \
		--url "$version/$file" --package "$package" "$@" > "$work/feed.json"
	platform=$(sed -n 's/.*"platform": "\([^"]*\)".*/\1/p' "$work/feed.json")
	mv "$work/feed.json" "$work/feeds/$name/test/$platform.json"
}

feed good 99.0.0
feed old 0.0.1
feed forged 99.0.0 --seed "$tests/updates/other.seed"
MLDSA= feed unsigned-mldsa 99.0.0
unset MLDSA  # some shells keep an assignment made for a function call
[ -z "$mldsa" ] || feed forged-mldsa 99.0.0 --mldsa-seed "$tests/updates/other-mldsa.seed"
feed lying 99.0.0 --sha256 0000000000000000000000000000000000000000000000000000000000000000
feed elsewhere 99.0.0 --channel nightly
feed outside 99.0.0 --url ../../elsewhere/QuickDC-99.0.0$kind

# Signed by tools/sign-feed.sh, which the publishing step uses, rather than by
# update-feed: the two have to build the same text. Where OpenSSL's command line
# cannot sign Ed25519 and ML-DSA-87 (before 3.5, LibreSSL, or none at all),
# update-feed stands in.
signer="$tests/../../tools/sign-feed.sh"
mkdir -p "$work/feeds/shell/test/99.0.1"
cp "$package" "$work/feeds/shell/test/99.0.1/QuickDC-99.0.1$kind"
"$feeder" --seed "$tests/updates/test.seed" $mldsa --channel test --version 99.0.1 \
	--url "99.0.1/QuickDC-99.0.1$kind" --package "$package" > "$work/shell.json"
platform=$(sed -n 's/.*"platform": "\([^"]*\)".*/\1/p' "$work/shell.json")
if [ -n "$mldsa" ] && openssl genpkey -algorithm ML-DSA-87 -out /dev/null >/dev/null 2>&1; then
	"$tests/../../tools/feed-entry.sh" test "$platform" 99.0.1 "$work/feeds/shell/test/99.0.1/QuickDC-99.0.1$kind" > "$work/entry.json"
	"$signer" "$work/entry.json" "$tests/updates/test.seed" "$tests/updates/test-mldsa.seed" > "$work/shell.json"
	"$tests/../../tools/verify-feed.sh" "$work/shell.json" test "$tests/../../core/update/keys.cpp"
	echo "update.sh: the shell case is signed by sign-feed.sh"
fi
mv "$work/shell.json" "$work/feeds/shell/test/$platform.json"

echo "update.sh: $scenario"
if [ "$scenario" = update.qdc ] && [ "$(uname)" = Linux ]
then
	PRIVATE=updates
	export PRIVATE
fi
exec "$tests/scenario.sh" 0 - "$qdc" --free-port HTTP -D FEEDS="$work/feeds" --quiet "$tests/$scenario"

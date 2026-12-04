#!/bin/sh
#
## Check a signed update feed against a channel's public keys as the core has them
## compiled in, with OpenSSL's command line, before it is published: a seed that
## is not the one the key was made from would otherwise go unnoticed until every
## install refused the feed.
##
##   verify-feed.sh <signed feed> <channel> <core/update/keys.cpp>
##
## Where the channel has an ML-DSA-87 key, the feed must carry that signature too,
## which needs OpenSSL 3.5 or newer to check.

set -eu

[ $# -eq 3 ] || { sed -n 's/^## \{0,1\}//p' "$0" >&2; exit 2; }
feed=$1 channel=$2 keys=$3

# Every quoted hex string of the channel's entry, in order (its name is not hex): the Ed25519 key, then
# the ML-DSA-87 key in as many pieces as it is written in.
strings=$(awk -v ch="$channel" '
	index($0, "{\"" ch "\",") { on = 1 }
	on {
		line = $0
		while (match(line, /"[0-9a-f]*"/)) {
			print substr(line, RSTART + 1, RLENGTH - 2)
			line = substr(line, RSTART + RLENGTH)
		}
		if (index($0, "}")) exit
	}' "$keys")
ed25519=$(printf '%s\n' "$strings" | sed -n 1p)
mldsa=$(printf '%s\n' "$strings" | sed -n '2,$p' | tr -d '\n')
echo "$ed25519" | grep -qE '^[0-9a-f]{64}$' || { echo "verify-feed.sh: no Ed25519 key for $channel in $keys" >&2; exit 1; }
[ -z "$mldsa" ] || [ ${#mldsa} -eq 5184 ] || { echo "verify-feed.sh: the $channel ML-DSA-87 key in $keys is not 2592 bytes" >&2; exit 1; }

field() { sed -n "s/^  \"$1\": \"\{0,1\}\([^\",]*\)\"\{0,1\},\{0,1\}\$/\1/p" "$feed"; }
[ "$(field channel)" = "$channel" ] || { echo "verify-feed.sh: $feed is not for the $channel channel" >&2; exit 1; }

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

printf 'quickdc-update 1\nchannel %s\nplatform %s\nversion %s\nurl %s\nsize %s\nsha256 %s\n' \
	"$(field channel)" "$(field platform)" "$(field version)" "$(field url)" "$(field size)" "$(field sha256)" > "$work/signed.txt"

# The public keys as SubjectPublicKeyInfo: the fixed prefix for the algorithm, then the key.
printf '302a300506032b6570032100%s' "$ed25519" | xxd -r -p > "$work/ed25519.der"
field signature | xxd -r -p > "$work/ed25519.sig"
openssl pkeyutl -verify -rawin -pubin -keyform DER -inkey "$work/ed25519.der" \
	-in "$work/signed.txt" -sigfile "$work/ed25519.sig" > /dev/null 2>&1 \
	|| { echo "verify-feed.sh: the Ed25519 signature of $feed does not verify against the $channel key" >&2; exit 1; }

if [ -n "$mldsa" ]; then
	signature=$(field mldsa87)
	[ -n "$signature" ] || { echo "verify-feed.sh: $feed has no ML-DSA-87 signature, which the $channel channel needs" >&2; exit 1; }
	printf '30820a32300b060960864801650304031303820a2100%s' "$mldsa" | xxd -r -p > "$work/mldsa.der"
	printf '%s' "$signature" | xxd -r -p > "$work/mldsa.sig"
	openssl pkeyutl -verify -rawin -pubin -keyform DER -inkey "$work/mldsa.der" \
		-in "$work/signed.txt" -sigfile "$work/mldsa.sig" > /dev/null 2>&1 \
		|| { echo "verify-feed.sh: the ML-DSA-87 signature of $feed does not verify against the $channel key" >&2; exit 1; }
	echo "$feed: Ed25519 and ML-DSA-87 signatures verify against the $channel keys"
else
	echo "$feed: the Ed25519 signature verifies against the $channel key"
fi

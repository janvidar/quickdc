#!/bin/sh
#
## Sign an update feed entry, as quickdc/tools/update-feed does, with OpenSSL's
## command line tool instead of a build of the core. Prints the signed feed.
##
##   sign-feed.sh <unsigned entry (feed-entry.sh)> <seed file: 64 hex digits> [ML-DSA-87 seed file]
##
## With the third, the feed is signed with ML-DSA-87 as well, which needs
## OpenSSL 3.5 or newer.
##
## The signed text is the one core/update/feed.cpp builds; the qdc scenario
## cli_update checks the two agree.
#

set -eu

[ $# -eq 2 ] || [ $# -eq 3 ] || { sed -n 's/^## \{0,1\}//p' "$0" >&2; exit 2; }
entry=$1 seedfile=$2 mldsafile=${3:-}

field() { sed -n "s/^  \"$1\": \"\{0,1\}\([^\",]*\)\"\{0,1\},\{0,1\}\$/\1/p" "$entry"; }
channel=$(field channel) platform=$(field platform) version=$(field version)
url=$(field url) size=$(field size) sha=$(field sha256)

for v in "$channel" "$platform" "$version" "$url" "$size" "$sha"; do
	[ -n "$v" ] || { echo "sign-feed.sh: $entry leaves out a field" >&2; exit 1; }
done

seed=$(tr -d ' \r\n' < "$seedfile")
echo "$seed" | grep -qE '^[0-9a-f]{64}$' || { echo "sign-feed.sh: $seedfile is not 64 lowercase hex digits" >&2; exit 1; }

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# The seed as a PKCS#8 private key: the fixed Ed25519 prefix, then the 32 bytes.
printf '302e020100300506032b657004220420%s' "$seed" | xxd -r -p > "$work/key.der"
openssl pkey -inform DER -in "$work/key.der" -out "$work/key.pem"

printf 'quickdc-update 1\nchannel %s\nplatform %s\nversion %s\nurl %s\nsize %s\nsha256 %s\n' \
	"$channel" "$platform" "$version" "$url" "$size" "$sha" > "$work/signed.txt"
openssl pkeyutl -sign -rawin -inkey "$work/key.pem" -in "$work/signed.txt" -out "$work/signature"
signature=$(xxd -p -c 256 "$work/signature" | tr -d '\n')

mldsa= more=
if [ -n "$mldsafile" ]; then
	mldsaseed=$(tr -d ' \r\n' < "$mldsafile")
	echo "$mldsaseed" | grep -qE '^[0-9a-f]{64}$' || { echo "sign-feed.sh: $mldsafile is not 64 lowercase hex digits" >&2; exit 1; }
	openssl genpkey -algorithm ML-DSA-87 -pkeyopt "hexseed:$mldsaseed" -out "$work/mldsa.pem" 2>/dev/null \
		|| { echo "sign-feed.sh: this OpenSSL cannot make ML-DSA-87 keys (3.5 or newer can)" >&2; exit 1; }
	openssl pkeyutl -sign -rawin -inkey "$work/mldsa.pem" -in "$work/signed.txt" -out "$work/mldsa"
	mldsa=$(xxd -p -c 256 "$work/mldsa" | tr -d '\n')
	[ ${#mldsa} -eq 9254 ] || { echo "sign-feed.sh: the ML-DSA-87 signature is ${#mldsa} hex digits, not 9254" >&2; exit 1; }
	# Built here: some shells drop the quotes of a ${x:+...} inside a here-document.
	more=$(printf ',\n  "mldsa87": "%s"' "$mldsa")
fi

cat <<J
{
  "format": 1,
  "channel": "$channel",
  "platform": "$platform",
  "version": "$version",
  "url": "$url",
  "size": $size,
  "sha256": "$sha",
  "signature": "$signature"$more
}
J

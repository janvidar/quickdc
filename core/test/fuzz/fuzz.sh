#!/bin/bash
#
## Run the fuzzers of a build configured with QUICKDC_FUZZ:
##
##   fuzz.sh BUILD WORK SECONDS [TARGET...]
##
## A processor each, SECONDS each, without a network, as what is fuzzed dials the
## addresses it is told. WORK/corpus is carried from one run to the next, which is
## what makes a short run worth it. WORK/last is this run's own directory: in it
## found/TARGET has the input of what was found, and log/TARGET.log its trace. Only
## names and counts are printed, since a log on GitHub is anybody's to read. Try an
## input again with BUILD/fuzz/fuzz_TARGET FILE.
#

set -eu

[ $# -ge 3 ] || { sed -n 's/^## \{0,1\}//p' "$0"; exit 2; }
here=$(cd -- "$(dirname -- "$0")" && pwd)
build=$(cd -- "$1" && pwd)
mkdir -p "$2/corpus"
work=$(cd -- "$2" && pwd)
seconds=$3
shift 3
if [ $# -eq 0 ]; then
	for program in "$build"/fuzz/fuzz_*; do set -- "$@" "${program##*/fuzz_}"; done
fi

unshare -rn true || { echo "fuzz.sh: no network namespace to be had here" >&2; exit 2; }

run=$(mktemp -d "$work/run.$(date +%Y%m%d-%H%M%S).XXXX")
ln -sfn "${run##*/}" "$work/last"
mkdir "$run/found" "$run/log" "$run/tmp" "$run/old" "$run/kept"
python3 "$here/seeds.py" "$run/seeds"

one() {
	set -eu
	name=$1
	log=$run/log/$name.log
	mkdir -p "$work/corpus/$name" "$run/found/$name" "$run/tmp/$name" "$run/kept/$name"
	# Leaks aside: most are the harness's own, and the tests look for those.
	export TMPDIR=$run/tmp/$name QT_QPA_PLATFORM=offscreen
	export ASAN_OPTIONS=detect_leaks=0:allocator_may_return_null=1 UBSAN_OPTIONS=print_stacktrace=1
	fuzzer=(unshare -rn "$build/fuzz/fuzz_$name" -timeout=25 -rss_limit_mb=2500 -max_len=4096)

	status=0
	"${fuzzer[@]}" -max_total_time="$seconds" -dict="$run/seeds/dict/$name" -artifact_prefix="$run/found/$name/" \
		"$work/corpus/$name" "$run/seeds/corpus/$name" > "$log" 2>&1 || status=$?
	runs=$(sed -n 's/^#\([0-9][0-9]*\).*/\1/p' "$log" | tail -n 1)

	# Only what adds something is carried on, or the corpus would grow without end.
	if "${fuzzer[@]}" -merge=1 "$run/kept/$name" "$work/corpus/$name" > "$log.merge" 2>&1; then
		mv "$work/corpus/$name" "$run/old/$name"
		mv "$run/kept/$name" "$work/corpus/$name"
	fi

	if [ "$status" -eq 0 ]; then
		rmdir "$run/found/$name"
		echo "$name: ${runs:-0} runs, nothing found"
	else
		echo "$name: FOUND SOMETHING after ${runs:-0} runs"
	fi
}
export -f one
export build work seconds run

printf '%s\n' "$@" | xargs -P "${JOBS:-$(nproc)}" -I{} bash -c 'one "$1"' _ {}
[ -z "$(ls -A "$run/found")" ]

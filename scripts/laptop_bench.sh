#!/bin/sh
# Builds a Release version, runs every test this computer can run, then runs
# orderbook_bench five times and prints the median and the full range.
# Everything goes into build-laptop, which starts from fresh settings each time.
# Plug a laptop in and close other programs first.
set -eu
cd "$(dirname "$0")/.."
build="build-laptop"
unset CXXFLAGS LDFLAGS
runs=5

for tool in cmake ctest c++; do
  command -v "$tool" > /dev/null && continue
  echo "$tool is missing. On a Mac: xcode-select --install, and brew install cmake" >&2
  exit 1
done

mkdir -p "$build"
rm -f "$build/CMakeCache.txt" "$build/result.txt" "$build"/run.*
echo "Building in $build (output in $build/build.log)"
if ! { cmake -S . -B "$build" -DCMAKE_BUILD_TYPE=Release &&
       cmake --build "$build" -j4; } > "$build/build.log" 2>&1; then
  tail -40 "$build/build.log" >&2
  exit 1
fi

echo "Testing"
if ! ctest --test-dir "$build" -j4 --output-on-failure > "$build/tests.log" 2>&1; then
  cat "$build/tests.log" >&2
  exit 1
fi

i=1
while [ $i -le $runs ]; do
  echo "Benchmark $i of $runs"
  "$build/orderbook_bench" > "$build/run.$i"
  i=$((i + 1))
done

if [ "$(uname -s)" = Darwin ]; then
  machine=$(sysctl -n machdep.cpu.brand_string)
else
  machine=$(sed -n 's/^model name[^:]*: *//p' /proc/cpuinfo | head -1)
fi
compiler=$(sed -n 's/^CMAKE_CXX_COMPILER:[A-Z]*=//p' "$build/CMakeCache.txt")
version=$("$compiler" --version)
commit=$(git rev-parse --short HEAD 2> /dev/null || echo unknown)
[ -z "$(git status --porcelain 2> /dev/null)" ] || commit="$commit plus uncommitted changes"

{
  echo
  echo "Machine:  ${machine:-unknown}, $(uname -sm)"
  echo "Compiler: $(echo "$version" | head -1), Release"
  echo "Commit:   $commit"
  echo "Date:     $(date +%Y-%m-%d)"
  echo "Tests:    $(grep -c 'Test *#.* Passed ' "$build/tests.log") passed, none failed"
  # Tests that skipped themselves, and those that were never set up.
  sed -n 's/^.*Test *#[0-9]*: \([a-z_0-9]*\) .*Skipped.*/Not run here: \1/p' "$build/tests.log"
  sed -n 's/^-- \(Not run here: .*\)/\1/p' "$build/build.log"
  echo
  awk '
    function add(name, value) {
      if (!(name in count)) order[++names] = name
      all[name, ++count[name]] = value + 0
    }
    function widen(name, low, high) {
      if (!(name in lowest) || low + 0 < lowest[name]) lowest[name] = low + 0
      if (!(name in highest) || high + 0 > highest[name]) highest[name] = high + 0
    }
    function median(name,   i, j, t, n) {
      n = count[name]
      for (i = 2; i <= n; ++i)
        for (j = i; j > 1 && all[name, j] < all[name, j - 1]; --j) {
          t = all[name, j]; all[name, j] = all[name, j - 1]; all[name, j - 1] = t
        }
      return all[name, (n + 1) / 2]
    }
    /ns\/op/ { add($1, $2); gsub(/[][]/, ""); widen($1, $4, $6) }
    /^mixed latency/ {
      for (i = 1; i < NF; ++i) if ($i ~ /^p[0-9.]+$/) { add($i, $(i + 1)); widen($i, $(i + 1), $(i + 1)) }
    }
    /^\(checksum/ { if (checksum != "" && checksum != $2) different = 1; checksum = $2 }
    /^clock/ { for (i = 1; i < NF; ++i) if ($(i + 1) == "ns" && (step == "" || $i + 0 < step)) step = $i + 0 }
    /^warning/ && !seen[$0]++ { notes = notes $0 "\n" }
    END {
      if (names != 8 || different || checksum == "" || step == "") { print "the benchmark output is not as expected" > "/dev/stderr"; exit 1 }
      print "ns for each operation     median   lowest - highest"
      for (i = 1; i <= names; ++i) {
        if (count[order[i]] != runs) { print "a run is incomplete" > "/dev/stderr"; exit 1 }
        label = order[i] ~ /^p/ ? "mixed, one by one, " order[i] : order[i]
        printf "%-24s %7.1f   %.1f - %.1f\n", label, median(order[i]), lowest[order[i]], highest[order[i]]
      }
      print "\nThe first five are averages over a whole pass: the median of " runs " runs, and the range of"
      print "all their passes. The others time each operation alone, so they include reading the"
      print "clock and are only good to about " step " ns. Quote the first five."
      printf "%s", notes
      printf "Checksum %s: the same number means the same orders and results.\n", substr(checksum, 1, length(checksum) - 1)
    }' runs=$runs "$build"/run.*
} > "$build/result.new"
mv "$build/result.new" "$build/result.txt"
cat "$build/result.txt"
echo
echo "Saved in $build/result.txt"

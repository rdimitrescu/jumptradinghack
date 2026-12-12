#!/bin/bash
# Builds the submission archive: <team>_<first1>_<first2>.zip with the code, REPORT.md,
# results-final/ (the artefacts) and build_and_run.sh. Usage: ./make_submission.sh [name.zip]
set -euo pipefail
cd "$(dirname "$0")"
name=${1:-12_Tudor_Robert.zip}
out=$(cd .. && pwd)/$name
rm -f "$out"
git ls-files -z | xargs -0 zip -q "$out"
zip -qr "$out" results-final
echo "wrote $out ($(du -h "$out" | cut -f1))"
unzip -l "$out" | tail -1

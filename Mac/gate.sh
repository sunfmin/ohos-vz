#!/usr/bin/env bash
# agent-xcode skeleton 42, 103b66df117e4292: agent-xcode upgrade rewrites this file while the hash matches the rest of it; delete this line to keep your edits.
# The definition of "may land" for OpenHarmony: the same for a person and for
# factorium (`agent-xcode help hand-in`). It signs nothing and needs no
# account (`agent-xcode help build-and-test`).
# It runs alone in its directory of the repository, whose root's gate runs it
# and runs `docfit check` and `slimfit check` once for the whole repository
# (`agent-xcode new --help`, "--in-repo").
set -euo pipefail
cd "$(dirname "$0")"

# The project is generated from project.yml, never committed
# (`agent-xcode help shape`).
xcodegen generate --quiet

# The repository kept to agent-xcode's rules: each finding of `agent-xcode
# doctor` fails the gate, and a deliberate departure is declared in
# agent-xcode.toml as a [[departure]] with its decision record
# (`agent-xcode doctor --help`).
doctor=$(agent-xcode doctor)
if [ "$doctor" != '{"findings":[]}' ]; then
	echo "gate: agent-xcode doctor found drift from the rules; fix each finding, or declare a deliberate one as a [[departure]] in agent-xcode.toml: $doctor" >&2
	exit 1
fi


# Every tie truefit judges without the real system, in one run (`truefit
# check --help`): each stand-in of a program the app drives answers the cases
# of its contract, and each promise of the decisions in docs/adr is tied to
# the test that keeps it (truefit.toml says where a stand-in goes). Real
# runs, models and seeds are `truefit next --all`'s, in factorium.toml's
# [idle], never the gate's. A truefit older than `truefit_needed` has no
# `check`: the gate stops, naming the upgrade, rather than check less.
truefit_needed=0.1.44
truefit_version=$(truefit --version 2>/dev/null | sed -n 's/^truefit \([0-9]*\.[0-9]*\.[0-9]*\).*/\1/p') || true
oldest=$(printf '%s\n%s\n' "$truefit_needed" "${truefit_version:-0.0.0}" | sort -t. -k1,1n -k2,2n -k3,3n | sed -n 1p)
if [ -z "$truefit_version" ] || [ "$oldest" != "$truefit_needed" ]; then
	echo "gate: the gate runs \`truefit check\`, which needs truefit $truefit_needed or newer, and this PATH has ${truefit_version:+truefit }${truefit_version:-no truefit}: \`brew upgrade sunfmin/tap/truefit\` (\`brew install sunfmin/tap/truefit\` where it is missing), then run the gate again" >&2
	exit 1
fi
# The package's tests are built first, so truefit.toml's `tests_limit` judges
# the listing of them, not a compile as long as the host is loaded. They are
# built as that listing builds them, with coverage or without: SwiftPM compiles
# the package again when the two differ.
coverage=
if grep -q '^tests = .*--enable-code-coverage' truefit.toml; then
	coverage=--enable-code-coverage
fi
swift build --quiet --build-tests $coverage --package-path Packages/OpenHarmonyKit
truefit check

# The package's tests on the host; the root's `slimfit check` holds them to
# its baseline.
swift test --quiet --package-path Packages/OpenHarmonyKit

# Each xcodebuild run builds into a directory of its own inside this tree, so
# worktrees never share a build, a package cache or a result bundle
# (`agent-xcode help build-and-test`).
build=.build/gate
# A test that hangs (a sheet nobody answers, a wait that never ends) fails at
# its time limit instead of holding the simulator and every gate queued
# behind it.
limits="-test-timeouts-enabled YES -default-test-execution-time-allowance 300 -maximum-test-execution-time-allowance 300"
# A run that fails prints what each failing test recorded, from its result
# bundle: `-quiet` names the tests alone, and the bundle may be gone by the
# time anyone reads the log. A run that failed with no failed test (a build
# error, a test host that never launched) prints what else the bundle holds,
# or why it could not be read.
failed() { # <result bundle>
	local tests part held
	tests=$(xcrun xcresulttool get test-results tests --path "$1" 2>/dev/null |
		jq -r '.. | objects | select(.nodeType? == "Test Case" and .result? == "Failed") | .name as $test |
			.. | objects | select(.nodeType? == "Failure Message") | "gate: \($test) failed: \(.name)"') || true
	if [ -n "$tests" ]; then
		printf '%s\n' "$tests" >&2
		exit 1
	fi
	echo "gate: xcodebuild failed, and no failed test was read from $1; what else it holds:" >&2
	for part in "test-results summary" build-results; do
		# $part unquoted: a subcommand of one word or two.
		if held=$(xcrun xcresulttool get $part --path "$1" 2>&1); then
			held=$(printf '%s' "$held" | jq -r '
				(if .result? then "tests: \(.result), \(.totalTestCount) run" else "build: \(.status)" end),
				(.testFailures[]? | "\(.testName) failed: \(.failureText)"),
				(.topInsights[]? | .text),
				(.errors[]? | "\(.issueType): \(.message)\(if .sourceURL then " (\(.sourceURL))" else "" end)")' 2>&1) || true
		else
			held="could not be read: $held"
		fi
		printf '%s\n' "$held" | sed "s/^/gate: $part: /" >&2
	done
	exit 1
}

# The Mac's render tests, in the app on this host (`agent-xcode help render`).
rm -rf "$build/macos.xcresult"
xcodebuild test -quiet -project OpenHarmony.xcodeproj -scheme OpenHarmonyMac \
	-destination platform=macOS -only-testing:OpenHarmonyMacRenderTests \
	$limits \
	-derivedDataPath "$build/macos" -clonedSourcePackagesDirPath "$build/packages" \
	-resultBundlePath "$build/macos.xcresult" CODE_SIGNING_ALLOWED=NO ||
	failed "$build/macos.xcresult"

# The render tests' pictures, kept in lightbox for a person to look at, when
# it is on the PATH: each version of each, a new one only when its bytes
# change (`lightbox add --help`). Neither its absence nor its refusal fails
# the gate: each is one line, and the gate goes on. A screen that changed and
# that no commit describes does, once its picture is kept (`agent-xcode help
# render`, "Saying what changed").
if command -v lightbox >/dev/null 2>&1; then
	# On the Mac they leave the app's sandbox only through the result bundle:
	# exported beside the simulator's, into `Tests/Render/out/macOS<edition>`,
	# each named as the test named it (xcresulttool suffixes `_<n>_<UUID>`), so
	# a run that draws the same screen gives the same path. lightbox's manifest
	# is recorded whole each time it changes, each naming the pictures of the
	# one before and more: the one naming the most is kept, whatever the order
	# xcresulttool lists them in.
	exported=$build/attachments
	export_pictures() { # <result bundle> <directory>
		rm -rf "$exported" "$2" && mkdir -p "$2" &&
			xcrun xcresulttool export attachments --path "$1" --output-path "$exported" >/dev/null &&
			awk -F'"' '/"exportedFileName"/ { file = $4 } /"suggestedHumanReadableName"/ { name = $4 }
				/}/ { if (file != "" && name != "") { sub(/_[0-9]+_[0-9A-F-]+\./, ".", name); print file "\t" name } file = ""; name = "" }' \
				"$exported/manifest.json" >"$exported.tsv" &&
			while IFS="$(printf '\t')" read -r file name; do
				if [ "$name" = lightbox.json ] && [ -f "$2/$name" ] &&
					[ "$(grep -c '"screen"' "$exported/$file")" -le "$(grep -c '"screen"' "$2/$name")" ]; then
					continue
				fi
				cp "$exported/$file" "$2/$name" || return 1
			done <"$exported.tsv"
	}
	if ! export_pictures "$build/macos.xcresult" Tests/Render/out/macOS; then
		echo "gate: the Mac's render pictures could not be exported from $build/macos.xcresult, so lightbox lacks them; the gate goes on" >&2
	fi
	if ! lightbox add --submitter "agent-xcode gate" Tests/Render/out >"$build/lightbox.json" 2>"$build/lightbox.err"; then
		echo "gate: lightbox add refused the render tests' pictures, so lightbox lacks them; the gate goes on: $(cat "$build/lightbox.json" "$build/lightbox.err" | tr -d '\n')" >&2
	elif ! undescribed=$(jq -r '.undescribed // [] | .[]' "$build/lightbox.json" 2>&1); then
		echo "gate: lightbox add's answer in $build/lightbox.json could not be read, so no screen is held to its text; the gate goes on: $(printf '%s' "$undescribed" | tr -d '\n')" >&2
	elif [ -n "$undescribed" ]; then
		echo "gate: these screens changed and no commit says what changed; their pictures are in lightbox. Commit a trailer for each, with \`git commit --allow-empty\` when the change is committed already, and run the gate again (\`lightbox add --help\` says how a text is written; \`agent-xcode help render\` what to do when you changed none):" >&2
		printf '%s\n' "$undescribed" | sed 's/.*/Screen-Change: &: <what a person sees differ, and why>/' >&2
		# A lightbox too old to answer `misplaced` leaves it out: nothing more.
		misplaced=$(jq -r '.misplaced // [] | .[] | "commit \(.commit): Screen-Change: \(.of): \(.text)"' "$build/lightbox.json" 2>/dev/null || true)
		if [ -n "$misplaced" ]; then
			echo "gate: these commits hold a Screen-Change line git does not read as a trailer: it must be in the message's last paragraph, with no blank line before the other trailers (Co-Authored-By). Move each into the last paragraph of a commit of its own (\`git commit --allow-empty\`):" >&2
			printf '%s\n' "$misplaced" >&2
		fi
		exit 1
	fi
else
	echo "gate: lightbox is not on the PATH, so the render tests' pictures are only in Tests/Render/out; the gate goes on" >&2
fi

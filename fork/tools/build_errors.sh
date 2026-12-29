#!/usr/bin/env bash
# Run a command of the release build, keep its output in a log, and when it fails repeat its errors as ::error::
# annotations: the public API shows those without a sign-in. GitHub keeps about ten per step, so there are at most
# nine (the step adds its own for the exit status), distinct messages first and several lines in each.
#
# Usage: build_errors.sh LOG COMMAND [ARG]...   The exit status is the command's.
log=$1
shift
"$@" 2>&1 | tee "$log"
status=${PIPESTATUS[0]}
[ "$status" -eq 0 ] && exit 0

awk '
function add(line,   key, at) {
	while (root != "" && (at = index(line, root))) line = substr(line, 1, at - 1) substr(line, at + length(root) + 1)
	line = substr(line, 1, 600)
	if (line in seen) return
	seen[line] = 1
	key = line
	if (match(key, /(fatal )?error.*|undefined reference.*/)) key = substr(key, RSTART)
	if (key in keys) again[++repeats] = line
	else { keys[key] = 1; first[++distinct] = line }
}
function flush_cmake() {
	if (block != "") add(block)
	block = ""
	more = 0
}
BEGIN { root = ENVIRON["GITHUB_WORKSPACE"] }
{ sub(/\r$/, "") }
# The message of a CMake error follows it, indented.
more > 0 && /^([ \t]|$)/ { if ($0 != "") { block = block "\n" $0; more-- } next }
{ flush_cmake() }
/^CMake Error/ { block = $0; more = 5; next }
/(^|[^A-Za-z_])(fatal )?error( [A-Z]+[0-9]+)?:|undefined reference to/ { add($0) }
{ tail[NR % 40] = $0 }
END {
	flush_cmake()
	n = 0
	for (i = 1; i <= distinct; i++) lines[++n] = first[i]
	for (i = 1; i <= repeats; i++) lines[++n] = again[i]
	# A comma would end the title there; the runner turns %2C back into one.
	title = "Build errors%2C " distinct " distinct"
	if (n == 0) {
		title = "Build failed without an error line%2C end of the log"
		for (i = NR - 39; i <= NR; i++) if (i > 0 && tail[i % 40] != "") lines[++n] = substr(tail[i % 40], 1, 600)
	}
	per = int((n + 8) / 9)
	i = 1
	for (note = 1; note <= 9 && i <= n; note++) {
		text = ""
		for (count = 0; count < per && i <= n && length(text) + length(lines[i]) < 3900; count++) {
			text = text (count ? "\n" : "") lines[i++]
		}
		gsub(/%/, "%25", text)
		gsub(/\n/, "%0A", text)
		print "::error title=" title " (" note ")::" text
	}
}
' "$log"
exit "$status"

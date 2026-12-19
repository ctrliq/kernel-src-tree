#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
#
# Runs a set of tests in a given subdirectory.
export skip_rc=4
export timeout_rc=124
export pass_rc=0
export logfile=/dev/stdout
export per_test_logging=
export per_test_timing=

# Defaults for "settings" file fields:
# "timeout" how many seconds to let each test run before failing.
export kselftest_default_timeout=45

# There isn't a shell-agnostic way to find the path of a sourced file,
# so we must rely on BASE_DIR being set to find other tools.
if [ -z "$BASE_DIR" ]; then
	echo "Error: BASE_DIR must be set before sourcing." >&2
	exit 1
fi

# If Perl is unavailable, we must fall back to line-at-a-time prefixing
# with sed instead of unbuffered output.
tap_prefix()
{
	if [ ! -x /usr/bin/perl ]; then
		sed -e 's/^/# /'
	else
		"$BASE_DIR"/kselftest/prefix.pl
	fi
}

tap_timeout()
{
	# Make sure tests will time out if utility is available.
	if [ -x /usr/bin/timeout ] ; then
		/usr/bin/timeout --foreground "$kselftest_timeout" "$1"
	else
		"$1"
	fi
}

# Print the system uptime in hundredths of a second.
uptime_cs()
{
	local up idle

	read up idle < /proc/uptime
	# Prefix the fraction with 1 so that a leading 0 isn't parsed as octal.
	echo $((${up%.*} * 100 + 1${up#*.} - 100))
}

run_one()
{
	DIR="$1"
	TEST="$2"
	NUM="$3"

	BASENAME_TEST=$(basename $TEST)

	# Reset any "settings"-file variables.
	export kselftest_timeout="$kselftest_default_timeout"
	# Load per-test-directory kselftest "settings" file.
	settings="$BASE_DIR/$DIR/settings"
	if [ -r "$settings" ] ; then
		while read line ; do
			# Skip comments.
			if echo "$line" | grep -q '^#'; then
				continue
			fi
			field=$(echo "$line" | cut -d= -f1)
			value=$(echo "$line" | cut -d= -f2-)
			eval "kselftest_$field"="$value"
		done < "$settings"
	fi

	TEST_HDR_MSG="selftests: $DIR: $BASENAME_TEST"
	echo "# $TEST_HDR_MSG"
	rharch=$(uname -m)
	for rhskipped in $kselftest_rhskip; do
		if [ $rhskipped = $BASENAME_TEST -o $rhskipped = $BASENAME_TEST:$rharch ]; then
			echo "ok $test_num $TEST_HDR_MSG # skipped in RHEL"
			return 0
		fi
	done
	if [ ! -x "$TEST" ]; then
		echo -n "# Warning: file $TEST is "
		if [ ! -e "$TEST" ]; then
			echo "missing!"
		else
			echo "not executable, correct this."
		fi
		echo "not ok $test_num $TEST_HDR_MSG"
	else
		cd `dirname $TEST` > /dev/null
		if [ -n "$per_test_timing" ]; then
			start=$(uptime_cs)
		fi
		(((( tap_timeout ./$BASENAME_TEST 2>&1; echo $? >&3) |
			tap_prefix >&4) 3>&1) |
			(read xs; exit $xs)) 4>>"$logfile"
		rc=$?
		# A test that timed out may have been killed in the middle of
		# printing a line. Terminate it, so that what is printed next
		# doesn't end up on that line.
		if [ "$rc" -eq "$timeout_rc" ]; then
			echo "#" >> "$logfile"
		fi
		if [ -n "$per_test_timing" ]; then
			elapsed=$(($(uptime_cs) - start))
			printf '# time: %d.%02ds\n' \
				$((elapsed / 100)) $((elapsed % 100))
		fi
		case "$rc" in
		"$pass_rc")
			echo "ok $test_num $TEST_HDR_MSG";;
		"$skip_rc")
			echo "ok $test_num $TEST_HDR_MSG # SKIP";;
		"$timeout_rc")
			echo "not ok $test_num $TEST_HDR_MSG # TIMEOUT $kselftest_timeout seconds";;
		*)
			echo "not ok $test_num $TEST_HDR_MSG # exit=$rc";;
		esac
		cd - >/dev/null
	fi
}

run_many()
{
	echo "TAP version 13"
	DIR="${PWD#${BASE_DIR}/}"
	test_num=0
	total=$(echo "$@" | wc -w)
	echo "1..$total"
	for TEST in "$@"; do
		BASENAME_TEST=$(basename $TEST)
		test_num=$(( test_num + 1 ))
		if [ -n "$per_test_logging" ]; then
			logfile="/tmp/$BASENAME_TEST"
			cat /dev/null > "$logfile"
		fi
		run_one "$DIR" "$TEST" "$test_num"
	done
}

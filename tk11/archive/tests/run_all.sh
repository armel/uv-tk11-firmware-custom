#!/bin/sh
# Runs all the tests, without any radio: side by side, then those that need the whole computer.
# Compile the firmware first (./compile-firmware.sh, then ./compile-firmware.sh Custom).
cd "$(dirname "$0")/../../.." || exit 1
TESTS="test_layout test_squelch test_ram_probe test_serial test_boot_version test_serial_speed test_flash test_code_key test_check_signature test_chirp test_front_end test_transmit"
out=$(mktemp -d) || exit 1; code=0
for test in $TESTS; do
    { tk11/flash/.venv/bin/python -B tk11/archive/tests/$test.py > "$out/$test" 2>&1 || touch "$out/$test.failed"; } &
done
wait
EMULATED="test_lights test_slots test_multiconfig test_multiboot test_apps"
for test in $EMULATED; do
    tk11/flash/.venv/bin/python -B tk11/archive/tests/$test.py > "$out/$test" 2>&1 || touch "$out/$test.failed"
done
for test in $TESTS $EMULATED; do
    echo "== $test"; cat "$out/$test"
    if [ -e "$out/$test.failed" ]; then failed="$failed $test"; code=1; fi
done
rm -r "$out"
if [ $code = 0 ]; then echo "== all the tests pass"; else echo "== FAILED:$failed"; fi
exit $code

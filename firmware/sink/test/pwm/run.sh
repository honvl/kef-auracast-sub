#!/bin/sh
# Host test of rev A's PWM audio output: builds src/modules/pwm_dsp.c unchanged plus pwm_test.c (an
# exact model of the board's analog path) with the PC's gcc and runs it. Exit status 0 = all passed.
#   sh AuracastSub/fw/sink/test/pwm/run.sh
# Needs gcc (or cc or clang). On Windows without one it runs itself inside WSL (any distro with gcc).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
CC=${CC:-}
if [ -z "$CC" ]; then
  for c in gcc cc clang; do
    if command -v $c >/dev/null 2>&1; then CC=$c; break; fi
  done
fi
if [ -z "$CC" ]; then
  if command -v wsl.exe >/dev/null 2>&1 && command -v cygpath >/dev/null 2>&1; then
    # MSYS_NO_PATHCONV: Git Bash must not turn the Linux path back into a Windows one
    W=$(MSYS_NO_PATHCONV=1 wsl.exe wslpath -u "$(cygpath -m "$HERE")" | tr -d '\r')
    MSYS_NO_PATHCONV=1 exec wsl.exe sh "$W/run.sh"
  fi
  echo "no C compiler found (gcc, cc or clang)" >&2
  exit 2
fi
OUT=${TMPDIR:-/tmp}/auracastsub_pwm_test
# RAMP_MS: the firmware's default CONFIG_AURACASTSUB_PWM_RAMP_MS
$CC -O2 -std=c11 -Wall -Wextra -DPWM_DSP_TEST -DPWM_DSP_RAMP_MS=${RAMP_MS:-5} \
  -I"$HERE/../../src/modules" "$HERE/pwm_test.c" "$HERE/../../src/modules/pwm_dsp.c" -lm -o "$OUT"
nice -n 19 "$OUT"

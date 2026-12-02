#!/usr/bin/env bash
# One-shot boot digest: runs scarlett_boot, then prints everything needed to
# triage the first real fault (first skips, caller disassembly, abort block).
# usage: bash scripts/boot_diag.sh "<game dir>" "<game exe>" [extra scarlett_boot args...]
set -u
GAME_DIR=${1:?game dir}
GAME_EXE=${2:?path to game exe}
shift 2
BOOT=${SCARLETT_BOOT:-./build/scarlett_boot}
OBJDUMP=${OBJDUMP:-llvm-objdump}
LOG=${SCARLETT_LOG:-/tmp/scarlett_boot.log}
PREF=0x140000000   # preferred ImageBase used by llvm-objdump addresses

if [ "${SCARLETT_NO_RUN:-0}" != "1" ]; then
    "$BOOT" "$GAME_DIR" --allow-unresolved-imports "$@" >"$LOG" 2>&1
    echo "EXIT=$?"
fi

echo "=== log: $LOG ($(wc -l <"$LOG") lines) ==="
echo "--- TLS / allocator hooks ---"
grep -E "GUEST_TLS|RAGE_ALLOC" "$LOG" | tail -n 5
echo "--- counts ---"
echo "segv skips logged : $(grep -c 'GUEST_SEGV_SKIP\] Fault' "$LOG")"
echo "unique skip RIPs  : $(grep -o 'GUEST_SEGV_SKIP\] Fault at RIP=0x[0-9A-Fa-f]*' "$LOG" | sort -u | wc -l)"
echo "trap resumes      : $(grep -c 'GUEST_TRAP\] Resuming' "$LOG")"

echo "--- first 3 skip faults (with callers) ---"
grep -m3 -A4 'GUEST_SEGV_SKIP\] Fault' "$LOG"

echo "--- last 25 lines ---"
tail -n 25 "$LOG"

# Disassemble around the first call-site return candidate of the first fault.
RVA=$(grep -m1 -A6 'GUEST_SEGV_SKIP\] Fault' "$LOG" | grep -m1 'ret? RVA' |
      sed -n 's/.*RVA +0x0*\([0-9A-Fa-f][0-9A-Fa-f]*\).*/\1/p')
if [ -n "${RVA:-}" ]; then
    VA=$(( PREF + 0x$RVA ))
    printf -- '--- caller of first fault: RVA +0x%s (VA 0x%X) ---\n' "$RVA" "$VA"
    "$OBJDUMP" -d --start-address=$(( VA - 0x60 )) --stop-address=$(( VA + 0x10 )) "$GAME_EXE" 2>&1 | tail -n +7
else
    echo "(no ret? candidate found for the first fault)"
fi

# Host-side fault (crash inside scarlett_boot itself): symbolize it.
HMOD=$(grep -m1 '^HostModule' "$LOG" | sed 's/^HostModule *: *//')
HOFF=$(grep -m1 '^HostOffset' "$LOG" | sed 's/^HostOffset *: *//')
if [ -n "${HOFF:-}" ] && [ -f "${HMOD:-}" ]; then
    echo "--- HOST FAULT symbol ($HMOD $HOFF) ---"
    addr2line -f -C -i -e "$HMOD" "$HOFF" 2>&1
fi

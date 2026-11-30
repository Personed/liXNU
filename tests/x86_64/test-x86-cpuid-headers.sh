#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
export LC_ALL=C

repo=$(cd "$(dirname "$0")/../.." && pwd -P)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
mkdir -p "$work/old/asm" "$work/new/asm/cpuid" "$work/both/asm/cpuid" "$work/missing/asm"

cat > "$work/declarations" <<'EOF'
void cpuid(unsigned int, unsigned int *, unsigned int *, unsigned int *, unsigned int *);
void cpuid_count(unsigned int, int, unsigned int *, unsigned int *, unsigned int *, unsigned int *);
EOF
cp "$work/declarations" "$work/old/asm/processor.h"
cp "$work/declarations" "$work/new/asm/cpuid/api.h"
printf '%s\n' '#include <asm/cpuid/api.h>' > "$work/both/asm/processor.h"
{
  printf '%s\n' '#ifndef FAKE_CPUID_API_H' '#define FAKE_CPUID_API_H'
  cat "$work/declarations"
  printf '%s\n' '#endif'
} > "$work/both/asm/cpuid/api.h"
: > "$work/new/asm/processor.h"
: > "$work/missing/asm/processor.h"
cat > "$work/probe.c" <<'EOF'
#include "x86_64_linux_cpuid.h"
int main(void)
{
    unsigned int a, b, c, d;
    cpuid(0, &a, &b, &c, &d);
    cpuid_count(7, 0, &a, &b, &c, &d);
    return 0;
}
EOF

for profile in old new both; do
  "${CC:-cc}" -std=c11 -Werror=implicit-function-declaration -fsyntax-only -nostdinc \
    -I "$work/$profile" -I "$repo/xnu-ko" "$work/probe.c"
done
if "${CC:-cc}" -std=c11 -Werror=implicit-function-declaration -fsyntax-only -nostdinc \
    -I "$work/missing" -I "$repo/xnu-ko" "$work/probe.c" > "$work/missing.log" 2>&1; then
  echo "CPUID fixture unexpectedly compiled without either declaration" >&2
  exit 1
fi
for symbol in cpuid cpuid_count; do
  if ! grep -Eq "error: (implicit declaration of function|call to undeclared function).*${symbol}([^[:alnum:]_]|$)" "$work/missing.log"; then
    cat "$work/missing.log" >&2
    echo "missing-declaration diagnostic for $symbol was not found" >&2
    exit 1
  fi
done
echo "old and split Linux CPUID header fixtures passed"

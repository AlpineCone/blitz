#!/bin/bash
# Compares tests/x86/encodings.txt, or the given list, with what LLVM's disassembler says about
# the same bytes. Prints every difference. Needs llvm-mc, or the program in LLVM_MC.
set -euo pipefail
list=${1:-$(dirname "$0")/encodings.txt}
mc=${LLVM_MC:-llvm-mc-19}
diff <(cut -d' ' -f2- "$list") \
     <(cut -d' ' -f1 "$list" | sed 's/../0x& /g' |
           "$mc" --disassemble --triple=x86_64 --mattr=+avx512f,+fma --output-asm-variant=1 |
           sed -E '/^\s*\.(text|section)/d; s/^\s+//; s/\t/ /g; s/\s+#.*$//; /^$/d; s/^rep  (\w+).*/rep \1/' |
           sed -z 's/\nlock\n/\nlock /g') &&
    echo "$(wc -l < "$list") instructions agree"

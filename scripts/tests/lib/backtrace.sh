# The panic report's backtrace, read from a debug log and named through scripts/symbolize.sh. Source it
# after scripts/qemu-lib.sh. The oracle is the symbol table (nm), which shares no code with addr2line.
#
#   symbolized <log> <out>        run scripts/symbolize.sh on <log> with build/kernel.elf into <out>
#                                 ("#<i> <function> <file>:<line>" per frame); fails if it fails or prints nothing
#   frame_address <log> <n>       the address of frame #<n> in the report in <log> (0x...), nothing if absent
#   frame_function <out> <n>      the function symbolize.sh named for frame #<n> in <out>
#   function_at <elf> <address>   the function (T/t symbol) that holds <address>, by nm
symbolized() {
    local log="$1" out="$2"
    tr -d '\r' < "$log" > "$out.in"
    scripts/symbolize.sh "$out.in" build/kernel.elf > "$out" 2> "$out.err" && [ -s "$out" ]
}

frame_address() {
    tr -d '\r' < "$1" | awk -v n="#$2" '$1 == n && $2 ~ /^0x[0-9a-fA-F]+$/ { print $2; exit }'
}

frame_function() {
    awk -v n="#$2" '$1 == n { print $2; exit }' "$1"
}

function_at() {
    # Bash numbers are signed 64-bit: flipping the top bit keeps the unsigned order of x86-64 kernel
    # addresses (0xffffffff8...) when they are compared.
    local elf="$1" addr=$(($2 ^ (1 << 63))) a t name best=
    while read -r a t name; do
        case "$t" in T | t) ;; *) continue ;; esac
        (( (16#$a ^ (1 << 63)) <= addr )) && best="$name" || break
    done < <("${RORTHOX_ARCH:-i686}"-elf-nm -n "$elf")
    echo "$best"
}

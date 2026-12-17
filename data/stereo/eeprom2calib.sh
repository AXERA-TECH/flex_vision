#!/bin/sh
#
# eeprom2calib.sh - read the SC132GS stereo module factory calibration from the
# module I2C EEPROM and regenerate calibration.ini for flex_vision.
#
# POSIX shell + POSIX awk only: no Python, no i2c-tools bindings. Runs on a
# busybox rootfs (ash + busybox awk). The EEPROM map follows
# EEprom_map_for_S316L (parameter_version 0x03), the same map the AX637
# sample_stereo_depth reference tool uses.
#
#   device      : I2C bus 0 (/dev/i2c-0)
#   slave       : 0x50 (7-bit address)
#   addressing  : 16-bit word address, little-endian payload
#   bytes used  : 379 (0x0000 .. 0x017A)
#
# Only the fields consumed by flex_vision are emitted. The output is parsed by
# src/sdk_hal/sdk_hal_stereo.c, which accepts only "value = ..." entries, so the
# section layout below must not change.
#
# Usage:
#   ./eeprom2calib.sh                            # read i2c-0/0x50, write ./calibration.ini
#   ./eeprom2calib.sh -d 1                       # another I2C bus
#   ./eeprom2calib.sh -a 0x51                    # another slave address
#   ./eeprom2calib.sh -o /opt/etc/calibration.ini
#   ./eeprom2calib.sh -n                         # parse and print only
#   ./eeprom2calib.sh -f dump.txt                # offline: i2ctransfer/od text
#
# Notes:
#   - Values are raw little-endian float32 decodes, written exactly as the module
#     stores them. The right camera ships k1..k6 with large magnitudes; the vendor
#     confirms this is a valid rational-model form (numerator and denominator are
#     scaled by the same factor, e.g. 5/2 and 50/20), so no value is adjusted or
#     flagged here.
#   - Floats are printed with 9 significant digits, enough to recover the exact
#     float32 value; some therefore look shorter than in a hand-edited file.
#   - All EEPROM offsets inside the awk program are decimal literals on
#     purpose: mawk and busybox awk do not accept 0x... constants in source.
#

set -u

PROG=$(basename "$0")
REQUIRED_BYTES=379

# The stereo EEPROM answers on i2c-1 on the AX650A + SC132GS module, but other
# carriers wire it to i2c-0. Probe in this order unless -d is given.
PROBE_BUSES="1 0"
DEFAULT_ADDR=0x50

usage() {
    cat <<EOF
Usage: $PROG [options]

Read the module EEPROM calibration and write calibration.ini.

Options:
  -d, --device BUS     I2C bus number or /dev/i2c-N path (default: autodetect)
  -a, --addr ADDR      7-bit EEPROM slave address (default: $DEFAULT_ADDR)
  -o, --output FILE    output ini path (default: <script dir>/calibration.ini)
  -n, --dry-run        print the ini to stdout, do not write the file
  -f, --from-hex FILE  parse a hex dump file instead of touching I2C
  -h, --help           show this help
EOF
}

die() {
    printf '%s: %s\n' "$PROG" "$*" >&2
    exit 1
}

# ---------------------------------------------------------------- I2C reading

# Print the EEPROM contents as hex bytes ("03 02 02 ...").
read_eeprom() {
    bus=$1
    addr=$2
    count=$3

    if command -v i2ctransfer >/dev/null 2>&1; then
        i2ctransfer -y -f "$bus" "w2@$addr" 0x00 0x00 "r$count"
        return $?
    fi

    # Fall back to the sysfs node exposed by the at24 driver.
    hex=${addr#0x}
    while [ ${#hex} -lt 4 ]; do hex=0$hex; done
    node=/sys/bus/i2c/devices/$bus-$hex/eeprom
    if [ -r "$node" ]; then
        dd if="$node" bs=1 count="$count" 2>/dev/null | od -An -v -tx1
        return $?
    fi

    printf '%s: no i2ctransfer and no readable %s\n' "$PROG" "$node" >&2
    return 1
}

# Return 0 when the EEPROM answers on this bus. Uses positional parameters
# only: POSIX sh has no local variables, and assigning to "bus" here would
# overwrite the caller's value and defeat the autodetect loop.
probe_bus() {
    if command -v i2ctransfer >/dev/null 2>&1; then
        if i2ctransfer -y -f "$1" "w2@$2" 0x00 0x00 r1 >/dev/null 2>&1; then
            return 0
        fi
        return 1
    fi

    _hex=${2#0x}
    while [ ${#_hex} -lt 4 ]; do _hex=0$_hex; done
    [ -r "/sys/bus/i2c/devices/$1-$_hex/eeprom" ]
}

# ---------------------------------------------------------------- ini builder

# Usage: build_ini <raw-hex-text-file> <message-file>
# The ini goes to stdout; warnings and the one-line summary go to <message-file>.
build_ini() {
    awk -v required="$REQUIRED_BYTES" -v msgfile="$2" '
    # See fmt(): 9 significant digits is FLT_DECIMAL_DIG for binary32.
    BEGIN {
        sig_digits      = 9
        plain_max_chars = 32
    }

    function hexval(s,   i, v, n) {
        v = 0
        n = length(s)
        for (i = 1; i <= n; i++) {
            v = v * 16 + index("0123456789abcdef", tolower(substr(s, i, 1))) - 1
        }
        return v
    }

    function u8(off) {
        return b[off]
    }

    function u16(off) {
        return b[off] + b[off + 1] * 256
    }

    # 2^n without the ^ operator: busybox awk can be built without math
    # support, in which case "^" aborts the whole program.
    function pow2(n,   r) {
        r = 1
        if (n >= 0) {
            while (n-- > 0) {
                r = r * 2
            }
        } else {
            while (n++ < 0) {
                r = r / 2
            }
        }
        return r
    }

    # IEEE-754 binary32 assembled from four little-endian bytes.
    function f32(off,   v, s, e, f, m, p) {
        v = b[off] + b[off + 1] * 256 + b[off + 2] * 65536 + b[off + 3] * 16777216
        s = (v >= 2147483648) ? -1 : 1
        if (s < 0) {
            v = v - 2147483648
        }
        e = int(v / 8388608)
        f = v - e * 8388608
        if (e == 0 && f == 0) {
            return 0
        }
        if (e == 255) {
            return 0
        }
        m = (e == 0) ? f / 8388608 : 1 + f / 8388608
        p = (e == 0) ? -126 : e - 127
        return s * m * pow2(p)
    }

    function ascii(off, len,   i, byte, out) {
        out = ""
        for (i = 0; i < len; i++) {
            byte = b[off + i]
            if (byte == 0 || byte == 255) {
                break
            }
            out = out sprintf("%c", (byte >= 32 && byte < 127) ? byte : 46)
        }
        return out
    }

    # Text that round-trips as float32, preferring plain decimal notation.
    #
    # sig_digits = 9 is the theoretical minimum for a binary32 round trip
    # (C11 FLT_DECIMAL_DIG == 9), and it also matches the hand-maintained
    # calibration.ini best: 17 of its 33 values come out byte-identical, versus
    # 12 when printing 10 digits. The remaining differences are unavoidable:
    # the original file holds the vendor spreadsheet decimals, while the EEPROM
    # only stores their float32 rounding, so several decimals map to the same
    # 4-byte value and the original text cannot be reconstructed from the chip.
    #
    # Values whose %.10g form is exponential are re-spelled as plain decimals by
    # MOVING the decimal point of the %g digits, never by re-formatting the
    # number with more precision. Re-formatting would add significant digits
    # that were never printed (e.g. -2.276079385e-06 would become
    # -0.0000022760793854), which is what makes a diff look like precision was
    # gained. Bounded by plain_max_chars: beyond that the exponent form wins.
    function fmt(v,   s, e, mant, expo, sign, intpart, frac, digits, point, out, i) {
        if (v == 0) {
            return "0"
        }
        # Build "%.10g" by hand: busybox awk rejects %.*g dynamic precision.
        s = sprintf("%." sig_digits "g", v)
        if (s !~ /[eE]/) {
            return s
        }

        # Split "<sign><mantissa>e<expo>".
        sign = ""
        if (substr(s, 1, 1) == "-") {
            sign = "-"
            s = substr(s, 2)
        }
        e = index(s, "e")
        if (e == 0) {
            e = index(s, "E")
        }
        mant = substr(s, 1, e - 1)
        expo = substr(s, e + 1) + 0

        # Collect the significant digits and where the point lands.
        point = index(mant, ".")
        if (point == 0) {
            intpart = mant
            frac = ""
        } else {
            intpart = substr(mant, 1, point - 1)
            frac = substr(mant, point + 1)
        }
        digits = intpart frac
        point = length(intpart) + expo

        if (point <= 0) {
            out = "0."
            for (i = 0; i < -point; i++) {
                out = out "0"
            }
            out = out digits
        } else if (point >= length(digits)) {
            out = digits
            for (i = length(digits); i < point; i++) {
                out = out "0"
            }
        } else {
            out = substr(digits, 1, point) "." substr(digits, point + 1)
        }

        out = sign out
        return (length(out) <= plain_max_chars) ? out : (sign s "e" expo)
    }

    function f32list(off, count,   i, out) {
        out = ""
        for (i = 0; i < count; i++) {
            if (i > 0) {
                out = out ", "
            }
            out = out fmt(f32(off + i * 4))
        }
        return out
    }

    {
        for (i = 1; i <= NF; i++) {
            t = $i
            sub(/^0[xX]/, "", t)
            if (t ~ /^[0-9a-fA-F][0-9a-fA-F]$/) {
                b[n++] = hexval(t)
            }
        }
    }

    END {
        if (n < required) {
            printf "error: short read, got %d of %d bytes\n", n, required >> msgfile
            exit 1
        }

        # Offsets from EEprom_map_for_S316L v0x03, written in decimal.
        version = u8(0)
        module  = ascii(9, 13)
        factory = ascii(128, 5)

        lw = u16(213)
        lh = u16(215)
        lm = u8(217)
        lo = 218

        rw = u16(282)
        rh = u16(284)
        rm = u8(286)
        ro = 287

        print ";"
        print "; SC132GS stereo module factory calibration (exported/decoded from the AX637 module EEPROM)"
        printf "; module_id           : %s\n", module
        printf "; calibration_factory : %s\n", factory
        printf "; parameter_version   : 0x%02X\n", version
        print ";"
        print "; Notes:"
        printf ";   - EEPROM calibration image size: %dx%d (landscape calibration coordinate system)\n", lw, lh
        printf ";   - flex_vision VIN input: %dx%d (portrait)\n", lh, lw
        print ";   - AX_STEREO requires rotation = ROTATION_90"
        print ""
        print "; Generated by eeprom2calib.sh from the module EEPROM; manual edits are overwritten."
        print ""

        printf "[field.left_camera.image_width]\nvalue = %d\n\n", lw
        printf "[field.left_camera.image_height]\nvalue = %d\n\n", lh
        printf "[field.left_camera.parameter_model]\nvalue = %d\n\n", lm
        printf "[field.left_camera.intrinsic_params]\nvalue = %s\n\n", f32list(lo, 12)

        printf "[field.right_camera.image_width]\nvalue = %d\n\n", rw
        printf "[field.right_camera.image_height]\nvalue = %d\n\n", rh
        printf "[field.right_camera.parameter_model]\nvalue = %d\n\n", rm
        printf "[field.right_camera.intrinsic_params]\nvalue = %s\n\n", f32list(ro, 12)

        printf "[field.stereo.reprojection_error]\nvalue = %s\n\n", f32list(335, 3)
        printf "[field.stereo.extrinsic_params]\nvalue = %s\n", f32list(355, 6)

        baseline = f32(355 + 12)
        printf "module_id=%s factory=%s version=0x%02X image=%dx%d/%dx%d baseline=%.3fmm\n",
            module, factory, version, lw, lh, rw, rh,
            (baseline < 0 ? -baseline : baseline) >> msgfile
    }
    ' "$1"
}

# ------------------------------------------------------------------------ main

bus=
addr=$DEFAULT_ADDR
output=
dry_run=0
from_hex=

while [ $# -gt 0 ]; do
    case $1 in
        -d|--device)
            [ $# -ge 2 ] || die "$1 needs an argument"
            bus=$2
            shift 2
            ;;
        -a|--addr)
            [ $# -ge 2 ] || die "$1 needs an argument"
            addr=$2
            shift 2
            ;;
        -o|--output)
            [ $# -ge 2 ] || die "$1 needs an argument"
            output=$2
            shift 2
            ;;
        -n|--dry-run)
            dry_run=1
            shift
            ;;
        -f|--from-hex)
            [ $# -ge 2 ] || die "$1 needs an argument"
            from_hex=$2
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            die "unknown argument: $1 (try -h)"
            ;;
    esac
done

if [ -z "$output" ]; then
    script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd) || die "cannot locate script directory"
    output=$script_dir/calibration.ini
fi

# The ini may not exist yet on a fresh board: create its directory up front so
# the temporary files below have somewhere to live.
output_dir=$(dirname -- "$output")
[ -d "$output_dir" ] || mkdir -p -- "$output_dir" || die "cannot create directory $output_dir"
[ -d "$output_dir" ] || die "output directory does not exist: $output_dir"
[ -w "$output_dir" ] || die "output directory is not writable: $output_dir"

# Accept either a bus number or a /dev/i2c-N path; empty means autodetect.
case $bus in
    /dev/i2c-*) bus=${bus#/dev/i2c-} ;;
esac
case $bus in
    ''|*[!0-9]*) [ -z "$bus" ] || die "cannot derive an I2C bus number from: $bus" ;;
esac

case $addr in
    0[xX]*) addr_hex=${addr#0[xX]} ;;
    *) addr_hex=$addr ;;
esac
case $addr_hex in
    ''|*[!0-9a-fA-F]*) die "invalid slave address: $addr" ;;
esac
[ ${#addr_hex} -le 2 ] || die "slave address must be 7-bit, got: $addr"

# 0x80..0xFF are reserved 8-bit addresses and cannot be used as slaves.
# Parse the hex digits explicitly: POSIX awk does not convert "0xFF" (mawk and
# busybox awk both yield 0), so a plain ("0x" h) + 0 would always pass.
addr_value=$(awk -v h="$addr_hex" 'BEGIN {
    v = 0
    h = tolower(h)
    for (i = 1; i <= length(h); i++) {
        v = v * 16 + index("0123456789abcdef", substr(h, i, 1)) - 1
    }
    printf "%d\n", v
}') || die "cannot evaluate slave address: $addr"
[ "$addr_value" -le 127 ] || die "slave address must be 7-bit (<= 0x7F), got: $addr"
addr=$(printf '0x%02X' "$addr_value")

raw_file=$output.tmp.$$.hex
log_file=$output.tmp.$$.log
cleanup() {
    rm -f "$raw_file" "$log_file"
}
trap cleanup EXIT INT TERM

if [ -n "$from_hex" ]; then
    [ -r "$from_hex" ] || die "cannot read $from_hex"
    printf '%s: reading %s\n' "$PROG" "$from_hex" >&2
    cat "$from_hex" > "$raw_file" || die "cannot stage EEPROM hex into $raw_file"
else
    if [ -z "$bus" ]; then
        for candidate in $PROBE_BUSES; do
            if probe_bus "$candidate" "$addr"; then
                bus=$candidate
                printf '%s: EEPROM found on i2c-%s\n' "$PROG" "$bus" >&2
                break
            fi
        done
        [ -n "$bus" ] || die "EEPROM $addr not found on any probed bus (i2c-$PROBE_BUSES); use -d to select one"
    fi
    printf '%s: reading %d bytes from i2c-%s@%s\n' "$PROG" "$REQUIRED_BYTES" "$bus" "$addr" >&2
    read_eeprom "$bus" "$addr" "$REQUIRED_BYTES" > "$raw_file" || die "EEPROM read failed"
fi

[ -s "$raw_file" ] || die "EEPROM returned no data"

# Messages are collected in a file and replayed on stderr: busybox awk cannot be
# relied on to have a writable /dev/stderr.
if [ "$dry_run" -eq 1 ]; then
    build_ini "$raw_file" "$log_file" || { cat "$log_file" >&2 2>/dev/null; die "parse failed"; }
    cat "$log_file" >&2 2>/dev/null || true
else
    ini_file=$output.tmp.$$
    if ! build_ini "$raw_file" "$log_file" > "$ini_file"; then
        cat "$log_file" >&2 2>/dev/null
        rm -f "$ini_file"
        die "parse failed"
    fi
    cat "$log_file" >&2 2>/dev/null || true
    mv -f "$ini_file" "$output" || { rm -f "$ini_file"; die "cannot write $output"; }
    printf '%s: wrote %s\n' "$PROG" "$output" >&2
fi

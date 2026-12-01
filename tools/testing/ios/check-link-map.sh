#!/bin/sh
# Inspect Apple's linker input list even when the Release executable is stripped.
set -eu
if [ "$#" -ne 1 ]; then
    echo "Usage: $0 XCODE_LINK_MAP" >&2
    exit 2
fi

LC_ALL=C awk '
    /^# Object files:/ { objects = 1; next }
    /^#/ { objects = 0 }
    !objects { next }
    /[\/ (]sh4_interpreter\.o[)]?$/ { sh4 = 1 }
    /[\/ (]arm7\.o[)]?$/            { arm = 1 }
    /[\/ (]dsp_interp\.o[)]?$/      { dsp = 1 }
    /[\/ (](rec_(arm|arm64|x64|x86)|arm7_rec[^\/ ()]*|dsp_(arm32|arm64|x86|x64)|assembler(-[[:alnum:]]+)*-(vixl|aarch32|aarch64))\.o[)]?$/ || /AltKit\.framework\// {
        print "Unexpected JIT object:", $0
        unexpected = 1
    }
    END {
        printf "Interpreter object files: SH4=%d ARM7=%d DSP=%d\n", sh4, arm, dsp
        exit (!sh4 || !arm || !dsp || unexpected)
    }
' "$1"

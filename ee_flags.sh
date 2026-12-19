EEFLAGS="$VFLAGS -fomit-frame-pointer -fno-exceptions -fno-unwind-tables -fno-asynchronous-unwind-tables -fcall-used-r4 -fcall-used-r5 -fcall-used-r6"
for k in 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31; do EEFLAGS="$EEFLAGS -fcall-used-s$k"; done

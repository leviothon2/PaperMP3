#!/usr/bin/env bash
# 3.1.0: MP3 length/seek test (test_mp3seek.c). Needs ffmpeg with libmp3lame.
# Builds audio/decoder.c natively (AAC/Opus are linked but never called).
# LONG=1 adds a 3-hour 128 kbps file like the one that hung 3.0.0.
set -euo pipefail
cd "$(dirname "$0")"
R=../..
T=mp3_fixtures
mkdir -p ff_host $T
cp $R/third_party/fatfs/ff.c $R/third_party/fatfs/ff.h $R/third_party/fatfs/ffunicode.c $R/third_party/fatfs/diskio.h ff_host/
sed -e 's/^#define FF_USE_MKFS[[:space:]].*/#define FF_USE_MKFS\t\t1/' \
    -e 's/^#define FF_FS_NORTC[[:space:]].*/#define FF_FS_NORTC\t\t1/' $R/third_party/fatfs/ffconf.h > ff_host/ffconf.h
mk() { [ -s "$T/$1" ] || ffmpeg -hide_banner -loglevel error -y "${@:2}" "$T/$1"; }
mk A_cbr_info.mp3   -f lavfi -i "anoisesrc=d=2400:c=pink:r=22050:a=0.3:seed=7,volume='0.5+0.5*sin(t/3)':eval=frame" -ac 1 -c:a libmp3lame -b:a 64k
mk B_cbr_noxing.mp3 -i $T/A_cbr_info.mp3 -c copy -write_xing 0
mk C_vbr_toc.mp3    -f lavfi -i "anoisesrc=d=900:c=pink:r=44100:a=0.3:seed=3,volume='0.3+0.7*abs(sin(t/5))':eval=frame" -ac 2 -c:a libmp3lame -q:a 5
mk D_vbr_noxing.mp3 -i $T/C_vbr_toc.mp3 -c copy -write_xing 0
if [ ! -s $T/E_id3big.mp3 ]; then
    ffmpeg -hide_banner -loglevel error -y -f lavfi -i "anoisesrc=d=300:c=pink:r=44100:a=0.3:seed=5" -ac 2 -c:a libmp3lame -b:a 128k $T/E_tmp.mp3
    python3 - "$T" <<'PY'
import os, struct, sys
t = sys.argv[1]
pic = b'\xff\xd8\xff\xe0' + os.urandom(1200000) + b'\xff\xd9'
def frame(fid, data): return fid.encode() + struct.pack('>I', len(data)) + b'\0\0' + data
body = frame('TIT2', b'\0Episode test') + frame('APIC', b'\0image/jpeg\0\x03\0' + pic) + b'\0' * 1024
n = len(body); ss = bytes([(n >> 21) & 0x7f, (n >> 14) & 0x7f, (n >> 7) & 0x7f, n & 0x7f])
a = open(f'{t}/E_tmp.mp3', 'rb').read()
if a[:3] == b'ID3':
    a = a[10 + (a[6] << 21 | a[7] << 14 | a[8] << 7 | a[9]):]
open(f'{t}/E_id3big.mp3', 'wb').write(b'ID3\x03\x00\x00' + ss + body + a + b'TAG' + b'x' * 125)
os.remove(f'{t}/E_tmp.mp3')
PY
fi
FILES="$T/A_cbr_info.mp3 1 $T/B_cbr_noxing.mp3 1 $T/C_vbr_toc.mp3 0 $T/D_vbr_noxing.mp3 2 $T/E_id3big.mp3 1"
if [ "${LONG:-0}" = 1 ]; then
    mk F_3h_128k.mp3 -f lavfi -i "anoisesrc=d=10800:c=pink:r=44100:a=0.3:seed=9,volume='0.4+0.6*abs(sin(t/7))':eval=frame" -ac 2 -c:a libmp3lame -b:a 128k
    FILES="$FILES $T/F_3h_128k.mp3 1"
fi
gcc -std=gnu11 -O2 -g -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -no-pie \
    -Iff_host -I$R/Core/Inc -I$R/audio -I$R/third_party/dr_libs -I$R/third_party/helix-aac \
    -I$R/third_party/opus/include \
    test_mp3seek.c $R/audio/decoder.c ff_host/ff.c ff_host/ffunicode.c \
    -Wl,--unresolved-symbols=ignore-all -lm -o host_test_mp3seek
./host_test_mp3seek $FILES

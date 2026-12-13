#!/usr/bin/env bash
# Host tests (native gcc, no board):
#   1. the player's panel front-end (drivers/eink.c) + InkBoy driver fork against a fake SSD1681
#      (host_port.c) that records the command stream and models the RAM planes, gate direction and
#      each pixel's last drive - see test_eink.c for what is checked;
#   2. the podcast time-stretcher (audio/timestretch.c): speed ratio and no discontinuities.
#   3. playlist removal, the /Podcasts list and listening positions with the real FatFs on a RAM
#      disk (test_storage.c).
# V=1 prints the driver's log lines.
set -euo pipefail
cd "$(dirname "$0")"
R=../..
gcc -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter \
    -Istub -I$R/Core/esp_compat -I$R/Core/Inc -I$R/drivers -I$R/drivers/ssd1681_fast -I$R/drivers/inkboy -I$R/assets \
    test_eink.c host_port.c $R/drivers/eink.c $R/drivers/gfx.c $R/assets/font_ui18b.c \
    $R/drivers/ssd1681_fast/ssd1681_fast.c $R/drivers/inkboy/fast_display.c $R/drivers/inkboy/drive_counters.c \
    $R/drivers/inkboy/gray_plan.c $R/drivers/inkboy/gray_plan_parallel.c \
    -o host_test_eink
./host_test_eink
gcc -std=gnu11 -O2 -Wall -Wextra -I$R/audio test_timestretch.c $R/audio/timestretch.c -lm -o host_test_ts
./host_test_ts
# 3. card-side code with the real FatFs on a RAM disk: playlist removal, /Podcasts list, positions.
#    FatFs is copied next to a host ffconf.h (the firmware's, plus f_mkfs and no RTC).
mkdir -p ff_host
cp $R/third_party/fatfs/ff.c $R/third_party/fatfs/ff.h $R/third_party/fatfs/ffunicode.c $R/third_party/fatfs/diskio.h ff_host/
sed -e 's/^#define FF_USE_MKFS[[:space:]].*/#define FF_USE_MKFS\t\t1/' \
    -e 's/^#define FF_FS_NORTC[[:space:]].*/#define FF_FS_NORTC\t\t1/' $R/third_party/fatfs/ffconf.h > ff_host/ffconf.h
gcc -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter \
    -Istub -Iff_host -I$R/Core/Inc -I$R/app -I$R/audio \
    test_storage.c $R/app/playlist.c $R/app/podcast.c ff_host/ff.c ff_host/ffunicode.c \
    -o host_test_storage
./host_test_storage
# 3a. 2.9.1 cover decoders (PNG, JPEG baseline + progressive) against Pillow, with ASan/UBSan,
#     plus truncated and corrupted files.
python3 gen_imgdec_fixtures.py imgdec_fixtures.h 2>/dev/null
gcc -std=gnu11 -O1 -g -Wall -Wextra -fsanitize=address,undefined -I. -I$R/app \
    test_imgdec.c $R/app/imgdec.c -lm -o host_test_imgdec
./host_test_imgdec | tail -1
# 3b. 2.9.0 art cache: library build + art pass (library.c, tags.c, artcache.c, picojpeg) on the
#     RAM disk, with JPEG fixtures made by Pillow.
python3 gen_art_fixtures.py art_fixtures.h
# 3.0.0: a small font pack (a few characters) for the glyph-file test
python3 - <<'PY'
import struct
# U+5B87 U+591A U+7530 in all 8 sizes: 12 px wide boxes (enough to test the plumbing)
heights=[14,17,19,21,22,23,25,28]; cps=[0x591A,0x5B87,0x7530]
idx=b''; data=b''
for cp in cps:
    rec=bytearray(16); subs=[]
    for h in heights:
        subs.append(len(rec)); rec+=bytes([12,13])+bytes([0xFF,0xF0])*h
    rec[0:16]=struct.pack('<8H',*subs); idx+=struct.pack('<II',cp,len(data)); data+=bytes(rec)
hdr=struct.pack('<4sHBBIII8BI',b'EGP1',1,8,0,len(cps),32,32+8*len(cps),*heights,0x1234)
open('fontpack_test.bin','wb').write(hdr+idx+data)
PY
# gfx_utf8_next without the panel driver
python3 - <<'PY'
src=open('../../drivers/gfx.c').read()
i=src.index('uint32_t gfx_utf8_next'); j=src.index('typedef struct { int w, adv, stride;')
open('utf8_host.c','w').write('#include <stdint.h>\n'+src[i:j])
PY
gcc -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter \
    -Istub -Iff_host -I. -I$R/Core/Inc -I$R/app -I$R/audio \
    test_library_art.c $R/app/library.c $R/app/artcache.c $R/app/imgdec.c $R/audio/tags.c \
    $R/app/playlist.c $R/app/podcast.c $R/app/textx.c $R/app/organise.c utf8_host.c \
    $R/assets/font_ui*.c ff_host/ff.c ff_host/ffunicode.c -lm -o host_test_library_art
./host_test_library_art
# 4. headphone detect (2.7.1): drivers/cs43131.c against a model of the codec's detect block and
#    the INT line - plug/unplug both ways from either boot state, a missed EXTI edge, unplug and
#    plug during system sleep; each also with HP_STATUS polarity swapped.
gcc -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -include stdlib.h \
    -Istub_codec -I$R/drivers test_hpdetect.c $R/drivers/cs43131.c -o host_test_hpdetect
./host_test_hpdetect
# 5. power lab (2.8.0): feature mask, quarantine after a crash in each feature's step, the flight
#    recorder across a reset, the crash-log text and the /powerlab.csv + .log writers.
gcc -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -DFW_VERSION='"test"' \
    -Istub_pl -I$R/app -I$R/Core/Inc -I$R/drivers -I$R/audio test_powerlab.c $R/app/powerlab.c \
    -o host_test_powerlab
./host_test_powerlab

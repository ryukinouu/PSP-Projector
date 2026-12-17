#!/bin/sh
# Runs inside the psp-projector-pc container. /src = project (read-only).
#
# The sanitizer runtime of this compiler can spin forever at startup when the
# kernel randomises addresses aggressively, so the tests run with address
# randomisation off (needs: docker run --security-opt seccomp=unconfined) and
# under a time limit.
set -e
rm -rf /tmp/t
mkdir -p /tmp/t
cp -r /src/plugin /src/protocol /src/tests /src/pc /tmp/t/
cd /tmp/t/tests
SAN="-fsanitize=address,undefined -fno-sanitize-recover=all"
RUN="timeout 600 setarch $(uname -m) -R"

gcc -std=c11 -O1 -g -Wall -Wextra -Werror $SAN \
    -I../plugin -o test_plugin test_plugin.c ../plugin/ring.c ../plugin/audiopack.c ../plugin/convert.c
$RUN ./test_plugin

g++ -std=c++17 -O1 -g -Wall -Wextra -Werror $SAN -I../protocol -I../pc/src \
    -o test_pc test_pc.cpp ../pc/src/core/parser.cpp ../pc/src/core/pixels.cpp ../pc/src/core/mixer.cpp ../pc/src/core/util.cpp ../pc/src/core/smooth.cpp ../pc/src/core/presence.cpp -lpthread
$RUN ./test_pc

# The Pro version's tests, where its folder is in the tree.
if [ -d /src/pro/tests ]; then
    cp -r /src/pro /tmp/t/
    g++ -std=c++17 -O1 -g -Wall -Wextra -Werror $SAN -I../protocol -I../pc/src -I../pro/pc/src \
        -o test_pro ../pro/tests/test_pro.cpp ../pro/pc/src/core/ed25519.cpp ../pro/pc/src/core/entitlement.cpp \
        ../pro/pc/src/core/pacing.cpp ../pc/src/core/util.cpp -lpthread
    $RUN ./test_pro
fi

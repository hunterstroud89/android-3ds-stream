/* Host-side compile check for shared/c/protocol.h */
#include "../shared/c/protocol.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    uint8_t buf[64];
    size_t n = a3ds_pack_header(buf, A3DS_PKT_VIDEO, 0, 5);
    assert(n == A3DS_HEADER_SIZE);
    a3ds_header_t h;
    assert(a3ds_unpack_header(buf, &h));
    assert(h.type == A3DS_PKT_VIDEO);
    assert(h.length == 5);

    assert(a3ds_semver_cmp("0.1.0", "v0.1.0") == 0);
    assert(a3ds_semver_cmp("0.1.0", "0.1.1") < 0);
    assert(a3ds_semver_cmp("0.2.0", "0.1.9") > 0);

    uint8_t frame[32];
    const char *pay = "hello";
    n = a3ds_pack_frame(frame, sizeof(frame), A3DS_PKT_HELLO, 0, pay, 5);
    assert(n == A3DS_HEADER_SIZE + 5);
    assert(memcmp(frame + A3DS_HEADER_SIZE, pay, 5) == 0);

    puts("protocol_c ok");
    return 0;
}

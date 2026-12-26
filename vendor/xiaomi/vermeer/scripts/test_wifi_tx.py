# SPDX-License-Identifier: GPL-2.0-only
"""Check Kiwi HTT metadata alignment, payload and failure handling."""
import unittest

from test_kiwi import WLAN, run_c


class WifiTxTest(unittest.TestCase):
    def test_align_preserves_skb(self):
        src = (WLAN / 'qca-wifi-host-cmn/dp/wifi3.0/dp_tx.c').read_text()
        start = src.index('static uint8_t dp_tx_prepare_htt_metadata(')
        htt = (WLAN / 'fw-api/fw/htt.h').read_text()
        i = htt.index('struct htt_h2t_rx_buffer_addr_info {')
        desc = htt[i:htt.index('} POSTPACK;', i) + len('} POSTPACK;')]
        run_c(r"""
#include <assert.h>
#include <stdint.h>
#include <string.h>
#define PREPACK
#define POSTPACK __attribute__((packed))
#define A_UINT32 uint32_t
""" + desc + r"""
struct dp_vdev { int mesh_vdev, opmode; };
struct dp_tx_msdu_info_s { uint32_t meta_data[16]; int is_tx_sniffer, exception_fw; };
typedef struct packet { uint8_t bytes[128]; int offset; } *qdf_nbuf_t;
enum { wlan_op_mode_ocb = 1 };
#define HTT_TX_MSDU_EXT2_DESC_FLAG_VALID_KEY_FLAGS_GET(v) ((v) & (1 << 9))
#define qdf_unlikely(v) (v)
#define qdf_nbuf_headroom(b) ((b)->offset)
#define qdf_mem_copy memcpy
#define qdf_print(...)
#define dp_tx_err(...)
static int reallocs, pushes, fail;
static qdf_nbuf_t qdf_nbuf_realloc_headroom_no_free(qdf_nbuf_t b, int n)
{
    reallocs++;
    if (fail == 1) return NULL;
    memmove(b->bytes + n, b->bytes + b->offset, 16);
    b->offset = n;
    return b;
}
static uint8_t *qdf_nbuf_push_head(qdf_nbuf_t b, int n)
{
    pushes++;
    assert(b->offset >= n);
    if (fail == 2) return NULL;
    b->offset -= n;
    return b->bytes + b->offset;
}
""" + src[start:src.index('\n}', start)+2] + r"""
int main(void)
{
    struct dp_vdev v = {};
    struct dp_tx_msdu_info_s m = { .exception_fw = 1 };
    const int size = sizeof(struct htt_tx_msdu_desc_ext2_t);
    const int aligned = (size + 7) & ~7;
    const char payload[16] = "kiwi tx payload";
    assert(size <= sizeof(m.meta_data) && aligned <= 64);
    memset(m.meta_data, 0x41, sizeof(m.meta_data));
    for (fail = 0; fail < 3; ++fail) {
        for (int room = 0; room <= 64; room += 8) {
            struct packet b = { .offset = room };
            memcpy(b.bytes + room, payload, sizeof(payload));
            reallocs = pushes = 0;
            int len = dp_tx_prepare_htt_metadata(&v, &b, &m);
            assert(reallocs == (room < aligned));
            assert(pushes == !(reallocs && fail == 1));
            if (fail == 2 || (reallocs && fail == 1)) {
                assert(!len);
            } else {
                assert(len == aligned && !(b.offset % 8));
                assert(!memcmp(b.bytes + b.offset, m.meta_data, size));
            }
            assert(!memcmp(b.bytes + b.offset + len, payload, sizeof(payload)));
        }
    }
}
""")

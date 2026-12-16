#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../src/radio_pas.h"

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void test_cmddb_arc(void)
{
    uint8_t db[512];
    memset(db, 0, sizeof(db));
    put_le32(db + 4u, RADIO_CMD_DB_MAGIC);

    /* Section 0: slv=3 (ARC), ho=0, doff=96, cnt=3 */
    put_le16(db + 8u, 3u);
    put_le16(db + 10u, 0u);
    put_le16(db + 12u, 96u);
    put_le16(db + 14u, 3u);

    /* Entry 0: xo.lvl -> addr=0x30010, aux off=0, len=6 -> {0x0, 0x80, 0x100} */
    memcpy(db + 144u, "xo.lvl", 6u);
    put_le32(db + 144u + 16u, 0x30010u);
    put_le16(db + 144u + 20u, 6u);
    put_le16(db + 144u + 22u, 0u);

    /* Entry 1: cx.lvl -> addr=0x30020, aux off=16, len=10 -> {0x0, 0x40, 0x80, 0x100, 0x180} */
    memcpy(db + 144u + 24u, "cx.lvl", 6u);
    put_le32(db + 144u + 24u + 16u, 0x30020u);
    put_le16(db + 144u + 24u + 20u, 10u);
    put_le16(db + 144u + 24u + 22u, 16u);

    /* Entry 2: mss.lvl -> addr=0x30030, aux off=32, len=8 -> {0x0, 0x80, 0x180, 0x0} */
    memcpy(db + 144u + 48u, "mss.lvl", 7u);
    put_le32(db + 144u + 48u + 16u, 0x30030u);
    put_le16(db + 144u + 48u + 20u, 8u);
    put_le16(db + 144u + 48u + 22u, 32u);

    /* Aux data starts at 144 + 96 = 240 */
    put_le16(db + 240u + 0u, 0x0000u);
    put_le16(db + 240u + 2u, 0x0080u);
    put_le16(db + 240u + 4u, 0x0100u);

    put_le16(db + 240u + 16u, 0x0000u);
    put_le16(db + 240u + 18u, 0x0040u);
    put_le16(db + 240u + 20u, 0x0080u);
    put_le16(db + 240u + 22u, 0x0100u);
    put_le16(db + 240u + 24u, 0x0180u);

    put_le16(db + 240u + 32u, 0x0000u);
    put_le16(db + 240u + 34u, 0x0080u);
    put_le16(db + 240u + 36u, 0x0180u);
    put_le16(db + 240u + 38u, 0x0000u);

    radio_cmddb_arc arc;
    assert(radio_cmddb_lookup_arc(db, sizeof(db), "xo.lvl", &arc));
    assert(arc.addr == 0x30010u && arc.num_vlvls == 3u);
    assert(radio_cmddb_find_arc_idx(&arc, 0x80u) == 1u);

    assert(radio_cmddb_lookup_arc(db, sizeof(db), "cx.lvl", &arc));
    assert(arc.addr == 0x30020u && arc.num_vlvls == 5u);
    assert(radio_cmddb_find_arc_idx(&arc, 0x180u) == 4u);

    assert(radio_cmddb_lookup_arc(db, sizeof(db), "mss.lvl", &arc));
    assert(arc.addr == 0x30030u && arc.num_vlvls == 3u); /* stops on trailing 0 */
    assert(radio_cmddb_find_arc_idx(&arc, 0x180u) == 2u);
    assert(radio_cmddb_find_arc_idx(&arc, 0x200u) == 2u); /* clamps to highest nonzero */

    assert(!radio_cmddb_lookup_arc(db, sizeof(db), "nope.lvl", &arc));
    assert(!radio_cmddb_lookup_arc(db, sizeof(db), "toolongname", &arc));
    db[4] ^= 1u;
    assert(!radio_cmddb_lookup_arc(db, sizeof(db), "xo.lvl", &arc));
}

static void test_pas_and_dsm_encoders(void)
{
    radio_scm_regs r;
    assert(radio_pas_build_init_image(RADIO_SCM_PAS_MODEM_DTB, 0xa0001000ULL, &r));
    assert(r.x[0] == 0x42000201ULL && r.x[1] == 0x82ULL && r.x[2] == 0x26ULL && r.x[3] == 0xa0001000ULL);
    assert(!radio_pas_build_init_image(RADIO_SCM_PAS_MODEM, 0xa0001001ULL, &r));

    assert(radio_pas_build_mem_setup(RADIO_SCM_PAS_MODEM, RADIO_MPSS_FW_BASE, RADIO_MPSS_FW_BYTES, &r));
    assert(r.x[0] == 0x42000202ULL && r.x[1] == 0x03ULL && r.x[2] == 4ULL);
    assert(r.x[3] == 0x8a800000ULL && r.x[4] == 0x10800000ULL);
    assert(!radio_pas_build_mem_setup(RADIO_SCM_PAS_MODEM, RADIO_MPSS_FW_BASE, 0ULL, &r));

    assert(radio_pas_build_auth_reset(RADIO_SCM_PAS_MODEM, &r));
    assert(r.x[0] == 0x42000205ULL && r.x[1] == 0x01ULL && r.x[2] == 4ULL);

    assert(radio_pas_build_shutdown(RADIO_SCM_PAS_MODEM, &r));
    assert(r.x[0] == 0x42000206ULL && r.x[1] == 0x01ULL && r.x[2] == 4ULL);

    radio_scm_memprot_region reg;
    uint32_t src[1];
    radio_scm_dest_vm_perm dst[1];
    assert(radio_pas_plan_mpss_dsm(&reg, src, dst));
    assert(reg.addr == 0xd4d00000ULL && reg.size == 0x3300000ULL);
    assert(src[0] == 3u && dst[0].vm == 15u && dst[0].perm == 6u);
}

static void test_lifecycle(void)
{
    radio_mpss_lifecycle lc;
    radio_mpss_init(&lc);
    assert(radio_mpss_teardown_plan(&lc) == 0u);

    /* Reject out-of-order jumps (e.g. starting FW before RMTFS + DSM + Power + DTB). */
    assert(!radio_mpss_advance(&lc, RADIO_MPSS_DSM_READY));
    assert(!radio_mpss_advance(&lc, RADIO_MPSS_FW_AUTHED));

    assert(radio_mpss_advance(&lc, RADIO_MPSS_RMTFS_SHARED));
    assert(radio_mpss_teardown_plan(&lc) == RADIO_TD_RECLAIM_RMTFS);

    assert(radio_mpss_advance(&lc, RADIO_MPSS_DSM_READY));
    assert(radio_mpss_advance(&lc, RADIO_MPSS_POWER_VOTED));
    assert(radio_mpss_teardown_plan(&lc) ==
           (RADIO_TD_QMP_OFF | RADIO_TD_RELEASE_PROXIES | RADIO_TD_RECLAIM_RMTFS));

    assert(radio_mpss_advance(&lc, RADIO_MPSS_DTB_AUTHED));
    assert(radio_mpss_advance(&lc, RADIO_MPSS_FW_AUTHED));
    assert(radio_mpss_teardown_plan(&lc) ==
           (RADIO_TD_SHUTDOWN_FW | RADIO_TD_SHUTDOWN_DTB | RADIO_TD_QMP_OFF |
            RADIO_TD_RELEASE_PROXIES | RADIO_TD_RECLAIM_RMTFS));

    /* Handover releases proxy votes; shutdown still shuts down FW/DTB, QMP off, and reclaims RMTFS. */
    assert(radio_mpss_advance(&lc, RADIO_MPSS_RUNNING));
    assert(radio_mpss_teardown_plan(&lc) ==
           (RADIO_TD_SHUTDOWN_FW | RADIO_TD_SHUTDOWN_DTB | RADIO_TD_QMP_OFF | RADIO_TD_RECLAIM_RMTFS));
}

int main(void)
{
    test_cmddb_arc();
    test_pas_and_dsm_encoders();
    test_lifecycle();
    puts("MPSS PAS / CMD_DB / DSM / lifecycle tests passed");
    return 0;
}

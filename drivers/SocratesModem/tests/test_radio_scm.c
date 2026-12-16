#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../src/radio_scm.h"

typedef struct {
    uint32_t interrupts_left;
    uint32_t busy_left;
    uint64_t expected_session;
    uint32_t seen_calls;
    uint32_t avail_bits;
    uint32_t pas_bits;
    int fail_modem_pas;
    int saw_non_readonly;
} mock_scm_ctx;

static void mock_scm_transport(void *opaque, radio_scm_regs *r)
{
    mock_scm_ctx *m = (mock_scm_ctx *)opaque;
    ++m->seen_calls;
    if (r->x[0] == RADIO_SCM_INTERRUPTED) {
        assert(r->x[6] == m->expected_session);
        if (m->interrupts_left > 0u) {
            --m->interrupts_left;
            r->x[0] = RADIO_SCM_INTERRUPTED;
            return;
        }
        r->x[0] = 0ULL;
        r->x[1] = 1ULL;
        return;
    }
    if (m->busy_left > 0u) {
        --m->busy_left;
        r->x[0] = RADIO_SCM_V2_EBUSY;
        return;
    }
    if (m->interrupts_left > 0u) {
        --m->interrupts_left;
        r->x[0] = RADIO_SCM_INTERRUPTED;
        r->x[6] = m->expected_session;
        return;
    }
    if (r->x[0] == 0x42000601ULL) {
        assert(r->x[1] == 1ULL);
        uint32_t arg = (uint32_t)r->x[2];
        r->x[0] = 0ULL;
        r->x[1] = 0ULL;
        switch (arg) {
        case 0x02000c16u: r->x[1] = (m->avail_bits & RADIO_SCM_AVAIL_MP_ASSIGN) ? 1ULL : 0ULL; break;
        case 0x02000c1cu: r->x[1] = (m->avail_bits & RADIO_SCM_AVAIL_SHM_ENABLE) ? 1ULL : 0ULL; break;
        case 0x02000c1du: r->x[1] = (m->avail_bits & RADIO_SCM_AVAIL_SHM_DELETE) ? 1ULL : 0ULL; break;
        case 0x02000c1eu: r->x[1] = (m->avail_bits & RADIO_SCM_AVAIL_SHM_CREATE) ? 1ULL : 0ULL; break;
        case 0x02000201u: r->x[1] = (m->avail_bits & RADIO_SCM_AVAIL_PAS_INIT) ? 1ULL : 0ULL; break;
        case 0x02000202u: r->x[1] = (m->avail_bits & RADIO_SCM_AVAIL_PAS_MEM_SETUP) ? 1ULL : 0ULL; break;
        case 0x02000205u: r->x[1] = (m->avail_bits & RADIO_SCM_AVAIL_PAS_AUTH_RESET) ? 1ULL : 0ULL; break;
        case 0x02000206u: r->x[1] = (m->avail_bits & RADIO_SCM_AVAIL_PAS_SHUTDOWN) ? 1ULL : 0ULL; break;
        case 0x02000207u: r->x[1] = (m->avail_bits & RADIO_SCM_AVAIL_PAS_SUPPORTED) ? 1ULL : 0ULL; break;
        default: r->x[0] = (uint64_t)(int64_t)-1; break;
        }
        return;
    }
    if (r->x[0] == 0x42000207ULL) {
        assert(r->x[1] == 1ULL);
        if (m->fail_modem_pas && r->x[2] == RADIO_SCM_PAS_MODEM) {
            r->x[0] = (uint64_t)(int64_t)-2;
            r->x[1] = 0ULL;
            return;
        }
        r->x[0] = 0ULL;
        switch ((uint32_t)r->x[2]) {
        case RADIO_SCM_PAS_ADSP:      r->x[1] = (m->pas_bits & RADIO_SCM_PAS_BIT_ADSP) ? 1ULL : 0ULL; break;
        case RADIO_SCM_PAS_ADSP_DTB:  r->x[1] = (m->pas_bits & RADIO_SCM_PAS_BIT_ADSP_DTB) ? 1ULL : 0ULL; break;
        case RADIO_SCM_PAS_MODEM:     r->x[1] = (m->pas_bits & RADIO_SCM_PAS_BIT_MODEM) ? 1ULL : 0ULL; break;
        case RADIO_SCM_PAS_MODEM_DTB: r->x[1] = (m->pas_bits & RADIO_SCM_PAS_BIT_MODEM_DTB) ? 1ULL : 0ULL; break;
        default: r->x[1] = 0ULL; break;
        }
        return;
    }
    m->saw_non_readonly = 1;
    r->x[0] = (uint64_t)(int64_t)-1;
}

static void test_encoders(void)
{
    radio_scm_regs r;
    assert(radio_scm_build_is_call_avail(RADIO_SCM_SVC_MP, RADIO_SCM_CMD_MP_ASSIGN, &r));
    assert(r.x[0] == 0x42000601ULL);
    assert(r.x[1] == 1ULL);
    assert(r.x[2] == 0x02000c16ULL);
    assert(!radio_scm_build_is_call_avail(0x100u, 0x16u, &r));

    assert(radio_scm_build_pas_supported(RADIO_SCM_PAS_MODEM, &r));
    assert(r.x[0] == 0x42000207ULL && r.x[1] == 1ULL && r.x[2] == 4ULL);

    radio_scm_memprot_region reg;
    uint32_t share_src[1];
    radio_scm_dest_vm_perm share_dst[2];
    assert(radio_scm_plan_rmtfs_share(0xc0000000ULL, 0x280000ULL, &reg, share_src, share_dst));
    assert(reg.addr == 0xc0000000ULL && reg.size == 0x280000ULL);
    assert(share_src[0] == 3u);
    assert(share_dst[0].vm == 3u && share_dst[0].perm == 6u && share_dst[0].ctx == 0ULL && share_dst[0].ctx_size == 0u);
    assert(share_dst[1].vm == 15u && share_dst[1].perm == 6u && share_dst[1].ctx == 0ULL && share_dst[1].ctx_size == 0u);

    uint32_t reclaim_src[2];
    radio_scm_dest_vm_perm reclaim_dst[1];
    assert(radio_scm_plan_rmtfs_reclaim(0xc0000000ULL, 0x280000ULL, &reg, reclaim_src, reclaim_dst));
    assert(reclaim_src[0] == 3u && reclaim_src[1] == 15u);
    assert(reclaim_dst[0].vm == 3u && reclaim_dst[0].perm == 6u);

    /* Reject unaligned, zero, oversized, or >= 4 GiB spans. */
    assert(!radio_scm_plan_rmtfs_share(0xc0000001ULL, 0x1000ULL, &reg, share_src, share_dst));
    assert(!radio_scm_plan_rmtfs_share(0xc0000000ULL, 0ULL, &reg, share_src, share_dst));
    assert(!radio_scm_plan_rmtfs_share(0xc0000000ULL, 0x281000ULL, &reg, share_src, share_dst));
    assert(!radio_scm_plan_rmtfs_share(0xffff0000ULL, 0x20000ULL, &reg, share_src, share_dst));

    radio_scm_ext_args ext;
    assert(radio_scm_build_mp_assign(
        0x80001000ULL, sizeof(reg),
        0x80002000ULL, sizeof(share_src),
        0x80003000ULL, sizeof(share_dst),
        0x80004000ULL, &ext, &r));
    assert(r.x[0] == 0x42000c16ULL);
    assert(r.x[1] == 0x1117ULL);
    assert(r.x[2] == 0x80001000ULL && r.x[3] == 16ULL);
    assert(r.x[4] == 0x80002000ULL && r.x[5] == 0x80004000ULL);
    assert(r.x[6] == 0ULL && r.x[7] == 0ULL);
    assert(ext.args[0] == 4ULL && ext.args[1] == 0x80003000ULL && ext.args[2] == 48ULL && ext.args[3] == 0ULL);

    /* Reject misaligned addresses or >4096-byte destination table (hyp_assign_table limit). */
    assert(!radio_scm_build_mp_assign(0x80001004ULL, 16, 0x80002000ULL, 4, 0x80003000ULL, 48, 0x80004000ULL, &ext, &r));
    assert(!radio_scm_build_mp_assign(0x80001000ULL, 16, 0x80002000ULL, 4, 0x80003000ULL, 4104, 0x80004000ULL, &ext, &r));
    assert(!radio_scm_build_mp_assign(0x80001000ULL, 12, 0x80002000ULL, 4, 0x80003000ULL, 48, 0x80004000ULL, &ext, &r));
}

static void test_session_and_caps(void)
{
    /* Multi-resume QCOM_SCM_INTERRUPTED + EBUSY retry. */
    mock_scm_ctx m;
    memset(&m, 0, sizeof(m));
    m.busy_left = 2u;
    m.interrupts_left = 3u;
    m.expected_session = 0x55aa1234ULL;
    radio_scm_regs r;
    assert(radio_scm_build_is_call_avail(RADIO_SCM_SVC_MP, RADIO_SCM_CMD_MP_ASSIGN, &r));
    assert(radio_scm_exec(mock_scm_transport, &m, &r, 16u, 3u) == RADIO_SCM_OK);
    assert(r.x[0] == 0ULL && r.x[1] == 1ULL);
    assert(m.busy_left == 0u && m.interrupts_left == 0u && m.seen_calls == 6u);

    /* EBUSY exhaustion fails cleanly. */
    memset(&m, 0, sizeof(m));
    m.busy_left = 5u;
    assert(radio_scm_build_is_call_avail(RADIO_SCM_SVC_MP, RADIO_SCM_CMD_MP_ASSIGN, &r));
    assert(radio_scm_exec(mock_scm_transport, &m, &r, 16u, 2u) == RADIO_SCM_ERR_BUSY);

    /* Full read-only capability probe never emits non-readonly calls. */
    memset(&m, 0, sizeof(m));
    m.avail_bits = RADIO_SCM_AVAIL_MP_ASSIGN | RADIO_SCM_AVAIL_SHM_ENABLE |
                   RADIO_SCM_AVAIL_PAS_INIT | RADIO_SCM_AVAIL_PAS_MEM_SETUP |
                   RADIO_SCM_AVAIL_PAS_AUTH_RESET | RADIO_SCM_AVAIL_PAS_SHUTDOWN |
                   RADIO_SCM_AVAIL_PAS_SUPPORTED;
    m.pas_bits = RADIO_SCM_PAS_BIT_ADSP | RADIO_SCM_PAS_BIT_ADSP_DTB |
                 RADIO_SCM_PAS_BIT_MODEM | RADIO_SCM_PAS_BIT_MODEM_DTB;
    radio_scm_caps caps;
    assert(radio_scm_probe_caps(mock_scm_transport, &m, &caps));
    assert(caps.avail_mask == m.avail_bits);
    assert(caps.pas_mask == m.pas_bits);
    assert(caps.query_errors == 0u && !m.saw_non_readonly);

    /* Partial PAS failure increments query_errors without aborting other probes. */
    m.fail_modem_pas = 1;
    assert(radio_scm_probe_caps(mock_scm_transport, &m, &caps));
    assert(caps.query_errors == 1u);
    assert((caps.pas_mask & RADIO_SCM_PAS_BIT_ADSP) != 0u);
    assert((caps.pas_mask & RADIO_SCM_PAS_BIT_MODEM) == 0u);
    assert(!m.saw_non_readonly);

    /* If PAS_IS_SUPPORTED is unavailable, PAS queries are skipped cleanly. */
    memset(&m, 0, sizeof(m));
    m.avail_bits = RADIO_SCM_AVAIL_MP_ASSIGN;
    m.pas_bits = RADIO_SCM_PAS_BIT_MODEM;
    assert(radio_scm_probe_caps(mock_scm_transport, &m, &caps));
    assert(caps.avail_mask == RADIO_SCM_AVAIL_MP_ASSIGN);
    assert(caps.pas_mask == 0u && caps.query_errors == 0u);
}

static void test_ownership_state_machine(void)
{
    enum radio_scm_owner_state st = RADIO_OWN_HLOS;
    assert(radio_scm_can_free_window(st));

    /* Failed share with zero committed batches stays HLOS and freeable. */
    st = radio_scm_after_share(st, 0, 0);
    assert(st == RADIO_OWN_HLOS && radio_scm_can_free_window(st));

    /* Successful share forbids freeing until reclaimed. */
    st = radio_scm_after_share(st, 1, 0);
    assert(st == RADIO_OWN_SHARED_MSS && !radio_scm_can_free_window(st));

    /* Successful reclaim restores HLOS and allows freeing. */
    st = radio_scm_after_reclaim(st, 1);
    assert(st == RADIO_OWN_HLOS && radio_scm_can_free_window(st));

    /* Failed reclaim permanently strands pages so Windows never reuses MSS-accessible RAM. */
    st = radio_scm_after_share(st, 1, 0);
    st = radio_scm_after_reclaim(st, 0);
    assert(st == RADIO_OWN_STRANDED && !radio_scm_can_free_window(st));
    assert(radio_scm_after_reclaim(st, 1) == RADIO_OWN_STRANDED);

    /* Partial multi-batch share failure also strands pages (matches batched_hyp_assign non-rollback). */
    st = radio_scm_after_share(RADIO_OWN_HLOS, 0, 1);
    assert(st == RADIO_OWN_STRANDED && !radio_scm_can_free_window(st));
}

typedef struct {
    radio_scm_assign_scratch *buf;
    uint64_t buf_pa;
    uint64_t share_r0, share_r1;
    uint64_t reclaim_r0, reclaim_r1;
    uint32_t calls;
    uint32_t cleans;
    uint32_t canary_calls;
} mock_rt_ctx;

static void mock_rt_clean(void *opaque, const void *va, size_t bytes)
{
    mock_rt_ctx *m = (mock_rt_ctx *)opaque;
    assert(va == m->buf && bytes == sizeof(*m->buf));
    ++m->cleans;
}

static int mock_rt_canary(void *opaque)
{
    mock_rt_ctx *m = (mock_rt_ctx *)opaque;
    ++m->canary_calls;
    return 1;
}

static void mock_rt_transport(void *opaque, radio_scm_regs *r)
{
    mock_rt_ctx *m = (mock_rt_ctx *)opaque;
    assert(r->x[0] == 0x42000c16ULL && r->x[1] == 0x1117ULL);
    assert(r->x[2] == m->buf_pa && r->x[3] == 16ULL);
    assert(r->x[4] == m->buf_pa + 64ULL && r->x[5] == m->buf_pa + 192ULL);
    if (m->calls == 0u) {
        assert(m->buf->src_vms[0] == 3u && m->buf->ext.args[0] == 4ULL);
        assert(m->buf->ext.args[1] == m->buf_pa + 128ULL && m->buf->ext.args[2] == 48ULL);
        assert(m->buf->dst[0].vm == 3u && m->buf->dst[1].vm == 15u);
        r->x[0] = m->share_r0;
        r->x[1] = m->share_r1;
    } else {
        assert(m->buf->src_vms[0] == 3u && m->buf->src_vms[1] == 15u && m->buf->ext.args[0] == 8ULL);
        assert(m->buf->ext.args[1] == m->buf_pa + 128ULL && m->buf->ext.args[2] == 24ULL);
        assert(m->buf->dst[0].vm == 3u && m->buf->dst[0].perm == 6u);
        r->x[0] = m->reclaim_r0;
        r->x[1] = m->reclaim_r1;
    }
    ++m->calls;
}

static void test_roundtrip_helper(void)
{
    radio_scm_assign_scratch buf;
    radio_scm_roundtrip_result out;
    mock_rt_ctx m;

    /* 1. Full share + reclaim + canary success. */
    memset(&buf, 0, sizeof(buf));
    memset(&m, 0, sizeof(m));
    m.buf = &buf; m.buf_pa = 0x90000000ULL;
    assert(radio_scm_roundtrip_page(mock_rt_transport, &m, mock_rt_clean, &m,
                                    0xc0000000ULL, 4096ULL, &buf, m.buf_pa,
                                    mock_rt_canary, &m, &out));
    assert(out.step_mask == 0x1fu && out.owner_state == RADIO_OWN_HLOS);
    assert(radio_scm_can_free_window((enum radio_scm_owner_state)out.owner_state));
    assert(m.calls == 2u && m.cleans == 2u && m.canary_calls == 2u);

    /* 2. Share rejected by firmware -> no reclaim, safe to free. */
    memset(&m, 0, sizeof(m));
    m.buf = &buf; m.buf_pa = 0x90000000ULL;
    m.share_r0 = 0ULL; m.share_r1 = (uint64_t)(int64_t)-22;
    assert(radio_scm_roundtrip_page(mock_rt_transport, &m, mock_rt_clean, &m,
                                    0xc0000000ULL, 4096ULL, &buf, m.buf_pa,
                                    mock_rt_canary, &m, &out));
    assert(out.step_mask == RADIO_SCM_RT_SHARE_CALLED);
    assert(out.owner_state == RADIO_OWN_HLOS && out.share_r1 == (uint32_t)-22);
    assert(radio_scm_can_free_window((enum radio_scm_owner_state)out.owner_state));
    assert(m.calls == 1u && m.canary_calls == 0u);

    /* 3. Share succeeded, reclaim failed -> STRANDED, MUST NOT FREE! */
    memset(&m, 0, sizeof(m));
    m.buf = &buf; m.buf_pa = 0x90000000ULL;
    m.reclaim_r0 = 0ULL; m.reclaim_r1 = (uint64_t)(int64_t)-99;
    assert(radio_scm_roundtrip_page(mock_rt_transport, &m, mock_rt_clean, &m,
                                    0xc0000000ULL, 4096ULL, &buf, m.buf_pa,
                                    mock_rt_canary, &m, &out));
    assert(out.step_mask == (RADIO_SCM_RT_SHARE_CALLED | RADIO_SCM_RT_SHARE_OK | RADIO_SCM_RT_RECLAIM_CALLED));
    assert(out.owner_state == RADIO_OWN_STRANDED && out.reclaim_r1 == (uint32_t)-99);
    assert(!radio_scm_can_free_window((enum radio_scm_owner_state)out.owner_state));
    assert(m.calls == 2u);
}

int main(void)
{
    test_encoders();
    test_session_and_caps();
    test_ownership_state_machine();
    test_roundtrip_helper();
    puts("SCM MP_ASSIGN / PAS / ownership tests passed");
    return 0;
}

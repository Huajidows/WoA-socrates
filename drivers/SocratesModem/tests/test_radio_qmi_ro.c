#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "../driver/core/radio_qmi_ro.h"
#include "../driver/resident/socrates_modem_ioctl.h"

static void test_request_and_dms(void)
{
    uint8_t req[8];
    assert(radio_qmi_build_get_req(0, RADIO_DMS_GET_REV_ID, req, sizeof(req)) == 0);
    assert(radio_qmi_build_get_req(3, RADIO_DMS_GET_REV_ID, req, 6) == 0);
    assert(radio_qmi_build_get_req(3, RADIO_DMS_GET_REV_ID, req, sizeof(req)) == 7);
    assert(req[0] == 0x00 && req[1] == 0x03 && req[2] == 0x00);
    assert(req[3] == 0x23 && req[4] == 0x00 && req[5] == 0x00 && req[6] == 0x00);

    /* Synthetic DMS_GET_REV_ID response: Result OK (0x02) + ASCII rev (0x01) */
    const uint8_t resp[] = {
        0x02, 0x03, 0x00, 0x23, 0x00, 0x13, 0x00,
        0x02, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x01, 0x09, 0x00, 'M','P','S','S','.','D','E','.','3'
    };
    radio_qmi_header hdr;
    assert(radio_qmi_parse_header(resp, sizeof(resp), &hdr));
    assert(hdr.ctl_flags == RADIO_QMI_CTL_RESP && hdr.txn_id == 3 && hdr.msg_id == RADIO_DMS_GET_REV_ID);
    assert(hdr.has_result && hdr.qmi_result == 0 && hdr.qmi_error == 0);

    char rev[32];
    assert(radio_qmi_parse_ascii_tlv(resp, sizeof(resp), 0x01u, rev, sizeof(rev)));
    assert(strcmp(rev, "MPSS.DE.3") == 0);

    const uint8_t mode_resp[] = {
        0x02, 0x04, 0x00, 0x2D, 0x00, 0x0B, 0x00,
        0x02, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x01, 0x01, 0x00, 0x00
    };
    uint8_t mode = 0xffu;
    assert(radio_qmi_parse_op_mode(mode_resp, sizeof(mode_resp), &mode));
    assert(mode == 0u);
}

static void test_uim_and_nas(void)
{
    /* UIM_GET_CARD_STATUS with 2 slots: slot 0 PRESENT + 1 USIM READY, slot 1 ABSENT */
    const uint8_t uim[] = {
        0x02, 0x05, 0x00, 0x2F, 0x00, 0x2F, 0x00,
        0x02, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x10, 0x25, 0x00,
        0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, /* indices */
        0x02, /* 2 slots */
        /* slot 0: present(1), upin(0), ret(0,0), err(0), num_apps(1) */
        0x01, 0x00, 0x00, 0x00, 0x00, 0x01,
        /* app 0: type=USIM(2), state=READY(7), perso(0,0,0,0), aid_len=2, aid=0xA0,0x00, 7 trailing bytes */
        0x02, 0x07, 0x00, 0x00, 0x00, 0x00, 0x02, 0xA0, 0x00,
        0x00, 0x01, 0x03, 0x0A, 0x01, 0x03, 0x0A,
        /* slot 1: absent(0), num_apps(0) */
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    radio_uim_card_status st;
    assert(radio_qmi_parse_uim_card_status(uim, sizeof(uim), &st));
    assert(st.num_slots == 2u);
    assert(st.slots[0].card_state == 1u && st.slots[0].num_apps == 1u);
    assert(st.slots[0].first_app_type == 2u && st.slots[0].first_app_state == 7u);
    assert(st.slots[1].card_state == 0u && st.slots[1].num_apps == 0u);

    /* NAS_GET_SERVING_SYSTEM: registered(1), LTE(8)+NR5G(12), PLMN 460/00 "CMCC" */
    const uint8_t nas_ss[] = {
        0x02, 0x06, 0x00, 0x24, 0x00, 0x1D, 0x00,
        0x02, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x01, 0x07, 0x00, 0x01, 0x01, 0x01, 0x02, 0x02, 0x08, 0x0C,
        0x12, 0x09, 0x00, 0xCC, 0x01, 0x00, 0x00, 0x04, 'C','M','C','C'
    };
    radio_nas_serving_sys ss;
    assert(radio_qmi_parse_nas_serving(nas_ss, sizeof(nas_ss), &ss));
    assert(ss.reg_state == 1u && ss.num_radio_ifs == 2u && ss.radio_ifs[0] == 8u && ss.radio_ifs[1] == 12u);
    assert(ss.has_plmn && ss.mcc == 460u && ss.mnc == 0u && strcmp(ss.plmn_desc, "CMCC") == 0);

    /* NAS_GET_SIGNAL_INFO: LTE (-65, -10, -95, +120) + NR5G (-88, +150, -9) */
    const uint8_t nas_sig[] = {
        0x02, 0x07, 0x00, 0x4F, 0x00, 0x19, 0x00,
        0x02, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x14, 0x06, 0x00, (uint8_t)-65, (uint8_t)-10, 0xA1, 0xFF, 0x78, 0x00,
        0x17, 0x06, 0x00, 0xA8, 0xFF, 0x96, 0x00, 0xF7, 0xFF
    };
    radio_nas_signal_info sig;
    assert(radio_qmi_parse_nas_signal(nas_sig, sizeof(nas_sig), &sig));
    assert(sig.has_lte && sig.lte_rssi == -65 && sig.lte_rsrq == -10 && sig.lte_rsrp == -95 && sig.lte_snr_tenth_db == 120);
    assert(sig.has_nr5g && sig.nr5g_rsrp == -88 && sig.nr5g_snr_tenth_db == 150 && sig.nr5g_rsrq == -9);
}

static void test_uim_slots_carriers_zero_pii(void)
{
    /* Verify ABI size and offsets for v2 SOCRATES_MODEM_STATUS */
    assert(sizeof(SOCRATES_MODEM_STATUS) == 320u);
    assert(offsetof(SOCRATES_MODEM_STATUS, slot_present_mask) == 280u);
    assert(offsetof(SOCRATES_MODEM_STATUS, slot_carrier_mask) == 284u);
    assert(offsetof(SOCRATES_MODEM_STATUS, slot_carrier) == 288u);

    /* Direct IIN mapping coverage (swapped-nibble BCD, first 3 bytes only) */
    const uint8_t cmcc00[3] = { 0x98, 0x68, 0x00 }; /* 898600 */
    const uint8_t cmcc02[3] = { 0x98, 0x68, 0x20 }; /* 898602 */
    const uint8_t cmcc04[3] = { 0x98, 0x68, 0x40 }; /* 898604 */
    const uint8_t cmcc07[3] = { 0x98, 0x68, 0x70 }; /* 898607 */
    const uint8_t cmcc08[3] = { 0x98, 0x68, 0x80 }; /* 898608 */
    const uint8_t cucc01[3] = { 0x98, 0x68, 0x10 }; /* 898601 */
    const uint8_t cucc06[3] = { 0x98, 0x68, 0x60 }; /* 898606 */
    const uint8_t cucc09[3] = { 0x98, 0x68, 0x90 }; /* 898609 */
    const uint8_t ctcc03[3] = { 0x98, 0x68, 0x30 }; /* 898603 */
    const uint8_t ctcc05[3] = { 0x98, 0x68, 0x50 }; /* 898605 */
    const uint8_t ctcc11[3] = { 0x98, 0x68, 0x11 }; /* 898611 */
    const uint8_t cbn15[3]  = { 0x98, 0x68, 0x51 }; /* 898615 */
    const uint8_t foreign[3]= { 0x98, 0x10, 0x62 }; /* 890126 */
    const uint8_t badbcd[3] = { 0xFF, 0xFF, 0xFF };
    assert(strcmp(radio_qmi_map_iin3_bcd(cmcc00), "CMCC") == 0);
    assert(strcmp(radio_qmi_map_iin3_bcd(cmcc02), "CMCC") == 0);
    assert(strcmp(radio_qmi_map_iin3_bcd(cmcc04), "CMCC") == 0);
    assert(strcmp(radio_qmi_map_iin3_bcd(cmcc07), "CMCC") == 0);
    assert(strcmp(radio_qmi_map_iin3_bcd(cmcc08), "CMCC") == 0);
    assert(strcmp(radio_qmi_map_iin3_bcd(cucc01), "CUCC") == 0);
    assert(strcmp(radio_qmi_map_iin3_bcd(cucc06), "CUCC") == 0);
    assert(strcmp(radio_qmi_map_iin3_bcd(cucc09), "CUCC") == 0);
    assert(strcmp(radio_qmi_map_iin3_bcd(ctcc03), "CTCC") == 0);
    assert(strcmp(radio_qmi_map_iin3_bcd(ctcc05), "CTCC") == 0);
    assert(strcmp(radio_qmi_map_iin3_bcd(ctcc11), "CTCC") == 0);
    assert(strcmp(radio_qmi_map_iin3_bcd(cbn15),  "CBN") == 0);
    assert(strcmp(radio_qmi_map_iin3_bcd(foreign),"UNKNOWN") == 0);
    assert(strcmp(radio_qmi_map_iin3_bcd(badbcd), "UNKNOWN") == 0);

    /* Synthetic QMI_UIM_GET_SLOTS_STATUS (0x0047): slot1=CMCC(898600), slot2=CUCC(898601) */
    const uint8_t slots_dual[] = {
        0x02, 0x08, 0x00, 0x47, 0x00, 0x33, 0x00,
        0x02, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x10, 0x29, 0x00,
        0x02, /* 2 physical slots */
        /* slot 1: present(2), active(1), logical=1, iccid_len=10, synthetic dummy bytes */
        0x02,0x00,0x00,0x00, 0x01,0x00,0x00,0x00, 0x01, 0x0A,
        0x98,0x68,0x00, 0x00,0x00,0x00,0x00,0x00,0x00,0x00,
        /* slot 2: present(2), active(1), logical=2, iccid_len=10, synthetic dummy bytes */
        0x02,0x00,0x00,0x00, 0x01,0x00,0x00,0x00, 0x02, 0x0A,
        0x98,0x68,0x10, 0x00,0x00,0x00,0x00,0x00,0x00,0x00
    };
    radio_uim_slots_carriers sc;
    assert(radio_qmi_parse_uim_slots_carriers(slots_dual, sizeof(slots_dual), &sc));
    assert(sc.num_slots == 2u);
    assert(sc.slot_present_mask == 0x3u);
    assert(sc.slot_carrier_mask == 0x3u);
    assert(strcmp(sc.slot_carrier[0], "CMCC") == 0);
    assert(strcmp(sc.slot_carrier[1], "CUCC") == 0);

    /* Single-SIM case: slot1=CTCC(898611), slot2=ABSENT */
    const uint8_t slots_single[] = {
        0x02, 0x09, 0x00, 0x47, 0x00, 0x22, 0x00,
        0x02, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x10, 0x18, 0x00,
        0x02,
        0x02,0x00,0x00,0x00, 0x01,0x00,0x00,0x00, 0x01, 0x03, 0x98,0x68,0x11,
        0x01,0x00,0x00,0x00, 0x01,0x00,0x00,0x00, 0x02, 0x00
    };
    assert(radio_qmi_parse_uim_slots_carriers(slots_single, sizeof(slots_single), &sc));
    assert(sc.slot_present_mask == 0x1u);
    assert(sc.slot_carrier_mask == 0x3u);
    assert(strcmp(sc.slot_carrier[0], "CTCC") == 0);
    assert(strcmp(sc.slot_carrier[1], "ABSENT") == 0);

    /* Truncated TLV must fail safely without OOB read */
    assert(!radio_qmi_parse_uim_slots_carriers(slots_dual, sizeof(slots_dual) - 5u, &sc));
}

int main(void)
{
    test_request_and_dms();
    test_uim_and_nas();
    test_uim_slots_carriers_zero_pii();
    printf("QMI read-only DMS/UIM/NAS + zero-PII slots parser tests passed\n");
    return 0;
}

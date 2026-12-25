/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * socrates_modem_ioctl.h - Shared kernel/user IOCTL contract for resident
 * SocratesModem.sys on Redmi K60 Pro (socrates, SM8550) Windows 11 ARM64.
 */
#ifndef SOCRATES_MODEM_IOCTL_H
#define SOCRATES_MODEM_IOCTL_H

#include <stdint.h>

#define SOCRATES_MODEM_DEV_NT   L"\\Device\\SocratesModem"
#define SOCRATES_MODEM_DEV_DOS  L"\\DosDevices\\SocratesModem"
#define SOCRATES_MODEM_USER_PATH "\\\\.\\SocratesModem"

#define FILE_DEVICE_SOCRATES_MODEM 0x8055u
#define SOCRATES_CTL_CODE(fn) \
    ((FILE_DEVICE_SOCRATES_MODEM << 16) | ((fn) << 2) | 0u /* METHOD_BUFFERED */)

#define IOCTL_SOCRATES_MODEM_GET_STATUS  SOCRATES_CTL_CODE(0x801u)
#define IOCTL_SOCRATES_MODEM_QMI_XFER    SOCRATES_CTL_CODE(0x802u)
#define IOCTL_SOCRATES_MODEM_SET_OP_MODE SOCRATES_CTL_CODE(0x803u)
#define IOCTL_SOCRATES_MODEM_IPA_INIT    SOCRATES_CTL_CODE(0x804u)
#define IOCTL_SOCRATES_MODEM_DATA_TX     SOCRATES_CTL_CODE(0x805u)
#define IOCTL_SOCRATES_MODEM_DATA_RX     SOCRATES_CTL_CODE(0x806u)

typedef struct _SOCRATES_IPA_STATUS {
    uint32_t ok;
    /* bit0=ip0,1=qmp,2=smmu,3=map,4=pas15,5=gsi_en,6=hw_cfg,7=gsi_ch,8=mem_tbl,9=qmi_init_rsp,10=qmi_uc_rdy,11=qmi_ind_sent */
    uint32_t step_mask;
    uint32_t ip0_addr;
    uint32_t ip0_unit_khz;
    uint32_t ip0_vote;
    uint32_t smmu_cb;
    uint32_t smmu_gfsr;
    uint32_t flavor_0;
    uint32_t shared_mem_size;
    uint32_t gsi_status_before;
    uint32_t gsi_status_after;
    uint32_t gsi_hw_param_2;
    uint32_t gsi_hw_param_4;
    uint32_t pas15_r0;
    uint32_t pas15_r1;
    uint32_t fail_code;
    uint32_t tx_pkts;
    uint32_t rx_pkts;
    uint32_t lan_rx_pkts;
    uint32_t rx_q_drops;
} SOCRATES_IPA_STATUS;

#define SOCRATES_DATA_MAX_PKT 2048u

typedef struct _SOCRATES_DATA_PKT {
    uint32_t mux_id;
    uint32_t len;
    uint32_t status;            /* 0=OK, 1=NOT_READY, 2=EMPTY, 3=FULL */
    uint8_t  data[SOCRATES_DATA_MAX_PKT];
} SOCRATES_DATA_PKT;

#define SOCRATES_MODEM_STATUS_VERSION 2u
#define SOCRATES_MODEM_STATUS_V1_SIZE 280u

typedef struct _SOCRATES_MODEM_STATUS {
    uint32_t version;
    uint32_t state;             /* 0=BOOTING, 1=ONLINE, 2=REGISTERED, 3=ERROR, 4=STOPPING */
    uint32_t fail_code;
    uint32_t uptime_ms;

    /* Transport counters */
    uint32_t ipcc_glink_irqs;
    uint32_t ipcc_smp2p_irqs;
    uint32_t qrtr_rx_pkts;
    uint32_t qrtr_tx_pkts;
    uint32_t rmtfs_reqs;
    uint32_t rmtfs_ok;
    uint32_t rmtfs_reads;
    uint32_t rmtfs_writes;
    uint32_t tftp_reqs;
    uint32_t servloc_reqs;
    uint32_t mpss_svcs_count;
    uint32_t core_svc_mask;     /* bit0=DMS,1=NAS,2=UIM,3=WDS,4=VOICE,5=LOC,6=IPA */

    /* Radio / DMS / UIM / NAS live telemetry (zero PII) */
    uint32_t dms_op_mode;       /* 0=ONLINE, 1=LPM, 3=OFFLINE, 5=SHUTTING_DOWN */
    uint32_t uim_num_slots;
    uint32_t uim_gw_pri;        /* 0xFFFF=none, else (slot<<8)|app */
    uint32_t uim_active_slot;   /* 1 or 2 */
    uint32_t uim_card_state;    /* 0=ABSENT, 1=PRESENT, 2=ERROR */
    uint32_t uim_app_type;      /* 2=USIM */
    uint32_t uim_app_state;     /* 1=DETECTED, 7=READY */

    uint32_t nas_reg_state;     /* 0=NOT_REG, 1=REGISTERED, 2=SEARCHING */
    uint32_t nas_cs_attach;
    uint32_t nas_ps_attach;     /* 1=ATTACHED */
    uint32_t nas_rat;           /* 8=LTE, 12=NR5G */
    uint32_t nas_mcc;
    uint32_t nas_mnc;
    uint32_t nas_rf_band;
    uint32_t nas_rf_arfcn;
    int32_t  nas_rsrp_dbm;
    int32_t  nas_rsrq_db;
    int32_t  nas_snr_tenth_db;

    char     dms_rev[96];
    char     home_net_name[48];

    /* v2 (offset 280..319): Zero-PII per-slot sanitized carrier codes from QMI_UIM_GET_SLOTS_STATUS */
    uint32_t slot_present_mask; /* bit0=slot1 present, bit1=slot2 present */
    uint32_t slot_carrier_mask; /* bit0=slot1 carrier populated, bit1=slot2 carrier populated */
    char     slot_carrier[2][16]; /* ASCII: "CMCC"/"CUCC"/"CTCC"/"CBN"/"ABSENT"/"UNKNOWN" */
} SOCRATES_MODEM_STATUS;

#if defined(__STDC_VERSION__) && (__STDC_VERSION__ >= 201112L)
_Static_assert(sizeof(SOCRATES_MODEM_STATUS) == 320u, "SOCRATES_MODEM_STATUS must be 320 bytes");
#endif

#define SOCRATES_QMI_MAX_PAYLOAD 1024u

typedef struct _SOCRATES_QMI_XFER {
    uint32_t service_id;        /* e.g. 1=WDS, 2=DMS, 3=NAS, 11=UIM, 16=LOC, 49=IPA */
    uint32_t timeout_ms;        /* 0 -> default 3000ms */
    uint32_t tx_len;            /* raw QMI message bytes (ctl_flags..TLVs) */
    uint32_t rx_len;            /* output: received QMI message bytes */
    uint32_t status;            /* 0=OK, 1=NO_SVC, 2=TX_FAIL, 3=TIMEOUT */
    uint8_t  payload[SOCRATES_QMI_MAX_PAYLOAD];
} SOCRATES_QMI_XFER;

#endif

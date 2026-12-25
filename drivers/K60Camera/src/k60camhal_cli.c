#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "k60camhal_ioctl.h"

static void usage(void) {
    puts("Usage:");
    puts("  k60camhal_cli.exe caps");
    puts("  k60camhal_cli.exe status");
    puts("  k60camhal_cli.exe vcm [pos=512]");
    puts("  k60camhal_cli.exe flash <probe|off|torch|strobe> [mA] [ms]");
    puts("  k60camhal_cli.exe bench <imx800|ov16a1q|ov08d10|ov02b10> [frames=30] [out.raw] [--alt] [--exp N] [--gain N] [--focus N]");
    puts("  k60camhal_cli.exe focus_sweep <out_prefix> [frames_per_step=4]");
}

static int parse_sensor(const char *s) {
    if (strcmp(s, "imx800")  == 0) return K60CAM_SENSOR_IMX800;
    if (strcmp(s, "ov16a1q") == 0) return K60CAM_SENSOR_OV16A1Q;
    if (strcmp(s, "ov08d10") == 0) return K60CAM_SENSOR_OV08D10;
    if (strcmp(s, "ov02b10") == 0) return K60CAM_SENSOR_OV02B10;
    return -1;
}

static double compute_center_sharpness_raw10(const uint8_t *raw, uint32_t w, uint32_t h, uint32_t stride) {
    /* Fast gradient energy on central 25% ROI using top 8 bits of MIPI RAW10 */
    uint32_t y0 = (h * 3) / 8, y1 = (h * 5) / 8;
    uint32_t x0 = (w * 3) / 8, x1 = (w * 5) / 8;
    x0 &= ~3U; x1 &= ~3U;
    double energy = 0.0;
    uint64_t cnt = 0;
    for (uint32_t y = y0; y + 2 < y1; y += 2) {
        const uint8_t *r0 = raw + (size_t)y * stride;
        const uint8_t *r2 = raw + (size_t)(y + 2) * stride;
        for (uint32_t x = x0; x + 4 < x1; x += 4) {
            uint32_t bi = (x / 4) * 5;
            /* Compare same-color pixels (stride 2 in x and y) */
            int p0 = r0[bi + 0];
            int p2 = r0[bi + 2];
            int q0 = r2[bi + 0];
            int dx = p2 - p0;
            int dy = q0 - p0;
            energy += (double)(dx * dx + dy * dy);
            cnt++;
        }
    }
    return (cnt > 0) ? (energy / (double)cnt) : 0.0;
}

int main(int argc, char **argv) {
    if (argc < 2) { usage(); return 2; }

    HANDLE h = CreateFileA(K60HAL_USER_PATH, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        printf("CreateFile(%s) failed: err=%lu\n", K60HAL_USER_PATH, (unsigned long)GetLastError());
        return 1;
    }

    DWORD ret = 0;
    if (strcmp(argv[1], "caps") == 0) {
        K60HAL_CAPS caps;
        memset(&caps, 0, sizeof(caps));
        if (!DeviceIoControl(h, IOCTL_K60HAL_GET_CAPS, NULL, 0, &caps, sizeof(caps), &ret, NULL)) {
            printf("GET_CAPS failed: err=%lu\n", (unsigned long)GetLastError());
            CloseHandle(h);
            return 1;
        }
        printf("K60CamHal v0x%08x sensors=%u\n", caps.version, caps.sensor_count);
        for (uint32_t i = 0; i < caps.sensor_count; i++) {
            const K60HAL_SENSOR_CAP *c = &caps.sensors[i];
            printf("  [%u] %-16s %ux%u@%ufps stride=%u bytes=%u exp=[%u..%u] gain=[%u..%u] vcm=%u front=%u\n",
                   c->sensor_id, c->name, c->width, c->height, c->fps_num, c->stride, c->frame_bytes,
                   c->min_exp_lines, c->max_exp_lines, c->min_gain_x256, c->max_gain_x256, c->has_vcm, c->is_front);
        }
        CloseHandle(h);
        return 0;
    }

    if (strcmp(argv[1], "status") == 0) {
        K60HAL_STATUS st;
        memset(&st, 0, sizeof(st));
        if (!DeviceIoControl(h, IOCTL_K60HAL_GET_STATUS, NULL, 0, &st, sizeof(st), &ret, NULL)) {
            printf("GET_STATUS failed: err=%lu\n", (unsigned long)GetLastError());
            CloseHandle(h);
            return 1;
        }
        printf("streaming=%u sensor=%u %ux%u seq=%u sof=%u drop=%u exp=%u gain=%u focus=%u vcm=%u cciErr=%u smmu=0x%08x rx=0x%08x rdi=0x%08x slots=%u err=0x%08x\n",
               st.streaming, st.sensor_id, st.width, st.height, st.frame_seq, st.sof_count, st.drop_count,
               st.exp_lines, st.gain_x256, st.focus_pos, st.vcm_ok, st.cci_err_count, st.smmu_gfsr,
               st.last_rx_irq, st.last_rdi_irq, st.ring_slots, st.last_error);
        CloseHandle(h);
        return 0;
    }

    if (strcmp(argv[1], "vcm") == 0) {
        uint32_t pos = (argc >= 3) ? (uint32_t)strtoul(argv[2], NULL, 0) : 512U;
        K60HAL_VCM_PROBE_OUT out;
        memset(&out, 0, sizeof(out));
        if (!DeviceIoControl(h, IOCTL_K60HAL_VCM_PROBE, &pos, sizeof(pos), &out, sizeof(out), &ret, NULL)) {
            printf("VCM_PROBE failed: err=%lu\n", (unsigned long)GetLastError());
            CloseHandle(h);
            return 1;
        }
        printf("[VCM DW9825A] present=%u init=%u write=%u read=%u pos=%u cci_st=0x%08x\n",
               out.vcm_present, out.init_ok, out.write_ok, out.read_ok, out.test_pos, out.last_cci_st);
        printf("  before[0..7]:");
        for (int i = 0; i < 8; i++) printf(" %02x", out.regs_before[i]);
        printf("\n  after [0..7]:");
        for (int i = 0; i < 8; i++) printf(" %02x", out.regs_after[i]);
        printf("\n");
        CloseHandle(h);
        return 0;
    }

    if (strcmp(argv[1], "flash") == 0 && argc >= 3) {
        K60HAL_FLASH_REQ req = { K60HAL_FLASH_PROBE, 0, 0, 0 };
        if (strcmp(argv[2], "probe") == 0) req.mode = K60HAL_FLASH_PROBE;
        else if (strcmp(argv[2], "off") == 0) req.mode = K60HAL_FLASH_OFF;
        else if (strcmp(argv[2], "torch") == 0) req.mode = K60HAL_FLASH_TORCH;
        else if (strcmp(argv[2], "strobe") == 0) req.mode = K60HAL_FLASH_STROBE;
        else { usage(); CloseHandle(h); return 2; }
        if (argc >= 4) req.current_ma = (uint32_t)strtoul(argv[3], NULL, 0);
        if (argc >= 5) req.timeout_ms = (uint32_t)strtoul(argv[4], NULL, 0);
        K60HAL_FLASH_OUT out;
        memset(&out, 0, sizeof(out));
        if (!DeviceIoControl(h, IOCTL_K60HAL_FLASH_CTRL, &req, sizeof(req), &out, sizeof(out), &ret, NULL)) {
            printf("FLASH_CTRL failed: err=%lu\n", (unsigned long)GetLastError());
            CloseHandle(h);
            return 1;
        }
        printf("[PM8550 FLASH] ok=%u ver=0x%08x apid=%u write_ee=%u st=0x%08x rev=0x%02x type=0x%02x sub=0x%02x s1=0x%02x s2=0x%02x mod=0x%02x en=0x%02x itarg=0x%02x\n",
               out.ok, out.spmi_version, out.apid, out.write_ee, out.last_status,
               out.rev, out.type, out.subtype, out.status1, out.status2,
               out.module_en, out.chan_en, out.itarget0);
        CloseHandle(h);
        return out.ok ? 0 : 1;
    }

    if (strcmp(argv[1], "bench") == 0 && argc >= 3) {
        int sid = parse_sensor(argv[2]);
        if (sid < 0) { usage(); CloseHandle(h); return 2; }
        uint32_t nFrames = 30U;
        const char *outPath = NULL;
        uint32_t flags = 0;
        K60HAL_CTRL_REQ ctrl;
        memset(&ctrl, 0, sizeof(ctrl));

        for (int i = 3; i < argc; i++) {
            if (strcmp(argv[i], "--alt") == 0) flags |= K60HAL_START_ALT_MODE;
            else if (strcmp(argv[i], "--tp") == 0) flags |= K60HAL_START_TEST_PATTERN;
            else if (strcmp(argv[i], "--exp") == 0 && i + 1 < argc) { ctrl.mask |= K60HAL_CTRL_EXPOSURE; ctrl.exp_lines = (uint32_t)strtoul(argv[++i], NULL, 0); }
            else if (strcmp(argv[i], "--gain") == 0 && i + 1 < argc) { ctrl.mask |= K60HAL_CTRL_GAIN; ctrl.gain_x256 = (uint32_t)strtoul(argv[++i], NULL, 0); }
            else if (strcmp(argv[i], "--focus") == 0 && i + 1 < argc) { ctrl.mask |= K60HAL_CTRL_FOCUS; ctrl.focus_pos = (uint32_t)strtoul(argv[++i], NULL, 0); }
            else if (argv[i][0] >= '0' && argv[i][0] <= '9' && i == 3) nFrames = (uint32_t)strtoul(argv[i], NULL, 0);
            else if (argv[i][0] != '-' && !outPath) outPath = argv[i];
        }

        K60HAL_START_REQ sreq = { (uint32_t)sid, flags, 0, 0 };
        K60HAL_STATUS st;
        memset(&st, 0, sizeof(st));
        if (!DeviceIoControl(h, IOCTL_K60HAL_START_STREAM, &sreq, sizeof(sreq), &st, sizeof(st), &ret, NULL)) {
            printf("START_STREAM failed: err=%lu\n", (unsigned long)GetLastError());
            CloseHandle(h);
            return 1;
        }
        printf("[START] sensor=%u %ux%u stride=%u bytes=%u slots=%u pa0=0x%llx vcm_ok=%u err=0x%08x\n",
               st.sensor_id, st.width, st.height, st.stride, st.frame_bytes, st.ring_slots,
               (unsigned long long)st.dma_pa0, st.vcm_ok, st.last_error);

        if (ctrl.mask != 0) {
            if (!DeviceIoControl(h, IOCTL_K60HAL_SET_CTRL, &ctrl, sizeof(ctrl), NULL, 0, &ret, NULL)) {
                printf("SET_CTRL failed: err=%lu\n", (unsigned long)GetLastError());
            } else {
                printf("[CTRL] queued mask=0x%x exp=%u gain=%u focus=%u\n", ctrl.mask, ctrl.exp_lines, ctrl.gain_x256, ctrl.focus_pos);
            }
        }

        size_t bufSz = sizeof(K60HAL_FRAME_HDR) + st.frame_bytes;
        uint8_t *buf = (uint8_t *)malloc(bufSz);
        if (!buf) { printf("malloc(%zu) failed\n", bufSz); CloseHandle(h); return 1; }

        uint32_t lastSeq = 0, gotFrames = 0;
        uint64_t t0 = 0, tLast = 0, qFreq = 1;
        for (uint32_t f = 0; f < nFrames; f++) {
            K60HAL_WAIT_REQ wreq = { lastSeq, 1500U };
            DWORD got = 0;
            if (!DeviceIoControl(h, IOCTL_K60HAL_WAIT_FRAME, &wreq, sizeof(wreq), buf, (DWORD)bufSz, &got, NULL)) {
                printf("[WAIT] frame %u failed: err=%lu\n", f, (unsigned long)GetLastError());
                break;
            }
            const K60HAL_FRAME_HDR *hdr = (const K60HAL_FRAME_HDR *)buf;
            if (got < sizeof(*hdr) || hdr->magic != 0x4630364BU) {
                printf("[WAIT] bad header got=%lu magic=0x%08x\n", (unsigned long)got, hdr->magic);
                break;
            }
            if (gotFrames == 0) { t0 = hdr->qpc_timestamp; qFreq = hdr->qpc_freq ? hdr->qpc_freq : 1; }
            tLast = hdr->qpc_timestamp;
            lastSeq = hdr->frame_seq;
            gotFrames++;
            if (f == 0 || f == nFrames - 1 || (f % 10 == 0)) {
                double sharp = compute_center_sharpness_raw10(buf + sizeof(*hdr), hdr->width, hdr->height, hdr->stride);
                printf("  frame#%02u seq=%u bytes=%u exp=%u gain=%u focus=%u sharp=%.1f\n",
                       f, hdr->frame_seq, hdr->payload_bytes, hdr->exp_lines, hdr->gain_x256, hdr->focus_pos, sharp);
            }
        }

        if (gotFrames >= 2 && tLast > t0) {
            double sec = (double)(tLast - t0) / (double)qFreq;
            printf("[BENCH] captured %u frames in %.3f s -> %.2f FPS\n", gotFrames, sec, (double)(gotFrames - 1) / sec);
        }

        if (outPath && gotFrames > 0) {
            const K60HAL_FRAME_HDR *hdr = (const K60HAL_FRAME_HDR *)buf;
            FILE *fp = fopen(outPath, "wb");
            if (fp) {
                fwrite(buf + sizeof(*hdr), 1, hdr->payload_bytes, fp);
                fclose(fp);
                printf("[SAVE] wrote %u bytes to %s\n", hdr->payload_bytes, outPath);
            }
        }

        memset(&st, 0, sizeof(st));
        DeviceIoControl(h, IOCTL_K60HAL_GET_STATUS, NULL, 0, &st, sizeof(st), &ret, NULL);
        printf("[END] seq=%u sof=%u drop=%u cciErr=%u smmu=0x%08x rx=0x%08x rdi=0x%08x\n",
               st.frame_seq, st.sof_count, st.drop_count, st.cci_err_count, st.smmu_gfsr, st.last_rx_irq, st.last_rdi_irq);

        DeviceIoControl(h, IOCTL_K60HAL_STOP_STREAM, NULL, 0, NULL, 0, &ret, NULL);
        free(buf);
        CloseHandle(h);
        return (gotFrames > 0) ? 0 : 1;
    }

    if (strcmp(argv[1], "focus_sweep") == 0) {
        const char *prefix = (argc >= 3) ? argv[2] : NULL;
        uint32_t settleFrames = (argc >= 4) ? (uint32_t)strtoul(argv[3], NULL, 0) : 4U;

        K60HAL_START_REQ sreq = { K60CAM_SENSOR_IMX800, 0, 0, 0 };
        K60HAL_STATUS st;
        memset(&st, 0, sizeof(st));
        if (!DeviceIoControl(h, IOCTL_K60HAL_START_STREAM, &sreq, sizeof(sreq), &st, sizeof(st), &ret, NULL)) {
            printf("START_STREAM(IMX800) failed: err=%lu\n", (unsigned long)GetLastError());
            CloseHandle(h);
            return 1;
        }
        printf("[FOCUS SWEEP] IMX800 %ux%u vcm_ok=%u\n", st.width, st.height, st.vcm_ok);

        size_t bufSz = sizeof(K60HAL_FRAME_HDR) + st.frame_bytes;
        uint8_t *buf = (uint8_t *)malloc(bufSz);
        uint8_t *bestBuf = (uint8_t *)malloc(st.frame_bytes);
        uint32_t lastSeq = 0, bestPos = 0;
        double bestSharp = -1.0;

        static const uint32_t positions[] = { 100, 200, 300, 400, 500, 600, 700, 800, 900 };
        for (size_t i = 0; i < sizeof(positions)/sizeof(positions[0]); i++) {
            K60HAL_CTRL_REQ ctrl = { K60HAL_CTRL_FOCUS, 0, 0, positions[i] };
            DeviceIoControl(h, IOCTL_K60HAL_SET_CTRL, &ctrl, sizeof(ctrl), NULL, 0, &ret, NULL);
            double sharp = 0.0;
            for (uint32_t k = 0; k < settleFrames; k++) {
                K60HAL_WAIT_REQ wreq = { lastSeq, 1500U };
                DWORD got = 0;
                if (!DeviceIoControl(h, IOCTL_K60HAL_WAIT_FRAME, &wreq, sizeof(wreq), buf, (DWORD)bufSz, &got, NULL)) break;
                const K60HAL_FRAME_HDR *hdr = (const K60HAL_FRAME_HDR *)buf;
                lastSeq = hdr->frame_seq;
                if (k == settleFrames - 1) {
                    sharp = compute_center_sharpness_raw10(buf + sizeof(*hdr), hdr->width, hdr->height, hdr->stride);
                    printf("  focus=%4u -> seq=%u sharp=%8.2f\n", positions[i], hdr->frame_seq, sharp);
                    if (sharp > bestSharp && bestBuf) {
                        bestSharp = sharp;
                        bestPos = positions[i];
                        memcpy(bestBuf, buf + sizeof(*hdr), hdr->payload_bytes);
                    }
                }
            }
        }
        printf("[FOCUS BEST] pos=%u sharp=%.2f\n", bestPos, bestSharp);
        if (prefix && bestBuf && bestSharp >= 0.0) {
            char path[260];
            snprintf(path, sizeof(path), "%s_best_%u.raw", prefix, bestPos);
            FILE *fp = fopen(path, "wb");
            if (fp) {
                fwrite(bestBuf, 1, st.frame_bytes, fp);
                fclose(fp);
                printf("[SAVE] wrote best focused frame to %s\n", path);
            }
        }
        DeviceIoControl(h, IOCTL_K60HAL_STOP_STREAM, NULL, 0, NULL, 0, &ret, NULL);
        free(bestBuf);
        free(buf);
        CloseHandle(h);
        return 0;
    }

    usage();
    CloseHandle(h);
    return 2;
}

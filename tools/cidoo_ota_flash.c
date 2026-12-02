/*
 * CIDOO V75 Plus macOS IOKit USB-HID OTA Flasher (Interface 2, UsagePage 0xFFEF, Report ID 0x05)
 *
 * Implements the stock Evision/Telink B91 USB OTA protocol cleanly on macOS with zero
 * third-party dependencies (IOKit + CoreFoundation only).
 *
 * Usage:
 *   cidoo_ota_flash --version
 *   cidoo_ota_flash --flash <bridge_ota.bin>
 */

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/hid/IOHIDManager.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VID_EVISION 0x320F
#define PID_V75PLUS 0x5055
#define UP_OTA      0xFFEF
#define REPORT_ID   0x05

static uint8_t g_in_buf[64];
static uint8_t g_rx_pkt[64];
static int     g_rx_len = 0;
static volatile int g_rx_ready = 0;

static uint16_t crc16_telink(const uint8_t *data, size_t len) {
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; ++i) {
        uint8_t b = data[i];
        for (int bit = 0; bit < 8; ++bit) {
            if ((crc ^ b) & 1) crc = (uint16_t)((crc >> 1) ^ 0xA001);
            else               crc = (uint16_t)(crc >> 1);
            b >>= 1;
        }
    }
    return crc;
}

static uint32_t telink_crc32(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFUL;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc >> 1) ^ (0xEDB88320UL & (-(crc & 1)));
        }
    }
    return crc; // Telink OTA omits the final XOR (~crc32_std = crc)
}

static void input_report_cb(void *ctx, IOReturn res, void *sender,
                            IOHIDReportType type, uint32_t reportID,
                            uint8_t *report, CFIndex reportLength) {
    (void)ctx; (void)res; (void)sender; (void)type;
    if (reportID == REPORT_ID && reportLength > 0 && reportLength <= 64) {
        memcpy(g_rx_pkt, report, (size_t)reportLength);
        g_rx_len = (int)reportLength;
        g_rx_ready = 1;
        CFRunLoopStop(CFRunLoopGetCurrent());
    }
}

static int send_ota_pkt(IOHIDDeviceRef dev, const uint8_t *payload, size_t len,
                        uint8_t out_resp[64], double timeout_sec) {
    if (len > 63) return -1;
    uint8_t pkt[64];
    memset(pkt, 0xFF, sizeof(pkt)); // Critical: Evision OTA requires 0xFF padding!
    pkt[0] = REPORT_ID;
    memcpy(pkt + 1, payload, len);

    g_rx_ready = 0;
    g_rx_len = 0;
    IOReturn ret = IOHIDDeviceSetReport(dev, kIOHIDReportTypeOutput, REPORT_ID, pkt, 64);
    if (ret != kIOReturnSuccess) {
        fprintf(stderr, "IOHIDDeviceSetReport(Output) failed: 0x%08x\n", ret);
        return -1;
    }

    CFAbsoluteTime deadline = CFAbsoluteTimeGetCurrent() + timeout_sec;
    while (!g_rx_ready) {
        double rem = deadline - CFAbsoluteTimeGetCurrent();
        if (rem <= 0) return 0; // timeout
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, rem > 0.1 ? 0.1 : rem, true);
    }

    if (out_resp) {
        memset(out_resp, 0, 64);
        memcpy(out_resp, g_rx_pkt, (size_t)g_rx_len);
    }
    return g_rx_len;
}

static IOHIDDeviceRef open_cidoo_ota(IOHIDManagerRef *mgr_out) {
    IOHIDManagerRef mgr = IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone);
    if (!mgr) return NULL;

    CFMutableDictionaryRef match = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    int vid = VID_EVISION, pid = PID_V75PLUS, up = UP_OTA;
    CFNumberRef cf_vid = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &vid);
    CFNumberRef cf_pid = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &pid);
    CFNumberRef cf_up  = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &up);
    CFDictionarySetValue(match, CFSTR(kIOHIDVendorIDKey), cf_vid);
    CFDictionarySetValue(match, CFSTR(kIOHIDProductIDKey), cf_pid);
    CFDictionarySetValue(match, CFSTR(kIOHIDDeviceUsagePageKey), cf_up);
    CFRelease(cf_vid); CFRelease(cf_pid); CFRelease(cf_up);

    IOHIDManagerSetDeviceMatching(mgr, match);
    CFRelease(match);

    if (IOHIDManagerOpen(mgr, kIOHIDOptionsTypeNone) != kIOReturnSuccess) {
        fprintf(stderr, "IOHIDManagerOpen failed\n");
        CFRelease(mgr);
        return NULL;
    }

    CFSetRef devs = IOHIDManagerCopyDevices(mgr);
    if (!devs || CFSetGetCount(devs) == 0) {
        fprintf(stderr, "CIDOO V75PLUS OTA interface (320F:5055, UP 0xFFEF) not found!\n");
        fprintf(stderr, "Make sure the keyboard is plugged into USB and mode switch is on USB.\n");
        if (devs) CFRelease(devs);
        IOHIDManagerClose(mgr, kIOHIDOptionsTypeNone);
        CFRelease(mgr);
        return NULL;
    }

    CFIndex cnt = CFSetGetCount(devs);
    IOHIDDeviceRef *arr = (IOHIDDeviceRef *)malloc(sizeof(IOHIDDeviceRef) * (size_t)cnt);
    CFSetGetValues(devs, (const void **)arr);
    IOHIDDeviceRef dev = arr[0];
    CFRetain(dev);
    free(arr);
    CFRelease(devs);

    IOReturn ret = IOHIDDeviceOpen(dev, kIOHIDOptionsTypeNone);
    if (ret != kIOReturnSuccess) {
        fprintf(stderr, "IOHIDDeviceOpen failed: 0x%08x\n", ret);
        CFRelease(dev);
        IOHIDManagerClose(mgr, kIOHIDOptionsTypeNone);
        CFRelease(mgr);
        return NULL;
    }

    IOHIDDeviceRegisterInputReportCallback(dev, g_in_buf, sizeof(g_in_buf), input_report_cb, NULL);
    IOHIDDeviceScheduleWithRunLoop(dev, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    *mgr_out = mgr;
    return dev;
}

static int query_version(IOHIDDeviceRef dev) {
    uint8_t cmd[3] = {0x01, 0x00, 0x00};
    uint8_t resp[64];
    int n = send_ota_pkt(dev, cmd, sizeof(cmd), resp, 3.0);
    if (n <= 0) {
        fprintf(stderr, "No response to OTA version query!\n");
        return -1;
    }
    printf("OTA Version Reply (%d B): ", n);
    for (int i = 0; i < (n < 16 ? n : 16); ++i) printf("%02X ", resp[i]);
    printf("\n");
    if (n >= 12 && resp[0] == 0x05 && resp[1] == 0x01 && resp[2] == 0x08) {
        uint32_t ver = (uint32_t)resp[4] | ((uint32_t)resp[5] << 8) | ((uint32_t)resp[6] << 16) | ((uint32_t)resp[7] << 24);
        uint32_t crc = (uint32_t)resp[8] | ((uint32_t)resp[9] << 8) | ((uint32_t)resp[10] << 16) | ((uint32_t)resp[11] << 24);
        printf("  Stock FW Version: 0x%08X  CRC32: 0x%08X\n", ver, crc);
        return 0;
    }
    return -1;
}

static int flash_ota(IOHIDDeviceRef dev, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return -1; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 64 || sz > 262144) {
        fprintf(stderr, "Invalid OTA image size: %ld (must be 64..262144 bytes)\n", sz);
        fclose(f);
        return -1;
    }
    uint8_t *fw = (uint8_t *)malloc((size_t)sz);
    if (!fw || fread(fw, 1, (size_t)sz, f) != (size_t)sz) {
        fprintf(stderr, "Failed to read %s\n", path);
        free(fw); fclose(f); return -1;
    }
    fclose(f);

    // Validate Telink OTA header + CRC32 + 16-byte body alignment
    if (memcmp(fw + 0x20, "KNLT", 4) != 0) {
        fprintf(stderr, "ERROR: Missing KNLT magic at 0x20!\n");
        free(fw); return -1;
    }
    if (fw[0x06] != 0x5D || fw[0x07] != 0x02) {
        fprintf(stderr, "ERROR: CRC type at 0x06 is %02X %02X (must be 5D 02)!\n", fw[0x06], fw[0x07]);
        free(fw); return -1;
    }
    uint32_t hdr_sz = (uint32_t)fw[0x18] | ((uint32_t)fw[0x19] << 8) | ((uint32_t)fw[0x1A] << 16) | ((uint32_t)fw[0x1B] << 24);
    if (hdr_sz != (uint32_t)sz) {
        fprintf(stderr, "ERROR: Header size 0x%X != file size 0x%lX\n", hdr_sz, sz);
        free(fw); return -1;
    }
    if (((sz - 4) % 16) != 0) {
        fprintf(stderr, "ERROR: Body size (%ld) is not 16-byte aligned!\n", sz - 4);
        free(fw); return -1;
    }
    uint32_t crc_file = (uint32_t)fw[sz - 4] | ((uint32_t)fw[sz - 3] << 8) | ((uint32_t)fw[sz - 2] << 16) | ((uint32_t)fw[sz - 1] << 24);
    uint32_t crc_calc = telink_crc32(fw, (size_t)(sz - 4));
    if (crc_file != crc_calc) {
        fprintf(stderr, "ERROR: CRC32 mismatch (file=0x%08X, calc=0x%08X)\n", crc_file, crc_calc);
        free(fw); return -1;
    }

    uint32_t total_segs = (uint32_t)((sz + 15) / 16);
    printf("Verified OTA image %s: %ld bytes (%u segments), CRC32=0x%08X\n", path, sz, total_segs, crc_file);

    // 1) OTA Start
    uint8_t start_cmd[5] = {0x02, 0x02, 0x00, 0x01, 0xFF};
    uint8_t resp[64];
    int n = send_ota_pkt(dev, start_cmd, sizeof(start_cmd), resp, 3.0);
    printf("OTA Start sent (reply=%d B)\n", n);

    // 2) OTA Data (3 x 20-byte segments per 63-byte packet)
    uint32_t idx = 0;
    int last_pct = -1;
    CFAbsoluteTime t0 = CFAbsoluteTimeGetCurrent();
    while (idx < total_segs) {
        uint8_t pkt[63];
        uint32_t seg_cnt = 0;
        for (int s = 0; s < 3 && idx < total_segs; ++s) {
            uint8_t *seg = pkt + 3 + s * 20;
            seg[0] = (uint8_t)(idx & 0xFF);
            seg[1] = (uint8_t)((idx >> 8) & 0xFF);
            for (int k = 0; k < 16; ++k) {
                size_t off = (size_t)idx * 16 + (size_t)k;
                seg[2 + k] = (off < (size_t)sz) ? fw[off] : 0xFF;
            }
            uint16_t c16 = crc16_telink(seg, 18);
            seg[18] = (uint8_t)(c16 & 0xFF);
            seg[19] = (uint8_t)((c16 >> 8) & 0xFF);
            idx++;
            seg_cnt++;
        }
        pkt[0] = 0x02;
        pkt[1] = (uint8_t)(seg_cnt * 20);
        pkt[2] = 0x00;

        n = send_ota_pkt(dev, pkt, 3 + seg_cnt * 20, resp, 3.0);
        if (n <= 0) {
            fprintf(stderr, "\nTimeout waiting for ACK at segment %u!\n", idx);
            free(fw); return -1;
        }
        if (n >= 7 && resp[0] == 0x05 && resp[1] == 0x02 && resp[2] == 0x03 && resp[5] == 0xFF && resp[6] != 0) {
            fprintf(stderr, "\nOTA ERROR at segment %u: code=0x%02X\n", idx, resp[6]);
            free(fw); return -1;
        }

        int pct = (int)((idx * 100) / total_segs);
        if (pct / 10 != last_pct / 10 || idx == total_segs) {
            last_pct = pct;
            printf("  [%3d%%] Segment %u/%u (%.1fs)\n", pct, idx, total_segs, CFAbsoluteTimeGetCurrent() - t0);
            fflush(stdout);
        }
    }

    // 3) OTA End (two's complement of last_idx)
    uint16_t last_idx = (uint16_t)(idx - 1);
    uint16_t comp = (uint16_t)((0xFFFF - last_idx + 1) & 0xFFFF);
    uint8_t end_cmd[9] = {
        0x02, 0x06, 0x00,
        0x02, 0xFF,
        (uint8_t)(last_idx & 0xFF), (uint8_t)((last_idx >> 8) & 0xFF),
        (uint8_t)(comp & 0xFF), (uint8_t)((comp >> 8) & 0xFF)
    };
    n = send_ota_pkt(dev, end_cmd, sizeof(end_cmd), resp, 5.0);
    printf("OTA End reply (%d B): ", n);
    for (int i = 0; i < (n < 12 ? n : 12); ++i) printf("%02X ", resp[i]);
    printf("\n");

    free(fw);
    if (n >= 7 && resp[0] == 0x05 && resp[1] == 0x02 && resp[2] == 0x03 && resp[5] == 0xFF) {
        if (resp[6] == 0x00) {
            printf("OTA FLASH SUCCESS! Keyboard is rebooting into the new bank...\n");
            return 0;
        }
        fprintf(stderr, "OTA END FAILED: error code=0x%02X\n", resp[6]);
        return -1;
    }
    printf("OTA End sent (device may have already rebooted cleanly).\n");
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage:\n  %s --version\n  %s --flash <bridge_ota.bin>\n", argv[0], argv[0]);
        return 1;
    }
    IOHIDManagerRef mgr = NULL;
    IOHIDDeviceRef dev = open_cidoo_ota(&mgr);
    if (!dev) return 2;

    int rc = 0;
    if (strcmp(argv[1], "--version") == 0) {
        rc = query_version(dev);
    } else if (strcmp(argv[1], "--flash") == 0 && argc == 3) {
        rc = flash_ota(dev, argv[2]);
    } else {
        fprintf(stderr, "Invalid args\n");
        rc = 1;
    }

    IOHIDDeviceClose(dev, kIOHIDOptionsTypeNone);
    CFRelease(dev);
    IOHIDManagerClose(mgr, kIOHIDOptionsTypeNone);
    CFRelease(mgr);
    return rc == 0 ? 0 : 3;
}

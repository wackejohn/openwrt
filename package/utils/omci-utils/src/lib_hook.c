/*
 * fifo_hook.c - 全量 OMCI 拦截、DPI 解析、Injector 触发与【微型虚拟 MIB 协议栈】
 * 编译指令: gcc -O2 -Wall -fPIC -shared -o lib_hook.so fifo_hook.c -ldl -lpthread
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <dlfcn.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <time.h>
#include <stdarg.h>
#include <sys/ioctl.h>

static __thread int in_hook = 0;
static int vlan_config_fired = 0;

/* --- 动态 MIB 数据缓冲池 --- */
static int hook_mib_customized = 0;
static char hook_vendor_id[5] = {0};
static char hook_equipment_id[21] = {0};
static char hook_ont_version[15] = {0};
static int hook_mod_omcid = 0;
static char hook_omcid_version[15] = {0};

static uint16_t hook_mock_mibs[64];
static int hook_mock_mib_count = 0;

/* --- 抓包与调试开关 --- */
static int hook_debug_log = 0;
static int hook_iopmask = 0;

/* =====================================================================
 * 轻量级配置热重载引擎
 * ===================================================================== */
static void get_uci_val(const char *content, const char *key, char *out, size_t max_size) {
    char search[64];
    snprintf(search, sizeof(search), "option %s '", key);
    const char *p = strstr(content, search);
    if (p) {
        p += strlen(search);
        const char *end = strchr(p, '\'');
        if (end) {
            int i = 0, j = 0;
            while (p + i < end && j < (int)max_size) {
                if (p[i] == '\\' && p[i+1] == '0') {
                    out[j++] = '\0'; i += 2;
                } else {
                    out[j++] = p[i++];
                }
            }
        }
    }
}

static void reload_spoof_config() {
    int fd = open("/etc/config/gpon", O_RDONLY);
    if (fd < 0) return;
    char buf[4096] = {0};
    read(fd, buf, sizeof(buf) - 1);
    close(fd);

    char mib_cust[16] = {0}, mod_omcid_str[16] = {0}, mock_mibs_str[256] = {0}, hook_debug_str[16] = {0}, iopmask_str[16] = {0};
    get_uci_val(buf, "mib_customized", mib_cust, sizeof(mib_cust));
    get_uci_val(buf, "mod_omcid", mod_omcid_str, sizeof(mod_omcid_str));
    get_uci_val(buf, "mock_mibs", mock_mibs_str, sizeof(mock_mibs_str));
    get_uci_val(buf, "hook_debug", hook_debug_str, sizeof(hook_debug_str));
    get_uci_val(buf, "iopmask", iopmask_str, sizeof(iopmask_str));

    memset(hook_vendor_id, 0, sizeof(hook_vendor_id));
    memset(hook_equipment_id, 0, sizeof(hook_equipment_id));
    memset(hook_ont_version, 0, sizeof(hook_ont_version));
    memset(hook_omcid_version, 0, sizeof(hook_omcid_version));

    hook_mib_customized = (strcmp(mib_cust, "1") == 0);
    if (hook_mib_customized) {
        get_uci_val(buf, "vendor_id", hook_vendor_id, 4);
        get_uci_val(buf, "equipment_id", hook_equipment_id, 20);
        get_uci_val(buf, "ont_version", hook_ont_version, 14);
    }

    hook_mod_omcid = (strcmp(mod_omcid_str, "1") == 0);
    if (hook_mod_omcid) {
        get_uci_val(buf, "omcid_version", hook_omcid_version, 14);
    }

    hook_debug_log = (strcmp(hook_debug_str, "1") == 0);
    hook_iopmask = (strcmp(iopmask_str, "1") == 0);

    hook_mock_mib_count = 0;
    char *p = mock_mibs_str;
    while (*p && hook_mock_mib_count < 64) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        hook_mock_mibs[hook_mock_mib_count++] = (uint16_t)atoi(p);
        while (*p && *p != ' ' && *p != '\t') p++;
    }
}

static void check_and_reload_config() {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    static time_t last_check_time = 0;

    if (now.tv_sec - last_check_time < 2) return;
    last_check_time = now.tv_sec;

    static time_t last_mtime = 0;
    struct stat st;
    if (stat("/etc/config/gpon", &st) == 0) {
        if (st.st_mtime != last_mtime) {
            last_mtime = st.st_mtime;
            reload_spoof_config();
        }
    }
}

static void log_hex_packet(const char *prefix, uint8_t *packet) {
    if (!hook_debug_log) return;
    FILE *fp = fopen("/tmp/hook_omci_hex_rx.log", "a");
    if (fp) {
        fprintf(fp, "%s ", prefix);
        for (int i = 0; i < 48; i++) {
            fprintf(fp, "%02x ", packet[i]);
        }
        fprintf(fp, "\n");
        fclose(fp);
    }
}

static void trigger_vlan_injector(const char *olt_hex) {
    pid_t pid = fork();
    if (pid < 0) return;
    if (pid == 0) {
        pid_t pid2 = fork();
        if (pid2 == 0) {
            execl("/opt/lantiq/bin/vlan_injector", "vlan_injector", "--type", olt_hex, (char *)NULL);
            _exit(1);
        }
        _exit(0);
    }
    waitpid(pid, NULL, 0);
}

static void extract_special_config(uint8_t action, uint16_t class_id, uint16_t inst_id, const uint8_t *payload) {
    // 监听 MIB Reset
    if (class_id == 2 && action == 15) {
        vlan_config_fired = 0;

        // 【新增】：每次收到 MIB Reset，写入当前操作系统的单调时钟秒数
        FILE *f_reset = fopen("/tmp/last_mib_reset", "w");
        if (f_reset) {
            struct timespec ts;
            clock_gettime(CLOCK_MONOTONIC, &ts);
            fprintf(f_reset, "%ld", ts.tv_sec);
            fclose(f_reset);
        }
        return;
    }

    // 拦截 OLT Vendor ID (Class 131)
    if (class_id == 131 && action == 8) {
        uint16_t attr_mask = (payload[0] << 8) | payload[1];
        if (attr_mask & 0x8000) {
            char hex_str[9];
            snprintf(hex_str, sizeof(hex_str), "%02x%02x%02x%02x",
                     payload[2], payload[3], payload[4], payload[5]);

            // ========================================================
            // 【新增】：将截获的 OLT Type 持久化写入 /tmp，供 ucitrack 调用
            // ========================================================
            FILE *fp = fopen("/tmp/hook_olt_type", "w");
            if (fp) {
                fprintf(fp, "%s", hex_str);
                fclose(fp);
            }

            if (hook_iopmask && !vlan_config_fired) {
                vlan_config_fired = 1;
                trigger_vlan_injector(hex_str);
            }
        }
    }
}

static int is_mocked_mib(uint16_t class_id) {
    for (int i = 0; i < hook_mock_mib_count; i++) {
        if (class_id == hook_mock_mibs[i]) return 1;
    }
    if (class_id == 292 || class_id == 334 || class_id == 65529 || class_id == 347 || class_id == 373 || class_id == 350) return 1;
    if (class_id == 309 || class_id == 310 || class_id == 311 || class_id == 281) return 1;
    return 0;
}

struct VirtualAttr {
    uint16_t mask;
    uint8_t length;
    const uint8_t *data;
};

static void build_get_response(uint16_t req_mask, uint8_t *payload, struct VirtualAttr *attrs, int attr_count) {
    int offset = 3;
    uint16_t resp_mask = 0;

    for (int i = 0; i < attr_count; i++) {
        if (req_mask & attrs[i].mask) {
            if (offset + attrs[i].length > 32) break;
            memcpy(&payload[offset], attrs[i].data, attrs[i].length);
            offset += attrs[i].length;
            resp_mask |= attrs[i].mask;
        }
    }

    payload[1] = (resp_mask >> 8) & 0xFF;
    payload[2] = resp_mask & 0xFF;
}

static void spoof_uplink_mib(uint8_t action, uint16_t class_id, uint16_t inst_id, uint8_t *payload) {
    if (hook_mib_customized) {
        if (class_id == 256) {
            uint16_t attr_mask = (payload[0] << 8) | payload[1];
            int offset = 2;
            if (attr_mask & 0x8000) {
                if (hook_vendor_id[0]) memcpy(&payload[offset], hook_vendor_id, 4);
                offset += 4;
            }
            if (attr_mask & 0x4000) {
                if (hook_ont_version[0]) memcpy(&payload[offset], hook_ont_version, 14);
                offset += 14;
            }
        }
        else if (class_id == 257) {
            uint16_t attr_mask = (payload[0] << 8) | payload[1];
            if (attr_mask & 0x8000) {
                if (hook_equipment_id[0]) memcpy(&payload[2], hook_equipment_id, 20);
            }
        }
    }

    if (hook_mod_omcid && class_id == 7) {
        uint16_t attr_mask = (payload[0] << 8) | payload[1];
        if (attr_mask & 0x8000) {
            if (hook_omcid_version[0]) memcpy(&payload[2], hook_omcid_version, 14);
        }
    }

    if (is_mocked_mib(class_id)) {
        if (payload[0] != 0x00 && payload[0] != 0x06) {
            payload[0] = 0x00;

            if (action == 9) {
                uint16_t req_mask = (payload[1] << 8) | payload[2];

                if (class_id == 65529) {
                    struct VirtualAttr ctc_attrs[] = {
                        { 0x8000, 4, (uint8_t *)"CTC\0" },
                        { 0x4000, 1, (uint8_t *)"\x00" },
                        { 0x2000, 1, (uint8_t *)"\x00" },
                        { 0x1000, 1, (uint8_t *)"\x00" }
                    };
                    build_get_response(req_mask, payload, ctc_attrs, 4);
                } else if (class_id == 347) {
                    struct VirtualAttr ipv6_attrs[] = {
                        { 0x8000, 1, (uint8_t *)"\x00" },
                        { 0x4000, 2, (uint8_t *)"\x00\x00" },
                        { 0x2000, 16,(uint8_t *)"\xfe\x80\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x01" },
                        { 0x1000, 16,(uint8_t *)"\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00" }
                    };
                    build_get_response(req_mask, payload, ipv6_attrs, 4);
                } else if (class_id == 373) {
                    struct VirtualAttr ip373_attrs[] = {
                        { 0x8000, 1, (uint8_t *)"\x00" },
                        { 0x4000, 2, (uint8_t *)"\x00\x00" }
                    };
                    build_get_response(req_mask, payload, ip373_attrs, 2);
                } else if (class_id == 334) {
                    struct VirtualAttr sec_attrs[] = {
                        { 0x8000, 16,(uint8_t *)"\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00" },
                        { 0x4000, 1, (uint8_t *)"\x00" }
                    };
                    build_get_response(req_mask, payload, sec_attrs, 2);
                } else {
                    memset(&payload[3], 0, 29);
                }
            }
        }
    }
}

static void process_omci_packet(uint8_t *packet) {
    check_and_reload_config();

    uint8_t mt = packet[2];
    uint16_t class_id = (packet[4] << 8) | packet[5];
    uint16_t inst_id = (packet[6] << 8) | packet[7];
    uint8_t *payload = packet + 8;

    uint8_t action = mt & 0x1F;
    uint8_t ak = (mt & 0x20) >> 5;
    uint8_t ar = (mt & 0x40) >> 6;

    if (ar == 1) {
        log_hex_packet("[RX | OLT -> ONU]", packet);
        extract_special_config(action, class_id, inst_id, payload);
    }
    else if (ak == 1) {
        spoof_uplink_mib(action, class_id, inst_id, payload);
    }
}

static void scan_and_tamper(void *dest, size_t count) {
    if (count < 44 || count > 2048) return;
    uint8_t *buf = (uint8_t *)dest;
    for (int i = 0; i <= count - 44; i++) {
        if (buf[i+3] == 0x0A) process_omci_packet(buf + i);
    }
}

// 劫持区
typedef void* (*memcpy_chk_fn)(void *dest, size_t destsz, const void *src, size_t count);
static memcpy_chk_fn real_memcpy_s_chk = NULL;

void *_memcpy_s_chk(void *dest, size_t destsz, const void *src, size_t count) {
    if (!real_memcpy_s_chk) real_memcpy_s_chk = (memcpy_chk_fn)dlsym(RTLD_NEXT, "_memcpy_s_chk");
    void *ret = real_memcpy_s_chk ? real_memcpy_s_chk(dest, destsz, src, count) : dest;
    if (!in_hook && dest != NULL && count >= 44) { in_hook = 1; scan_and_tamper(dest, count); in_hook = 0; }
    return ret;
}

typedef void* (*memmove_fn)(void *dest, const void *src, size_t n);
static memmove_fn real_memmove = NULL;

void *memmove(void *dest, const void *src, size_t n) {
    if (!real_memmove) real_memmove = (memmove_fn)dlsym(RTLD_NEXT, "memmove");
    void *ret = real_memmove ? real_memmove(dest, src, n) : dest;
    if (!in_hook && dest != NULL && n >= 44) { in_hook = 1; scan_and_tamper(dest, n); in_hook = 0; }
    return ret;
}

typedef void* (*memcpy_fn)(void *dest, const void *src, size_t n);
static memcpy_fn real_memcpy = NULL;

void *memcpy(void *dest, const void *src, size_t n) {
    if (!real_memcpy) real_memcpy = (memcpy_fn)dlsym(RTLD_NEXT, "memcpy");
    void *ret = real_memcpy ? real_memcpy(dest, src, n) : dest;
    if (hook_debug_log && !in_hook && src != NULL && n >= 48 && n <= 128) {
        uint8_t *p = (uint8_t *)src;

        // 2. 遍历缓冲区，寻找 OMCI 帧头特征 (Device ID == 0x0A)
        // 任何 OMCI 报文的第 4 个字节(索引 3)必然是 0x0A
        // 考虑到 Lantiq 的头部，我们扫描前 32 字节寻找 0x0A
        for (int k = 0; k < 32; k++) {
            if (p[k] == 0x0A && (k + 48) <= n) {
                in_hook = 1;
                FILE *fp = fopen("/tmp/hook_omci_hex_tx.log", "a");
                if (fp) {
                    fprintf(fp, "[TX | ONU -> OLT (Found at offset %d)] ", k);
                    for(int i = 0; i < 48; i++) fprintf(fp, "%02x ", p[k + i]);
                    fprintf(fp, "\n");
                    fclose(fp);
                }
                in_hook = 0;
                break; // 找到一个帧就跳出，防止重复记录
            }
        }
    }
    if (!in_hook && dest != NULL && n >= 44) { in_hook = 1; scan_and_tamper(dest, n); in_hook = 0; }
    return ret;
}

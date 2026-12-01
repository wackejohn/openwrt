/*
 * vlan_injector.c - 纯净版 VLAN 规则单次注入器 (由 Hook 事件触发)
 * 集成: 内部硬编码 me171 模板 + 全自动 VEIP/PPTP 智能切换
 * 修复: 精准 VEIP 257 实例映射 + Association Type 0 网桥强绑定
 * Platform: OpenWrt Lantiq / uClibc
 * Dependencies: shell_str.h, shell_str.c
 */

#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#define _BSD_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <ctype.h>
#include <sys/file.h>
#include "shell_str.h"

#define ONU            "/opt/lantiq/bin/onu"
#define OMCI           "/opt/lantiq/bin/omci_pipe"
#define OMCI_SIMULATE  "/opt/lantiq/bin/omci_simulate_sh"
#define GTOP           "/opt/lantiq/bin/gtop"

/* ---------- 全局状态配置 ---------- */
static char uvlan[64];
static char mtvlan[64];
static char tvlan[256];
static char mvlan[64];
static char mvlansource[64];
static char igmpversion[32];
static char forcemerule[32];
static char forceme309[32];
static char forceuvlan[32];
char vlandebug[32];

static char olt_type[32];
static int pptp_uni_bridge = 0;
static int me171 = -1;
static int me309 = -1;

/* VEIP 切换配置 */
static char lan_mode[32];
static int is_veip = 0;
static int target_tp_type = 1;
static int target_tp_inst = 257;

// 缓冲区
static char cmd_buf[SHELL_CMD_BUF];
static char line_buf[SHELL_LINE_MAX];
static char small_buf[128];
static int logflag = 0;

static void logger_vlan(const char *msg) {
    if (logflag >= 5) return;
    char log_cmd[SHELL_CMD_BUF];
    snprintf(log_cmd, sizeof(log_cmd), "logger -t \"[vlan_injector]\" \"%s\"", msg);
    system(log_cmd);
}

/* ==========================================================================
 * 动态防抖等待：等待 OLT MIB 下发风暴彻底平息
 * ========================================================================== */
static int wait_for_mib_reset(void) {
    if (shell_is_enabled(vlandebug)) {
        logger_vlan("Waiting for MIB reset complete (15s)...");
    }

    long last_reset_time = 0;
    int stable_seconds = 15;  // 倒计时冷却时间：连续 15 秒没有新的 MIB Reset 才算安全
    int max_total_wait = 120; // 兜底：最多等 120 秒，防止永久卡死

    while (max_total_wait > 0) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        long current_time = ts.tv_sec;

        // 读取最新的 MIB Reset 时间
        FILE *f_reset = fopen("/tmp/last_mib_reset", "r");
        if (f_reset) {
            if (fscanf(f_reset, "%ld", &last_reset_time) != 1) {
                last_reset_time = 0;
            }
            fclose(f_reset);
        }

        if (last_reset_time > 0) {
            long elapsed = current_time - last_reset_time;
            if (elapsed >= stable_seconds) {
                if (shell_is_enabled(vlandebug)) {
                    char msg[128];
                    snprintf(msg, sizeof(msg), "MIB reset completed! Last reset was %ld seconds ago. Proceeding...", elapsed);
                    logger_vlan(msg);
                }
                return 1; // 风暴彻底结束，安全放行！
            }
        }

        // 还在冷却期内，或者还没检测到首次 MIB Reset，继续等待
        sleep(2);
        max_total_wait -= 2;
    }

    if (shell_is_enabled(vlandebug)) {
        logger_vlan("Timeout waiting for MIB reset. Aborting.");
    }
    return 0; // 超时退出
}

/* ==========================================================================
 * 纯 C 内存字符串替换引擎 (彻底替代 sed 命令)
 * ========================================================================== */
static void memory_replace_str(char *target, const char *needle, const char *replacement) {
    char buffer[1024] = {0};
    char *insert_point = &buffer[0];
    const char *tmp = target;
    size_t needle_len = strlen(needle);
    size_t repl_len = strlen(replacement);

    while (1) {
        const char *p = strstr(tmp, needle);
        if (p == NULL) {
            strcpy(insert_point, tmp);
            break;
        }
        memcpy(insert_point, tmp, p - tmp);
        insert_point += p - tmp;
        memcpy(insert_point, replacement, repl_len);
        insert_point += repl_len;
        tmp = p + needle_len;
    }
    strcpy(target, buffer);
}

/* ==========================================================================
 * VEIP vs PPTP 目标探测与初始化
 * ========================================================================== */
static void setup_target_tp(void) {
    if (is_veip) {
        int veip_inst = -1;
        FILE *f_veip = popen(OMCI " md", "r");
        if (f_veip) {
            char line[SHELL_LINE_MAX];
            while (fgets(line, sizeof(line), f_veip)) {
                // 【核心修复1】: Lantiq 里的名称是 "Virtual Eth i/f point"，不是 "Virtual Ethernet"！
                if (strstr(line, " 329 ") || strstr(line, "VEIP") || strstr(line, "Virtual Eth")) {
                    shell_md_instance(line, small_buf, sizeof(small_buf));
                    shell_trim(small_buf);
                    if (small_buf[0]) {
                        veip_inst = (int)strtol(small_buf, NULL, 0);
                        break;
                    }
                }
            }
            pclose(f_veip);
        }
        if (veip_inst <= 0) {
            if (shell_is_enabled(vlandebug)) logger_vlan("VEIP specified but not found in MIB. Creating VEIP ME 329 Inst 257...");
            snprintf(cmd_buf, sizeof(cmd_buf), "%s mec 329 257 1 1 0", OMCI);
            shell_run_cmd_no_capture(cmd_buf);
            veip_inst = 257;
            sleep(1);
        }
        target_tp_type = 11; // 0x0B (VEIP的桥接端口类型)
        target_tp_inst = veip_inst;

        if (shell_is_enabled(vlandebug)) {
            snprintf(line_buf, sizeof(line_buf), "Target TP resolved to VEIP (Type 11, Inst: %d)", target_tp_inst);
            logger_vlan(line_buf);
        }
    } else {
        int uni_inst = -1;
        FILE *f_uni = popen(OMCI " md", "r");
        if (f_uni) {
            char line[SHELL_LINE_MAX];
            while (fgets(line, sizeof(line), f_uni)) {
                if (strstr(line, "PPTP Ethernet UNI")) {
                    shell_md_instance(line, small_buf, sizeof(small_buf));
                    shell_trim(small_buf);
                    if (small_buf[0]) {
                        uni_inst = (int)strtol(small_buf, NULL, 0);
                        break;
                    }
                }
            }
            pclose(f_uni);
        }
        target_tp_type = 1; // 0x01 (PPTP的桥接端口类型)
        target_tp_inst = (uni_inst > 0) ? uni_inst : 257;

        if (shell_is_enabled(vlandebug)) {
            snprintf(line_buf, sizeof(line_buf), "Target TP resolved to PPTP (Type 1, Inst: %d)", target_tp_inst);
            logger_vlan(line_buf);
        }
    }
}

/* ==========================================================================
 * 辅助获取 ME 171 真实实例的函数
 * ========================================================================== */
static int get_me171_instance(void) {
    int instance = -1;
    FILE *fp = popen(OMCI " md", "r");
    if (fp) {
        char line[SHELL_LINE_MAX];
        while (fgets(line, sizeof(line), fp)) {
            if (strstr(line, "Extended VLAN conf data")) {
                shell_md_instance(line, small_buf, sizeof(small_buf));
                shell_trim(small_buf);
                if (small_buf[0]) {
                    instance = (int)strtol(small_buf, NULL, 0);
                    break;
                }
            }
        }
        pclose(fp);
    }
    return instance;
}

/* ==========================================================================
 * 核心：VLAN 规则处理函数
 * ========================================================================== */

static void mecounter_fn(void) {
    snprintf(cmd_buf, sizeof(cmd_buf), "%s meadg 2 0 1", OMCI);
    shell_run_cmd(cmd_buf, cmd_buf, sizeof(cmd_buf));
    shell_line_n(cmd_buf, 1, line_buf, sizeof(line_buf));
    shell_meadg_attr(line_buf, small_buf, sizeof(small_buf));
    shell_remove_whitespace(small_buf);

    long current_1 = shell_hex_to_long(small_buf);
    if (current_1 < 0) return;

    unsigned long current_4 = (current_1 >= 3) ? (current_1 - 3) : 0;
    snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 2 0 1 %02x", OMCI, (unsigned int)current_4);
    shell_run_cmd_no_capture(cmd_buf);

    if (shell_is_enabled(vlandebug)) {
        snprintf(line_buf, sizeof(line_buf), "meconunter: %02x .", (unsigned int)current_4);
        logger_vlan(line_buf);
    }
}

static void write_me171_rule(int instance, const char *rule_hex)
{
    if (instance < 0) return;
    snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 171 %d 6 %s", OMCI, instance, rule_hex);
    shell_run_cmd_no_capture(cmd_buf);
}

/* ==========================================================================
 * 核心升级：基于完美截取法，增强动态关联目标 (完美打通 VEIP)
 * ========================================================================== */
static void me171create_fn(int createflag) {
    me171 = get_me171_instance();

    // 【核心修复2】：动态判定关联！
    // ZTE 等 OLT 环境中，ME171 不应该绑定网桥，而是直接绑定底层的物理口 (VEIP/PPTP)
    int new_me171_inst = target_tp_inst; // 统一用物理口实例 257
    int assoc_type = is_veip ? 0x0A : 0x02; // VEIP(10), PPTP(2)
    int assoc_ptr = target_tp_inst;

    if (createflag == 1 && me171 < 0) {
        char src[32] = {0};
        char dst[32] = {0};
        char src_assoc[64] = {0};
        char dst_assoc[64] = {0};

        // ME171 创建时，实例 ID 同步为物理口的 ID
        snprintf(dst, sizeof(dst), "ab %02x %02x", (new_me171_inst >> 8) & 0xFF, new_me171_inst & 0xFF);

        const char *me171_template[] = {
            "rx|b3dd|44|0a|00ab|0001|00|b3 dd 44 0a 00 ab 00 01 02 01 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 28 44 e3 08 b0 00 00 00 00 ",
            "rx|b3de|48|0a|00ab|0001|00|b3 de 48 0a 00 ab 00 01 38 00 81 00 81 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 28 25 9a 25 58 00 00 00 00 ",
            "rx|b3df|48|0a|00ab|0001|00|b3 df 48 0a 00 ab 00 01 04 00 f8 00 00 00 f8 00 00 00 c0 0f 00 00 00 0f 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 28 f3 9a bb bf 00 00 00 00 "
        };

        char line_tmp[512];
        strncpy(line_tmp, me171_template[0], 511);

        // 核心传承：使用精确截取法获取 "ab 00 01"
        shell_substr(line_tmp, 43, 50, src, sizeof(src));

        // 提取出来的 src (ab 00 01)，组合原模板里硬编码的 (02 01 01) 一并连根拔起
        snprintf(src_assoc, sizeof(src_assoc), "%s 02 01 01", src);
        snprintf(dst_assoc, sizeof(dst_assoc), "%s %02x %02x %02x", dst, assoc_type, (assoc_ptr >> 8) & 0xFF, assoc_ptr & 0xFF);

        FILE *f_tmp = fopen("/tmp/me171_run", "w");
        if (f_tmp) {
            for (int i = 0; i < 3; i++) {
                char rline[512]; 
                strcpy(rline, me171_template[i]);

                // 第一行 (Create) 同时修复 实例 ID 和 关联指针 (长串优先匹配)
                if (i == 0 && src_assoc[0]) {
                    memory_replace_str(rline, src_assoc, dst_assoc);
                }
                // 其他所有行 (Set) 安全替换 实例 ID
                if (src[0]) {
                    memory_replace_str(rline, src, dst);
                }

                fprintf(f_tmp, "%s\n", rline);
            }
            fclose(f_tmp);
            snprintf(cmd_buf, sizeof(cmd_buf), "%s /tmp/me171_run", OMCI_SIMULATE);
            shell_run_cmd_no_capture(cmd_buf);
        }

        sleep(1);
        mecounter_fn();

        me171 = get_me171_instance();
        if (me171 < 0) me171 = new_me171_inst; // 兜底

        if (shell_is_enabled(vlandebug)) {
            snprintf(line_buf, sizeof(line_buf), "ME171 created via internal template! Real ID=%d, Mode=%s", me171, is_veip ? "VEIP" : "PPTP");
            logger_vlan(line_buf);
        }
    }

    // 【夺舍机制】：强制修改已有 ME 171 的关联类型与指针 (解决 OLT 强行下发绑错网口的问题)
    if (me171 > 0) {
        snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 171 %d 1 %02x", OMCI, me171, assoc_type);
        shell_run_cmd_no_capture(cmd_buf);
        snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 171 %d 7 %04x", OMCI, me171, assoc_ptr);
        shell_run_cmd_no_capture(cmd_buf);
        
        if (shell_is_enabled(vlandebug)) {
            snprintf(line_buf, sizeof(line_buf), "ME171 (Inst %d) hijacked to Type 0x%02X, Ptr %d", me171, assoc_type, assoc_ptr);
            logger_vlan(line_buf);
        }
    }
}

static int me171_rule_extract(const char *omci_cmd, const char *path)
{
    FILE *fout = fopen(path, "w");
    if (!fout) return 0;

    FILE *fin = popen(omci_cmd, "r");
    if (!fin) {
        fclose(fout);
        return 0;
    }

    const char *excl1 = "0xf8 0x00 0x00 0x00 0xe8";
    const char *excl2 = "0xe8 0x00 0x00 0x00 0xe8";
    const char *start_mark = " 5 RX frame VLAN table";
    const char *end_mark   = " 6 Associated ME ptr";

    int in_section = 0;
    int count = 0;
    char line[SHELL_LINE_MAX];

    while (fgets(line, sizeof(line), fin)) {
        if (strstr(line, start_mark)) in_section = 1;
        if (in_section && strstr(line, end_mark)) in_section = 0;

        if (in_section && strlen(line) > 10 && strstr(line, "0x")) {
            if (strstr(line, excl1) || strstr(line, excl2))
                continue;

            char out_line[SHELL_LINE_MAX];
            size_t j = 0;
            char *r = line;
            while (*r && j < sizeof(out_line) - 1) {
                if (r[0] == '0' && (r[1] == 'x' || r[1] == 'X')) {
                    r += 2;
                    continue;
                }
                if (*r != ' ' && *r != '\t' && *r != '\r' && *r != '\n') {
                    out_line[j++] = *r;
                }
                r++;
            }
            out_line[j] = '\0';

            char spaced_line[SHELL_LINE_MAX];
            size_t k = 0, m = 0;
            while (out_line[k] && out_line[k+1] && m < sizeof(spaced_line) - 3) {
                if (k > 0) spaced_line[m++] = ' ';
                spaced_line[m++] = out_line[k++];
                spaced_line[m++] = out_line[k++];
            }
            spaced_line[m] = '\0';

            if (spaced_line[0]) {
                fprintf(fout, "%s\n", spaced_line);
                count++;
            }
        }
    }
    pclose(fin);
    fclose(fout);
    return count;
}

static void me171rulecheck_fn(void)
{
    int sing_match = 0;
    int double_match = 0;

    snprintf(cmd_buf, sizeof(cmd_buf), "%s meg 171 %d", OMCI, me171);

    FILE *fp = popen(cmd_buf, "r");
    if (fp) {
        char line[SHELL_LINE_MAX];
        char last_sing[SHELL_LINE_MAX] = {0};
        char last_double[SHELL_LINE_MAX] = {0};

        while (fgets(line, sizeof(line), fp)) {
            char clean[SHELL_LINE_MAX];
            size_t j = 0;
            for (size_t k = 0; line[k]; k++) {
                if (!isspace(line[k])) clean[j++] = line[k];
            }
            clean[j] = '\0';

            if (strstr(line, "0xf8 0x00 0x00 0x00 0xe8")) {
                strcpy(last_sing, clean);
            }
            if (strstr(line, "0xe8 0x00 0x00 0x00 0xe8")) {
                strcpy(last_double, clean);
            }
        }
        pclose(fp);

        if (strcmp(last_sing, "0xf80x000x000x000xe80x000x000x000x000x0f0x000x000x000x0f0x000x00") == 0)
            sing_match = 1;
        if (strcmp(last_double, "0xe80x000x000x000xe80x000x000x000x000x0f0x000x000x000x0f0x000x00") == 0)
            double_match = 1;
    }

    me171_rule_extract(cmd_buf, "/tmp/me171_rule");

    if (!sing_match || !double_match || shell_is_enabled(forcemerule)) {
        if (shell_is_enabled(vlandebug))
            logger_vlan("default rule not match or forcemerule enabled, creating ...");

        write_me171_rule(me171, "f8 00 00 00 e8 00 00 00 00 0f 00 00 00 0f 00 00");
        write_me171_rule(me171, "e8 00 00 00 e8 00 00 00 00 0f 00 00 00 0f 00 00");

        FILE *fr = fopen("/tmp/me171_rule", "r");
        if (fr) {
            char *rules[32];
            int r_count = 0;
            char line[SHELL_LINE_MAX];
            while (fgets(line, sizeof(line), fr) && r_count < 32) {
                shell_trim(line);
                if (line[0]) {
                    rules[r_count++] = strdup(line);
                }
            }
            fclose(fr);

            for (int i = r_count - 1; i >= 0; i--) {
                write_me171_rule(me171, rules[i]);
                free(rules[i]);
            }
        }
    }
}

static void me47pptpunibridge_fn(void) {
    setup_target_tp();

    char str_tptype[8], str_tpptr[8];
    snprintf(str_tptype, sizeof(str_tptype), "%02x", target_tp_type);
    snprintf(str_tpptr, sizeof(str_tpptr), "%04x", target_tp_inst);

    static char md_buf2[SHELL_CMD_BUF];
    int found_target_id = -1;

    snprintf(cmd_buf, sizeof(cmd_buf), "%s meadg 45 1 1", OMCI);
    shell_run_cmd(cmd_buf, line_buf, sizeof(line_buf));
    shell_line_n(cmd_buf, 1, line_buf, sizeof(line_buf));
    shell_meadg_attr(line_buf, small_buf, sizeof(small_buf));
    shell_remove_whitespace(small_buf);

    char spanning_tree[64];
    strncpy(spanning_tree, small_buf, sizeof(spanning_tree) - 1);
    spanning_tree[sizeof(spanning_tree)-1] = '\0';

    snprintf(cmd_buf, sizeof(cmd_buf), "%s md", OMCI);
    shell_run_cmd(cmd_buf, md_buf2, sizeof(md_buf2));

    const char *p = md_buf2;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (len >= sizeof(line_buf)) len = sizeof(line_buf) - 1;
        memcpy(line_buf, p, len);
        line_buf[len] = '\0';

        if (strstr(line_buf, "Bridge port config data")) {
            shell_md_instance(line_buf, small_buf, sizeof(small_buf));
            shell_trim(small_buf);
            if (!small_buf[0]) { if (!eol) break; p = eol + 1; continue; }

            int i = atoi(small_buf);
            
            snprintf(cmd_buf, sizeof(cmd_buf), "%s meadg 47 %d 3", OMCI, i);
            shell_run_cmd(cmd_buf, cmd_buf, sizeof(cmd_buf));
            shell_line_n(cmd_buf, 1, line_buf, sizeof(line_buf));
            shell_meadg_attr(line_buf, small_buf, sizeof(small_buf));
            shell_remove_whitespace(small_buf);

            char me47_tptype[8];
            strncpy(me47_tptype, small_buf, 7); me47_tptype[7] = '\0';

            snprintf(cmd_buf, sizeof(cmd_buf), "%s meadg 47 %d 4", OMCI, i);
            shell_run_cmd(cmd_buf, cmd_buf, sizeof(cmd_buf));
            shell_line_n(cmd_buf, 1, line_buf, sizeof(line_buf));
            shell_meadg_attr(line_buf, small_buf, sizeof(small_buf));
            shell_remove_whitespace(small_buf);

            char me47_tpptr[8];
            strncpy(me47_tpptr, small_buf, 7); me47_tpptr[7] = '\0';

            // 判断是否精确匹配
            if (strcmp(me47_tptype, str_tptype) == 0 && strcmp(me47_tpptr, str_tpptr) == 0) {
                found_target_id = i;
            } 
            // 【核心修复3】：强力夺舍！如果 OLT 建了其他的网桥接口指向物理口 (PPTP/VEIP)，直接篡改抢过来！
            else if (strcmp(me47_tptype, "01") == 0 || strcmp(me47_tptype, "0b") == 0) {
                if (found_target_id == -1) found_target_id = i;
            }
        }
        if (!eol) break;
        p = eol + 1;
    }

    if (found_target_id != -1) {
        if (shell_is_enabled(vlandebug)) {
            snprintf(line_buf, sizeof(line_buf), "bridge port: %d existed, hijacking to Target TP.", found_target_id);
            logger_vlan(line_buf);
        }
        pptp_uni_bridge = found_target_id;
        snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 47 %d 3 %02x", OMCI, found_target_id, target_tp_type);
        shell_run_cmd_no_capture(cmd_buf);
        snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 47 %d 4 %02x %02x", OMCI, found_target_id, (target_tp_inst >> 8) & 0xFF, target_tp_inst & 0xFF);
        shell_run_cmd_no_capture(cmd_buf);
        snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 47 %d 7 %s", OMCI, found_target_id, spanning_tree);
        shell_run_cmd_no_capture(cmd_buf);
        return;
    }

    if (shell_is_enabled(vlandebug)) logger_vlan("target bridge port not found, creating it...");

    snprintf(cmd_buf, sizeof(cmd_buf), "%s med 47 1", OMCI);
    shell_run_cmd_no_capture(cmd_buf);

    char st2[8];
    shell_substr(spanning_tree, 2, 3, st2, sizeof(st2));
    if (!st2[0]) strcpy(st2, "00");

    snprintf(cmd_buf, sizeof(cmd_buf), "%s mec 47 1 1 1 %d %d 0 1 %s 1 1", OMCI, target_tp_type, target_tp_inst, st2);
    shell_run_cmd_no_capture(cmd_buf);
    pptp_uni_bridge = 1;
}

static void tptypealcl_fn(void) {
    setup_target_tp();

    char str_tptype[8], str_tpptr[8];
    snprintf(str_tptype, sizeof(str_tptype), "%02x", target_tp_type);
    snprintf(str_tpptr, sizeof(str_tpptr), "%04x", target_tp_inst);

    snprintf(cmd_buf, sizeof(cmd_buf), "%s md", OMCI);
    shell_run_cmd(cmd_buf, cmd_buf, sizeof(cmd_buf));
    snprintf(line_buf, sizeof(line_buf), "%s meadg 45 1 1", OMCI);
    shell_run_cmd(line_buf, line_buf, sizeof(line_buf));
    shell_line_n(line_buf, 1, line_buf, sizeof(line_buf));
    shell_meadg_attr(line_buf, small_buf, sizeof(small_buf));
    shell_remove_whitespace(small_buf);

    char spanning_tree[64];
    strncpy(spanning_tree, small_buf, sizeof(spanning_tree) - 1);
    spanning_tree[sizeof(spanning_tree)-1] = '\0';

    snprintf(cmd_buf, sizeof(cmd_buf), "%s md", OMCI);
    shell_run_cmd(cmd_buf, cmd_buf, sizeof(cmd_buf));
    const char *p = cmd_buf;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (len >= sizeof(line_buf)) len = sizeof(line_buf) - 1;
        memcpy(line_buf, p, len);
        line_buf[len] = '\0';
        if (strstr(line_buf, "Bridge port config data")) {
            shell_md_instance(line_buf, small_buf, sizeof(small_buf));
            int i = atoi(small_buf);
            snprintf(cmd_buf, sizeof(cmd_buf), "%s meadg 47 %d 3", OMCI, i);
            shell_run_cmd(cmd_buf, cmd_buf, sizeof(cmd_buf));
            shell_line_n(cmd_buf, 1, line_buf, sizeof(line_buf));
            shell_meadg_attr(line_buf, small_buf, sizeof(small_buf));
            shell_remove_whitespace(small_buf);

            char me47_tptype[8], me47_tpptr[8];
            strncpy(me47_tptype, small_buf, 7); me47_tptype[7] = '\0';

            snprintf(cmd_buf, sizeof(cmd_buf), "%s meadg 47 %d 4", OMCI, i);
            shell_run_cmd(cmd_buf, cmd_buf, sizeof(cmd_buf));
            shell_line_n(cmd_buf, 1, line_buf, sizeof(line_buf));
            shell_meadg_attr(line_buf, small_buf, sizeof(small_buf));
            strncpy(me47_tpptr, small_buf, 7); me47_tpptr[7] = '\0';

            if (strcmp(me47_tptype, str_tptype) == 0 && strcmp(me47_tpptr, str_tpptr) == 0) {
                if (shell_is_enabled(vlandebug)) {
                    snprintf(line_buf, sizeof(line_buf), "ALCL: matched target bridge port %d existed.", i);
                    logger_vlan(line_buf);
                }
                if (shell_is_enabled(forcemerule)) {
                    snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 47 %d 3 %02x", OMCI, i, target_tp_type);
                    shell_run_cmd_no_capture(cmd_buf);
                    snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 47 %d 4 %02x %02x", OMCI, i, (target_tp_inst >> 8) & 0xFF, target_tp_inst & 0xFF);
                    shell_run_cmd_no_capture(cmd_buf);
                }
                snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 47 %d 7 %s", OMCI, i, spanning_tree);
                shell_run_cmd_no_capture(cmd_buf);
                pptp_uni_bridge = i;
                return;
            }
            
            if (strcmp(me47_tptype, "01") == 0 || strcmp(me47_tptype, "0b") == 0) {
                snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 47 %d 3 %02x", OMCI, i, target_tp_type);
                shell_run_cmd_no_capture(cmd_buf);
                snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 47 %d 4 %02x %02x", OMCI, i, (target_tp_inst >> 8) & 0xFF, target_tp_inst & 0xFF);
                shell_run_cmd_no_capture(cmd_buf);
                snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 47 %d 7 %s", OMCI, i, spanning_tree);
                shell_run_cmd_no_capture(cmd_buf);
                pptp_uni_bridge = i;
                return;
            }
        }
        if (!eol) break;
        p = eol + 1;
    }
}

static void me309create_fn(void)
{
    int me309line = 0;
    small_buf[0] = '\0';

    FILE *fp = popen(OMCI " md", "r");
    if (fp) {
        char line[SHELL_LINE_MAX];
        while (fgets(line, sizeof(line), fp)) {
            if (strstr(line, " 309 ") || strstr(line, "Multicast oper profile")) {
                if (me309line == 0) {
                    shell_md_instance(line, small_buf, sizeof(small_buf));
                    shell_trim(small_buf);
                }
                me309line++;
            }
        }
        pclose(fp);
    }

    if (!small_buf[0] || (shell_is_enabled(forceme309) && me309line != 2)) {
        if (shell_is_enabled(vlandebug))
            logger_vlan("creating me309 ...");
        int igmp = igmpversion[0] ? atoi(igmpversion) : 3;
        me309 = pptp_uni_bridge;
        snprintf(cmd_buf, sizeof(cmd_buf), "%s mec 309 %d %d 0 1 0 0 32", OMCI, me309, igmp);
        shell_run_cmd_no_capture(cmd_buf);
        snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 309 %d 10 02", OMCI, me309);
        shell_run_cmd_no_capture(cmd_buf);
        snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 309 %d 12 00 00 00 7d", OMCI, me309);
        shell_run_cmd_no_capture(cmd_buf);
        snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 309 %d 13 00 00 00 64", OMCI, me309);
        shell_run_cmd_no_capture(cmd_buf);
        snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 309 %d 15 01", OMCI, me309);
        shell_run_cmd_no_capture(cmd_buf);
        snprintf(cmd_buf, sizeof(cmd_buf), "%s mec 310 %d 0 %d 64 0 1", OMCI, me309, me309);
        shell_run_cmd_no_capture(cmd_buf);
        snprintf(cmd_buf, sizeof(cmd_buf), "%s mec 311 %d 0", OMCI, me309);
        shell_run_cmd_no_capture(cmd_buf);
        sleep(1);
    } else {
        if (shell_is_enabled(vlandebug))
            logger_vlan("me309 rule existed.");
        me309 = atoi(small_buf);
        int igmp = igmpversion[0] ? atoi(igmpversion) : 3;
        snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 309 %d 1 0%d", OMCI, me309, igmp);
        shell_run_cmd_no_capture(cmd_buf);
    }
}

static void uvlanset_fn(void) {
    char uvlan_last[64] = {0};
    shell_read_file_line_n("/tmp/uvlan_last", 1, uvlan_last, sizeof(uvlan_last));

    if (!uvlan[0]) {
        if (uvlan_last[0]) {
            if (shell_is_enabled(vlandebug)) logger_vlan("uvlan config removed, cleaning up...");
            if (me171 >= 0) {
                snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 171 %d 6 f8 00 00 00 f8 00 00 00 c0 0f 00 00 00 0f 00 00", OMCI, me171);
                shell_run_cmd_no_capture(cmd_buf);
            }
            unlink("/tmp/uvlan_last");
        }
        return;
    }

    int has_u = shell_contains_u(uvlan);
    int exact_u = shell_match_exact_u(uvlan);
    if (has_u && !exact_u) return;
    if (!has_u) {
        int uv = atoi(uvlan);
        if (uv > 4094 || uv < 0) return;
    }

    if (uvlan_last[0] && strcmp(uvlan, uvlan_last) != 0) {
        if (shell_is_enabled(vlandebug)) {
            snprintf(line_buf, sizeof(line_buf), "uvlan changed: %s -> %s", uvlan_last, uvlan);
            logger_vlan(line_buf);
        }
        shell_write_file("/tmp/uvlan_last", uvlan);
    } else if (!uvlan_last[0]) {
        shell_write_file("/tmp/uvlan_last", uvlan);
    }

    char match171[128];
    char word_grep[256];

    if (strcmp(uvlan, "u") == 0) {
        strcpy(match171, "f8 00 00 00 f8 00 00 00 00 0f 00 00 00 0f 00 00");
        strcpy(word_grep, "0xf8 0x00 0x00 0x00 0xf8 0x00 0x00 0x00 0x00 0x0f 0x00 0x00 0x00 0x0f 0x00 0x00");
    } else {
        int tmp171 = atoi(uvlan) * 8 + 4;
        snprintf(match171, sizeof(match171), "f8 00 00 00 f8 00 00 00 00 0f 80 00 00 00 %02x %02x",
                 (tmp171 >> 8) & 0xFF, tmp171 & 0xFF);
        snprintf(word_grep, sizeof(word_grep), "0xf8 0x00 0x00 0x00 0xf8 0x00 0x00 0x00 0x00 0x0f 0x80 0x00 0x00 0x00 0x%02x 0x%02x",
                 (tmp171 >> 8) & 0xFF, tmp171 & 0xFF);
    }

    int wordget = 0;
    snprintf(cmd_buf, sizeof(cmd_buf), "%s meg 171 %d", OMCI, me171);
    FILE *fp = popen(cmd_buf, "r");
    if (fp) {
        char rline[SHELL_LINE_MAX];
        while (fgets(rline, sizeof(rline), fp)) {
            if (strstr(rline, word_grep)) { wordget = 1; break; }
        }
        pclose(fp);
    }

    if (wordget && !shell_is_enabled(forceuvlan)) {
        if (shell_is_enabled(vlandebug)) logger_vlan("uvlan rule match or force uvlan not enabled.");
    } else {
        if (shell_is_enabled(vlandebug)) {
            snprintf(line_buf, sizeof(line_buf), "Injecting UVLAN %s rule to ME 171 Inst %d...", uvlan, me171);
            logger_vlan(line_buf);
        }
        if (me171 >= 0) {
            snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 171 %d 6 %s", OMCI, me171, match171);
            shell_run_cmd_no_capture(cmd_buf);
        }
    }
}

static void mvlanset_fn(void) {
    if (!mvlan[0]) return;

    me309create_fn();

    char match309[32];
    int mv = atoi(mvlan);

    snprintf(match309, sizeof(match309), "04 %02x %02x", (mv >> 8) & 0xFF, mv & 0xFF);

    snprintf(cmd_buf, sizeof(cmd_buf), "%s meadg 309 %d 16 2>/dev/null", OMCI, me309);
    shell_run_cmd(cmd_buf, cmd_buf, sizeof(cmd_buf));
    shell_field(cmd_buf, '=', 3, small_buf, sizeof(small_buf));
    shell_trim(small_buf);

    if (strcmp(small_buf, match309) != 0) {
        if (shell_is_enabled(vlandebug)) logger_vlan("mvlan configuring.");
        snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 309 %d 16 %s", OMCI, me309, match309);
        shell_run_cmd_no_capture(cmd_buf);
    }

    if (!mvlansource[0]) return;

    char muti_gem_tp_instance[16] = {0};
    FILE *fp = popen(OMCI " md", "r");
    if (fp) {
        char rline[SHELL_LINE_MAX];
        while (fgets(rline, sizeof(rline), fp)) {
            if (strstr(rline, "Multicast GEM TP")) {
                shell_md_instance(rline, muti_gem_tp_instance, sizeof(muti_gem_tp_instance));
                shell_trim(muti_gem_tp_instance);
                break;
            }
        }
        pclose(fp);
    }

    if (muti_gem_tp_instance[0]) {
        snprintf(cmd_buf, sizeof(cmd_buf), "%s meadg 281 %s 1", OMCI, muti_gem_tp_instance);
        shell_run_cmd(cmd_buf, cmd_buf, sizeof(cmd_buf));
        shell_line_n(cmd_buf, 1, line_buf, sizeof(line_buf));
        shell_meadg_attr(line_buf, small_buf, sizeof(small_buf));
        shell_remove_whitespace(small_buf);

        snprintf(cmd_buf, sizeof(cmd_buf), "%s meadg 268 0x%s 1", OMCI, small_buf);
        shell_run_cmd(cmd_buf, cmd_buf, sizeof(cmd_buf));

        char muti_port[64];
        shell_field(cmd_buf, '=', 3, muti_port, sizeof(muti_port));
        shell_trim(muti_port);

        if (strchr(muti_port, '(')) *strchr(muti_port, '(') = '\0';
        shell_trim(muti_port);

        char sb309[16];
        int mvs_val = atoi(mvlansource);
        snprintf(sb309, sizeof(sb309), "%02x %02x", (mvs_val >> 8) & 0xFF, mvs_val & 0xFF);

        if (shell_is_enabled(vlandebug)) {
            snprintf(line_buf, sizeof(line_buf), "got muticast gem tp, muticast port: %s, configuring ...", muti_port);
            logger_vlan(line_buf);
        }

        snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 309 %d 7 40 00 %s %s 00 00 00 00 e0 00 01 00 ef ff ff ff 00 00 00 00 00 00",
                 OMCI, me309, muti_port, sb309);
        shell_run_cmd_no_capture(cmd_buf);
    }
}

static void mtvlanset_fn(void)
{
    shell_run_cmd(GTOP " -b -g \"GPE DS GEM port\"", cmd_buf, sizeof(cmd_buf));

    int gpe_vlanmode = shell_is_enabled(mtvlan) ? 1 : 0;

    if (shell_is_enabled(vlandebug)) {
        logger_vlan(gpe_vlanmode ? "multi vlan trans enabled." : "multi vlan trans disabled.");
    }
    const char *p = cmd_buf;
    int line_no = 0;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (len >= sizeof(line_buf)) len = sizeof(line_buf) - 1;
        memcpy(line_buf, p, len);
        line_buf[len] = '\0';
        line_no++;
        if (line_no > 5) {
            shell_field(line_buf, ';', 1, small_buf, sizeof(small_buf));
            shell_remove_whitespace(small_buf);
            if (small_buf[0]) {
                snprintf(cmd_buf, sizeof(cmd_buf), "%s gpe_vlan_mode_set %s 0 %d", ONU, small_buf, gpe_vlanmode);
                shell_run_cmd_no_capture(cmd_buf);
            }
        }
        if (!eol) break;
        p = eol + 1;
    }
}

static void deletetrans_fn(int vlan_id)
{
    int filter_inner_val = vlan_id * 8;
    char filter_hex[16];
    snprintf(filter_hex, sizeof(filter_hex), "8%04x0", filter_inner_val);

    char word2[32];
    snprintf(word2, sizeof(word2), "%c%c %c%c %c%c",
             filter_hex[0], filter_hex[1], filter_hex[2],
             filter_hex[3], filter_hex[4], filter_hex[5]);

    char wordset[128];
    snprintf(wordset, sizeof(wordset), "f8 00 00 00 %s 00 ff ff ff ff ff ff ff ff", word2);

    if (me171 >= 0) {
        snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 171 %d 6 %s", OMCI, me171, wordset);
        shell_run_cmd_no_capture(cmd_buf);
    }
}

static void vlantransset_fn(void)
{
    int i, j;
    int current_tvlannum = shell_count_char(tvlan, ':');

    for (j = 1; j <= 32; j++) {
        char path_check[64];
        snprintf(path_check, sizeof(path_check), "/tmp/vlan%d", j);

        int group_idx = (j + 1) / 2;

        if (access(path_check, F_OK) == 0 && group_idx > current_tvlannum) {
            char old_vlan_val[32] = {0};
            shell_read_file_line_n(path_check, 1, old_vlan_val, sizeof(old_vlan_val));
            shell_trim(old_vlan_val);

            if ((j % 2 != 0) && old_vlan_val[0]) {
                if (shell_is_enabled(vlandebug)) {
                    snprintf(line_buf, sizeof(line_buf), "vlantrans group %d removed, deleting hardware rule for VLAN %s", group_idx, old_vlan_val);
                    logger_vlan(line_buf);
                }
                deletetrans_fn(atoi(old_vlan_val));
            }
            unlink(path_check);
        }
    }

    for (i = 1; i <= current_tvlannum; i++) {
        char vlana[32], vlanb[32], prioritya[32], priorityb[32];

        shell_field2(tvlan, ',', i, ':', 1, vlana, sizeof(vlana));
        shell_trim(vlana);
        shell_field(vlana, '@', 1, vlana, sizeof(vlana));

        shell_field2(tvlan, ',', i, ':', 2, vlanb, sizeof(vlanb));
        shell_trim(vlanb);
        shell_field(vlanb, '@', 1, vlanb, sizeof(vlanb));

        shell_field2(tvlan, ',', i, ':', 1, line_buf, sizeof(line_buf));
        if (strchr(line_buf, '@')) shell_field(line_buf, '@', 2, prioritya, sizeof(prioritya));
        else prioritya[0] = '\0';

        shell_field2(tvlan, ',', i, ':', 2, line_buf, sizeof(line_buf));
        if (strchr(line_buf, '@')) shell_field(line_buf, '@', 2, priorityb, sizeof(priorityb));
        else priorityb[0] = '\0';

        int tvlanseqa = i + (i - 1);
        int tvlanseqb = i + i;
        char patha[64], pathb[64];
        snprintf(patha, sizeof(patha), "/tmp/vlan%d", tvlanseqa);
        snprintf(pathb, sizeof(pathb), "/tmp/vlan%d", tvlanseqb);

        if (access(patha, F_OK) == 0) {
            char vlana_last[32] = {0};
            shell_read_file_line_n(patha, 1, vlana_last, sizeof(vlana_last));
            shell_trim(vlana_last);

            if (vlana_last[0] && strcmp(vlana, vlana_last) != 0) {
                if (shell_is_enabled(vlandebug)) {
                    snprintf(line_buf, sizeof(line_buf), "vlantrans%d changed: %s -> %s, deleting old rule", i, vlana_last, vlana);
                    logger_vlan(line_buf);
                }
                deletetrans_fn(atoi(vlana_last));
            }
        }

        shell_write_file(patha, vlana);
        shell_write_file(pathb, vlanb);

        if (!vlana[0] || atoi(vlana) > 4094 || !vlanb[0]) continue;

        int pa = prioritya[0] ? atoi(prioritya) : 8;
        int pb = priorityb[0] ? atoi(priorityb) : 8;
        int va = atoi(vlana);
        int vb = (strcmp(vlanb, "u") == 0) ? -1 : atoi(vlanb);

        int val_a = va * 8;
        int val_b = (vb >= 0) ? (vb * 8) : 0;
        int b_prio = (vb >= 0) ? pb : 0xf;
        int b_high = (vb >= 0) ? ((val_b >> 8) & 0xFF) : 0;
        int b_low  = (vb >= 0) ? (val_b & 0xFF) : 0;

        char wordset[128], word_grep[256];
        snprintf(wordset, sizeof(wordset), "f8 00 00 00 %x%01x %02x %x0 00 40 0f 00 00 00 0%x %02x %02x",
                 pa, (val_a >> 12) & 0xF, (val_a >> 4) & 0xFF, val_a & 0xF, b_prio, b_high, b_low);
        snprintf(word_grep, sizeof(word_grep), "0xf8 0x00 0x00 0x00 0x%x%01x 0x%02x 0x%x0 0x00 0x40 0x0f 0x00 0x00 0x00 0x0%x 0x%02x 0x%02x",
                 pa, (val_a >> 12) & 0xF, (val_a >> 4) & 0xFF, val_a & 0xF, b_prio, b_high, b_low);

        int wordget = 0;
        snprintf(cmd_buf, sizeof(cmd_buf), "%s meg 171 %d", OMCI, me171);
        FILE *fp = popen(cmd_buf, "r");
        if (fp) {
            char rline[SHELL_LINE_MAX];
            while (fgets(rline, sizeof(rline), fp)) {
                if (strstr(rline, word_grep)) { wordget = 1; break; }
            }
            pclose(fp);
        }

        if (!wordget) {
            if (shell_is_enabled(vlandebug)) {
                snprintf(line_buf, sizeof(line_buf), "vlantrans%d %s:%s configuring ...", i, vlana, vlanb);
                logger_vlan(line_buf);
            }
            if (me171 >= 0) {
                snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 171 %d 6 %s", OMCI, me171, wordset);
                shell_run_cmd_no_capture(cmd_buf);
            }
        }
    }
}

/* ==========================================================================
 * 调度器入口：根据传入的 OLT Type 决定下发分支
 * ========================================================================== */
void apply_vlan_config(const char *type) {
    if (shell_is_enabled(vlandebug)) {
        snprintf(line_buf, sizeof(line_buf), "Executing VLAN configurations for OLT: %s", type);
        logger_vlan(line_buf);
    }

    if (!wait_for_mib_reset()) {
        return;
    }

    if (strcasecmp(type, "48575443") == 0 || strcasecmp(type, "HWTC") == 0) { // HWTC
        me47pptpunibridge_fn();
        me171create_fn(0);
        me171rulecheck_fn();
    } else if (strcasecmp(type, "5a544547") == 0 || strcasecmp(type, "ZTEG") == 0) { // ZTEG
        me47pptpunibridge_fn();
        me171create_fn(1);
    } else if (strcasecmp(type, "414c434c") == 0 || strcasecmp(type, "ALCL") == 0) { // ALCL
        tptypealcl_fn();
        me171create_fn(1);
    } else { // 兼容兜底模式
        me47pptpunibridge_fn();
        me171create_fn(1);
    }

    uvlanset_fn();
    mvlanset_fn();
    mtvlanset_fn();
    vlantransset_fn();

    if (shell_is_enabled(vlandebug)) logger_vlan("VLAN injection pipeline completed successfully.");
}

int main(int argc, char **argv) {
    int fd_lock = open("/var/run/vlan_injector.pid", O_CREAT | O_RDWR, 0666);
    if (fd_lock < 0 || flock(fd_lock, LOCK_EX | LOCK_NB) < 0) {
        return 0;
    }

    if (argc < 3 || strcmp(argv[1], "--type") != 0) {
        printf("Usage: vlan_injector --type <OLT_TYPE_HEX>\n");
        return 1;
    }

    if (strlen(argv[2]) == 4) {
        snprintf(olt_type, sizeof(olt_type), "%02x%02x%02x%02x",
                 argv[2][0], argv[2][1], argv[2][2], argv[2][3]);
    } else {
        strncpy(olt_type, argv[2], sizeof(olt_type) - 1);
    }

    // 从系统中拉取所有 VLAN 用户的设定参数
    shell_uci_get("gpon.onu.lan_mode", lan_mode, sizeof(lan_mode));
    if (!lan_mode[0]) {
        // 新增：兼容 uni_type='veip' 的参数
        char uni_type[32] = {0};
        shell_uci_get("gpon.onu.uni_type", uni_type, sizeof(uni_type));
        if (strcmp(uni_type, "veip") == 0) {
            strcpy(lan_mode, "veip");
        }
    }
    is_veip = (strcasecmp(lan_mode, "veip") == 0) ? 1 : 0;

    shell_uci_get("gpon.onu.uvlan", uvlan, sizeof(uvlan));
    shell_uci_get("gpon.onu.mtvlan", mtvlan, sizeof(mtvlan));
    shell_uci_get("gpon.onu.tvlan", tvlan, sizeof(tvlan));
    shell_uci_get("gpon.onu.mvlan", mvlan, sizeof(mvlan));
    shell_uci_get("gpon.onu.mvlansource", mvlansource, sizeof(mvlansource));
    shell_uci_get("gpon.onu.igmp_version", igmpversion, sizeof(igmpversion));
    shell_uci_get("gpon.onu.forcemerule", forcemerule, sizeof(forcemerule));
    shell_uci_get("gpon.onu.forceme309", forceme309, sizeof(forceme309));
    shell_uci_get("gpon.onu.forceuvlan", forceuvlan, sizeof(forceuvlan));
    shell_uci_get("gpon.onu.vlandebug", vlandebug, sizeof(vlandebug));

    // 触发流水线
    apply_vlan_config(olt_type);

    return 0;
}

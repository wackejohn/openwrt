/*
 * unified_monitor.c - 纯净版硬件与状态监测守护进程 (1:1 原生逻辑合并)
 * 整合: monitoptic.c, monitomcid.c, vlanexec.c (仅保留监测与O5/OLT态，移除vlan下发)
 * 架构: 非阻塞时分复用轮询
 * Platform: OpenWrt Lantiq / uClibc
 */

#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#define _BSD_SOURCE

#include "shell_str.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <syslog.h>
#include <ctype.h>

/* --- 宏定义 --- */
#define ONU_BIN          "/opt/lantiq/bin/onu"
#define OPTIC_BIN        "/opt/lantiq/bin/optic"
#define DEBUG_BIN        "/opt/lantiq/bin/debug"
#define OMCI_PIPE_SH     "/opt/lantiq/bin/omci_pipe"
#define FALCON_LIB       "/lib/falcon.sh"

/* ========================================================================== *
 * 全局共享状态区
 * ========================================================================== */
char vlandebug[32] = "";
static char cmd_buf[SHELL_CMD_BUF];
static char line_buf[SHELL_LINE_MAX];
static char small_buf[128];

/* --- 光路监控变量 (monitoptic) --- */
static int sigstatenum = 0;
static int optic_logflag = 0;
static char default_lct[64] = {0};

/* --- LCT/OMCID 异常监控变量 (monitomcid) --- */
static char omcidrestart[32];
static char lct_restart_try[32];
static char trackip1[64];
static char trackip2[64];
static int total_lct_wait = 0;
static int total_lct_try = 0;
static int lctwaitnum = 0;
static int lcttrynum = 0;
static int omcid_logflag = 0;

/* --- O5 状态与 OLT 监测变量 (vlanexec) --- */
static int vlan_logflag = 0;
static int totalizerflag = 0;
static int rebootwaitnum = 0;
static int reboottrynum = 0;
static char tryreboot[32];
static char totalrebootwait[32];
static char totalreboottry[32];
static char rebootlog[32];
static char olt_type[32];

/* ========================================================================== *
 * 通用工具模块
 * ========================================================================== */
static void run_falcon_func(const char *func, const char *arg, char *out, size_t out_size)
{
    if (!out || out_size == 0) return;
    out[0] = '\0';
    char sh_cmd[512];
    if (arg) snprintf(sh_cmd, sizeof(sh_cmd), ". %s && %s %s", FALCON_LIB, func, arg);
    else snprintf(sh_cmd, sizeof(sh_cmd), ". %s && %s", FALCON_LIB, func);
    snprintf(cmd_buf, sizeof(cmd_buf), "sh -c \"%s\"", sh_cmd);
    if (shell_run_cmd(cmd_buf, line_buf, sizeof(line_buf)) == 0) {
        shell_trim(line_buf);
        strncpy(out, line_buf, out_size - 1);
        out[out_size - 1] = '\0';
    }
}

static void get_optic_value(const char *subcmd, char *out, size_t out_size)
{
    if (!out || out_size == 0) return;
    out[0] = '\0';
    snprintf(cmd_buf, sizeof(cmd_buf), "%s %s", OPTIC_BIN, subcmd);
    if (shell_run_cmd(cmd_buf, line_buf, sizeof(line_buf)) != 0) return;
    char field8[64]; shell_field(line_buf, ' ', 8, field8, sizeof(field8));
    char val[64]; shell_field(field8, '=', 2, val, sizeof(val));
    shell_remove_whitespace(val);
    strncpy(out, val, out_size - 1);
    out[out_size - 1] = '\0';
}

static char status_char(void)
{
    snprintf(cmd_buf, sizeof(cmd_buf), "%s ploamsg", ONU_BIN);
    if (shell_run_cmd(cmd_buf, cmd_buf, sizeof(cmd_buf)) != 0) return 0;
    const char *p = strstr(cmd_buf, "curr_state=");
    if (p) { p += 11; if (*p >= '0' && *p <= '9') return *p; }
    return shell_char_at(cmd_buf, 24);
}

static char optic_char(void)
{
    snprintf(cmd_buf, sizeof(cmd_buf), "%s bosa_rx_status_get", OPTIC_BIN);
    if (shell_run_cmd(cmd_buf, cmd_buf, sizeof(cmd_buf)) != 0) return 0;
    const char *p = strstr(cmd_buf, "loss_of_signal=");
    if (p) { p += 15; if (*p >= '0' && *p <= '2') return *p; }
    return shell_char_at(cmd_buf, 166);
}

/* ========================================================================== *
 * 模块一：光路监控器 (monitoptic 逻辑)
 * ========================================================================== */
static void sig_status(void)
{
    char disable_sigstatus[32];
    shell_uci_get("gpon.onu.disable_sigstatus", disable_sigstatus, sizeof(disable_sigstatus));
    if (disable_sigstatus[0] == '\0') {
        char sigstate[32];
        get_optic_value("bosa_rx_status_get", sigstate, sizeof(sigstate));
        if (strcmp(sigstate, "0") == 0) {
            sleep(1);
            get_optic_value("bosa_rx_status_get", sigstate, sizeof(sigstate));
            if (strcmp(sigstate, "1") == 0 && sigstatenum < 5) {
                sigstatenum++;
                return;
            } else if (sigstatenum == 5) {
                sleep(1);
                get_optic_value("bosa_rx_status_get", sigstate, sizeof(sigstate));
                if (strcmp(sigstate, "true") == 0) {
                    syslog(LOG_NOTICE, "[monit_optic] Cancelling restore default settings ...");
                    sigstatenum = 0;
                    return;
                } else {
                    syslog(LOG_NOTICE, "[monit_optic] Restoring default settings and rebooting ...");
                    shell_fw_setenv("ipaddr", "192.168.1.10");
                    shell_fw_setenv("netmask", "255.255.255.0");
                    shell_fw_setenv("gatewayip", "192.168.2.0");
                    shell_fw_setenv("ethaddr", "ac:9a:96:00:00:00");
                    char mac_lct[64]; run_falcon_func("falcon_mac_get", default_lct, mac_lct, sizeof(mac_lct)); shell_uci_set("network.lct.macaddr", mac_lct);
                    char mac_host[64]; run_falcon_func("falcon_mac_get", "host", mac_host, sizeof(mac_host)); shell_uci_set("network.host.macaddr", mac_host);
                    shell_uci_commit("network");
                    shell_run_cmd_no_capture("passwd -d root");
                    shell_run_cmd_no_capture("reboot -f");
                    exit(0);
                }
            }
        }
    }
}

static void tx_status(void)
{
    char enable_txstatus[32];
    shell_uci_get("gpon.onu.enable_txstatus", enable_txstatus, sizeof(enable_txstatus));
    if (enable_txstatus[0] != '\0') {
        char txstate[32];
        get_optic_value("bosa_tx_status_get", txstate, sizeof(txstate));
        if (strcmp(txstate, "1") != 0) {
            snprintf(cmd_buf, sizeof(cmd_buf), "%s bosa_tx_enable", OPTIC_BIN);
            shell_run_cmd_no_capture(cmd_buf);
            if (optic_logflag < 5) syslog(LOG_NOTICE, "[monit_optic] optic tx disabled detected, re-renabled tx ...");
        }
    }
}

/* ========================================================================== *
 * 模块二：底层异常监控与恢复 (monitomcid 逻辑)
 * ========================================================================== */
static void onustatus(void)
{
    int status_count = shell_cmd_grep_count("dmesg", "FIFO[device] overflow");
    if (status_count > 25) {
        syslog(LOG_EMERG, "[monitomcid] CRITICAL: FIFO[device] overflow count %d, rebooting...", status_count);
        if (shell_is_enabled(rebootlog)) {
            shell_run_cmd_no_capture(DEBUG_BIN);
            shell_run_cmd_no_capture("cp /tmp/log/one_click /root 2>/dev/null");
        }
        shell_fw_setenv("rebootcause", "2"); sync(); sleep(1);
        shell_run_cmd_no_capture("reboot -f"); exit(0);
    }
}

static void copreboot(void)
{
    snprintf(cmd_buf, sizeof(cmd_buf), "%s gpetr 10 1", ONU_BIN);
    if (shell_run_cmd(cmd_buf, line_buf, sizeof(line_buf)) != 0) return;
    char *eq = strchr(line_buf, '='); if (!eq) return;
    char *space = strchr(eq, ' '); if (space) *space = '\0';
    int errorcode = atoi(eq + 1);
    if (errorcode < -4000) {
        syslog(LOG_ERR, "[monitomcid] copreboot triggered: errorcode %d", errorcode);
        shell_run_cmd_no_capture(DEBUG_BIN);
        shell_run_cmd_no_capture("cp /tmp/log/one_click /root 2>/dev/null");
        snprintf(cmd_buf, sizeof(cmd_buf), "%s meas 256 0 6 1", OMCI_PIPE_SH); shell_run_cmd_no_capture(cmd_buf);
        sleep(10);
        shell_fw_setenv("rebootcause", "4"); sync();
        shell_run_cmd_no_capture("reboot -f"); exit(0);
    }
}

static void lctrestart(void)
{
    if (lcttrynum < total_lct_try) {
        snprintf(cmd_buf, sizeof(cmd_buf), "%s lan_port_disable 0", ONU_BIN); shell_run_cmd_no_capture(cmd_buf);
        sleep(5);
        snprintf(cmd_buf, sizeof(cmd_buf), "%s lan_port_enable 0", ONU_BIN); shell_run_cmd_no_capture(cmd_buf);
        sleep(5);
        lcttrynum++; lctwaitnum = 0;
    } else {
        syslog(LOG_NOTICE, "[monitomcid] LCT restart limit %d reached, giving up.", lcttrynum);
    }
}

static void lctstatus(void)
{
    if (!shell_is_enabled(lct_restart_try) || total_lct_wait <= 0) return;
    if (trackip1[0] == '\0' || trackip2[0] == '\0') return;
    snprintf(cmd_buf, sizeof(cmd_buf), "ping -W 1 -c 3 %s", trackip1);
    int status1 = shell_cmd_grep_count(cmd_buf, "100%% packet loss");
    snprintf(cmd_buf, sizeof(cmd_buf), "ping -W 1 -c 3 %s", trackip2);
    int status2 = shell_cmd_grep_count(cmd_buf, "100%% packet loss");

    if (status1 == 1 && status2 == 1) {
        if (lctwaitnum < total_lct_wait) {
            syslog(LOG_NOTICE, "[monitomcid] LCT link error, wait count: %d", lctwaitnum);
            lctwaitnum++;
        } else {
            syslog(LOG_WARNING, "[monitomcid] LCT timeout, restarting port...");
            lctrestart();
        }
    } else {
        lctwaitnum = 0;
    }
}

/* ========================================================================== *
 * 模块三：O5 状态与 OLT 监测逻辑 (vlanexec 逻辑保留部分)
 * ========================================================================== */
static void reboottry_fn(void)
{
    int total_try = atoi(totalreboottry);
    if (reboottrynum >= total_try) return;
    if (shell_is_enabled(rebootlog)) {
        shell_run_cmd_no_capture(DEBUG_BIN);
        shell_run_cmd_no_capture("cp /tmp/log/one_click /root 2>/dev/null");
    }
    reboottrynum++;
    snprintf(cmd_buf, sizeof(cmd_buf), "fw_setenv reboottry %d", reboottrynum);
    shell_run_cmd_no_capture(cmd_buf);
    shell_run_cmd_no_capture("fw_setenv rebootcause 1");
    shell_run_cmd_no_capture("reboot -f");
    exit(0);
}

static void resetreboottry(void) { shell_run_cmd_no_capture("fw_setenv reboottry 0"); }
static void resetrebootwait_fn(void) { rebootwaitnum = 0; }

static void oltstatus1_fn(void)
{
    if (!shell_file_exists("/tmp/oltstatus1")) shell_write_file("/tmp/oltstatus1", "0");
    shell_read_file("/tmp/oltstatus1", line_buf, sizeof(line_buf));
    shell_trim(line_buf); int last_count = atoi(line_buf);
    int current_count = shell_cmd_grep_count("dmesg", "FSM O5");
    if (current_count > last_count) {
        if (vlan_logflag < 5) syslog(LOG_NOTICE, "[vlanexec_monitor] FSM O5 detected ...");
        totalizerflag++;
    }
    if (current_count != last_count) {
        snprintf(cmd_buf, sizeof(cmd_buf), "%d", current_count); shell_write_file("/tmp/oltstatus1", cmd_buf);
    }
}

static void oltstatus2_fn(void)
{
    char lb[32] = {0};
    if (shell_read_file("/tmp/oltstatus2", lb, sizeof(lb)) < 0) strcpy(lb, "0");
    shell_trim(lb); int last_count = atoi(lb);
    int current_count = shell_cmd_grep_count("dmesg", "PLOAM Rx - message lost");
    if (current_count > last_count) {
        if (vlan_logflag < 5) syslog(LOG_NOTICE, "[vlanexec_monitor] PLOAM Rx - message lost detected ...");
        totalizerflag++;
    }
    if (current_count != last_count) {
        snprintf(cmd_buf, sizeof(cmd_buf), "%d", current_count); shell_write_file("/tmp/oltstatus2", cmd_buf);
    }
}

static void olttype_fn(void)
{
    static int retry_count = 0;
    if (retry_count >= 30) return; // 原版的 30 次重试非阻塞实现

    snprintf(cmd_buf, sizeof(cmd_buf), "%s meadg 131 0 1", OMCI_PIPE_SH);
    shell_run_cmd(cmd_buf, cmd_buf, sizeof(cmd_buf));
    shell_line_n(cmd_buf, 1, line_buf, sizeof(line_buf));
    shell_meadg_attr(line_buf, olt_type, sizeof(olt_type)); shell_remove_whitespace(olt_type);
    if (!olt_type[0]) strcpy(olt_type, "20202020");

    snprintf(cmd_buf, sizeof(cmd_buf), "%s meadg 45 1 1", OMCI_PIPE_SH);
    shell_run_cmd(cmd_buf, cmd_buf, sizeof(cmd_buf));
    shell_line_n(cmd_buf, 1, line_buf, sizeof(line_buf));
    shell_meadg_attr(line_buf, small_buf, sizeof(small_buf)); shell_remove_whitespace(small_buf);

    if (strcmp(olt_type, "20202020") != 0 && small_buf[0]) {
        snprintf(cmd_buf, sizeof(cmd_buf), "olt type:%s", olt_type); shell_write_file("/tmp/collect", cmd_buf);
        retry_count = 30; // 标记完成
    } else {
        if (vlan_logflag < 5) syslog(LOG_NOTICE, "[vlanexec_monitor] olt type and spanning tree not detected, waiting ...");
        retry_count++;
        if (retry_count >= 30) {
            snprintf(cmd_buf, sizeof(cmd_buf), "olt type:%s", olt_type); shell_write_file("/tmp/collect", cmd_buf);
        }
    }
}

static void task_vlanexec_monitor(void)
{
    char state = status_char();
    char sigstate = optic_char();
    static char last_state = '\0';

    if (state != last_state) {
        vlan_logflag = 0;
        last_state = state;
        if (state == '5') syslog(LOG_NOTICE, "[vlanexec_monitor] ONU reached O5 state...");
    }

    if (state != '5') {
        vlan_logflag = 0;
        int total_wait = atoi(totalrebootwait);
        int total_try = atoi(totalreboottry);
        int try_reboot_enabled = shell_is_enabled(tryreboot);

        if (try_reboot_enabled && total_wait > 0 && total_try > 0 && sigstate != '1' && reboottrynum < total_try) {
            if (rebootwaitnum >= total_wait) {
                syslog(LOG_NOTICE, "[vlanexec_monitor] reboot try enabled, total rebootwait times reached, rebooting ...");
                reboottry_fn();
            } else {
                syslog(LOG_NOTICE, "[vlanexec_monitor] reboot try enabled, current reboot wait times: %d, waiting for reboot ...", rebootwaitnum);
                rebootwaitnum++;
            }
        } else {
            static int offline_log_count = 0;
            if (offline_log_count < 1) {
                if (sigstate == '1') syslog(LOG_NOTICE, "[vlanexec_monitor] current loss_of_signal state: %c, waiting ...", sigstate);
                else if (!try_reboot_enabled || total_wait <= 0 || total_try <= 0) syslog(LOG_NOTICE, "[vlanexec_monitor] reboot try not enabled or params not set, waiting ...");
                else syslog(LOG_NOTICE, "[vlanexec_monitor] reboot try limit reached, giving up ...");
                offline_log_count++;
            }
        }
        return;
    }

    // state == '5' 的逻辑
    resetrebootwait_fn();
    resetreboottry();

    if (vlan_logflag >= 5) vlandebug[0] = '\0';

    oltstatus1_fn();
    oltstatus2_fn();

    static int collectflag = 0;
    if (collectflag < 2) {
        olttype_fn();
        if (olt_type[0] && strcmp(olt_type, "20202020") != 0) collectflag = 2;
    }

    if (vlan_logflag < 5) vlan_logflag++;
}

/* ========================================================================== *
 * 统一主事件循环
 * ========================================================================== */
int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    openlog("unified_monitor", LOG_PID, LOG_DAEMON);

    /* 加载公用与独立模块配置 */
    shell_uci_get("gpon.onu.vlandebug", vlandebug, sizeof(vlandebug));
    shell_uci_get("gpon.onu.omcidrestart", omcidrestart, sizeof(omcidrestart));
    shell_uci_get("gpon.onu.lct_restart_try", lct_restart_try, sizeof(lct_restart_try));
    char tmp_str[32];
    shell_uci_get("gpon.onu.total_lct_wait", tmp_str, sizeof(tmp_str)); total_lct_wait = tmp_str[0] ? atoi(tmp_str) : 0;
    shell_uci_get("gpon.onu.total_lct_try", tmp_str, sizeof(tmp_str));  total_lct_try = tmp_str[0] ? atoi(tmp_str) : 0;
    shell_uci_get("gpon.onu.trackip1", trackip1, sizeof(trackip1));
    shell_uci_get("gpon.onu.trackip2", trackip2, sizeof(trackip2));
    shell_uci_get("gpon.onu.rebootlog", rebootlog, sizeof(rebootlog));
    shell_uci_get("gpon.onu.tryreboot", tryreboot, sizeof(tryreboot));
    shell_uci_get("gpon.onu.totalrebootwait", totalrebootwait, sizeof(totalrebootwait));
    shell_uci_get("gpon.onu.totalreboottry", totalreboottry, sizeof(totalreboottry));

    shell_read_file("/tmp/reboottrynum", small_buf, sizeof(small_buf)); shell_trim(small_buf);
    reboottrynum = small_buf[0] ? atoi(small_buf) : 0;

    run_falcon_func("falcon_default_lct_get", NULL, default_lct, sizeof(default_lct));

    syslog(LOG_INFO, "[unified_monitor] Daemon started successfully (O5 monitoring, Optic tracking).");

    int tick = 0;
    while (1) {
        /* --- [每 1 秒]: 执行原 monitoptic 的光路检测 --- */
        if (optic_logflag < 5) optic_logflag++; else vlandebug[0] = '\0';
        sig_status();
        tx_status();

        /* --- [每 5 秒]: 执行原 vlanexec 的 O5 与 OLT 检测 --- */
        if (tick % 5 == 0) {
            task_vlanexec_monitor();
        }

        /* --- [每 15 秒]: 执行原 monitomcid 的链路与硬件溢出检测 --- */
        if (tick % 15 == 0) {
            if (omcid_logflag < 5) omcid_logflag++; else vlandebug[0] = '\0';
            lctstatus();
            onustatus();
            copreboot();
        }

        tick++;
        if (tick >= 60) tick = 0;
        sleep(1);
    }

    closelog();
    return 0;
}

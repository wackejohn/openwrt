/*
 * monitomcid.c - 增强型硬件异常监控与自动恢复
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

#define ONU_BIN          "/opt/lantiq/bin/onu"
#define DEBUG_BIN        "/opt/lantiq/bin/debug"
#define OMCI_PIPE_SH     "/opt/lantiq/bin/omci_pipe"

/* 配置变量 */
static char omcidrestart[32];
static char lct_restart_try[32];
static char total_lct_wait_str[32];
static char total_lct_try_str[32];
static char trackip1[64];
static char trackip2[64];
static char rebootlog[32];

/* 运行状态 */
static int lctwaitnum = 0;
static int lcttrynum = 0;
static int total_lct_wait = 0;
static int total_lct_try = 0;
static int logflag = 0;

static char cmd_buf[SHELL_CMD_BUF];
static char line_buf[SHELL_LINE_MAX];

/* 全局调试开关 */
char vlandebug[32] = "";

static void logger_monit(const char *msg)
{
	if (logflag >= 5) return;
	syslog(LOG_NOTICE, "[monitomcid] %s", msg);
}

/* ---------- onustatus: 硬件溢出监控 ---------- */
static void onustatus(void)
{
	// 统计内核日志中 FIFO 溢出的行数
	int status_count = shell_cmd_grep_count("dmesg", "FIFO[device] overflow");

	// [关键修改] 阈值从 50 降低到 25，捕捉您的 lost=30 情况
	if (status_count > 25) {
		syslog(LOG_EMERG, "[monitomcid] CRITICAL: FIFO[device] overflow count %d, rebooting...", status_count);

		if (shell_is_enabled(rebootlog)) {
			shell_run_cmd_no_capture(DEBUG_BIN);
			shell_run_cmd_no_capture("cp /tmp/log/one_click /root 2>/dev/null");
		}

		shell_fw_setenv("rebootcause", "2");
		sync();  // 强制同步 Flash
		sleep(1);
		shell_run_cmd_no_capture("reboot -f");
		exit(0);
	}
}

/* ---------- copreboot: 异常码监控 ---------- */
static void copreboot(void)
{
	snprintf(cmd_buf, sizeof(cmd_buf), "%s gpetr 10 1", ONU_BIN);
	if (shell_run_cmd(cmd_buf, line_buf, sizeof(line_buf)) != 0) return;

	char *eq = strchr(line_buf, '=');
	if (!eq) return;

	char *space = strchr(eq, ' ');
	if (space) *space = '\0';

	int errorcode = atoi(eq + 1);

	// 异常码过低通常意味着底层通信协议栈挂死
	if (errorcode < -4000) {
		syslog(LOG_ERR, "[monitomcid] copreboot triggered: errorcode %d", errorcode);
		shell_run_cmd_no_capture(DEBUG_BIN);
		shell_run_cmd_no_capture("cp /tmp/log/one_click /root 2>/dev/null");

		snprintf(cmd_buf, sizeof(cmd_buf), "%s meas 256 0 6 1", OMCI_PIPE_SH);
		shell_run_cmd_no_capture(cmd_buf);

		sleep(10);
		shell_fw_setenv("rebootcause", "4");
		sync();
		shell_run_cmd_no_capture("reboot -f");
		exit(0);
	}
}

/* ---------- lctstatus: 管理口链路探测 ---------- */
static void lctrestart(void)
{
	if (lcttrynum < total_lct_try) {
		snprintf(cmd_buf, sizeof(cmd_buf), "%s lan_port_disable 0", ONU_BIN);
		shell_run_cmd_no_capture(cmd_buf);
		sleep(5);
		snprintf(cmd_buf, sizeof(cmd_buf), "%s lan_port_enable 0", ONU_BIN);
		shell_run_cmd_no_capture(cmd_buf);
		sleep(5);

		lcttrynum++;
		lctwaitnum = 0;
	} else {
		snprintf(line_buf, sizeof(line_buf), "LCT restart limit %d reached, giving up.", lcttrynum);
		logger_monit(line_buf);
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
			snprintf(line_buf, sizeof(line_buf), "LCT link error, wait count: %d", lctwaitnum);
			logger_monit(line_buf);
			lctwaitnum++;
		} else {
			syslog(LOG_WARNING, "[monitomcid] LCT timeout, restarting port...");
			lctrestart();
		}
	} else {
		// [修正逻辑] 网络恢复时仅重置内部计数，不再重置全局 logflag 避免干扰静默
		lctwaitnum = 0;
	}
}

/* ---------- Main ---------- */
int main(int argc, char **argv)
{
	(void)argc; (void)argv;

	// 配置加载
	shell_uci_get("gpon.onu.omcidrestart", omcidrestart, sizeof(omcidrestart));
	shell_uci_get("gpon.onu.lct_restart_try", lct_restart_try, sizeof(lct_restart_try));
	shell_uci_get("gpon.onu.total_lct_wait", total_lct_wait_str, sizeof(total_lct_wait_str));
	total_lct_wait = atoi(total_lct_wait_str);
	shell_uci_get("gpon.onu.total_lct_try", total_lct_try_str, sizeof(total_lct_try_str));
	total_lct_try = atoi(total_lct_try_str);
	shell_uci_get("gpon.onu.trackip1", trackip1, sizeof(trackip1));
	shell_uci_get("gpon.onu.trackip2", trackip2, sizeof(trackip2));
	shell_uci_get("gpon.onu.rebootlog", rebootlog, sizeof(rebootlog));
	shell_uci_get("gpon.onu.vlandebug", vlandebug, sizeof(vlandebug));

	printf("[DEBUG] monitomcid daemon started. SILENCE at Loop 5.\n");

	while (1) {
		// [核心静默判定]：在执行任何逻辑前执行
		if (logflag >= 5) {
			vlandebug[0] = '\0';
		}

		lctstatus();
		onustatus();
		copreboot();

		// [安全累加]
		if (logflag < 5) {
			logflag++;
			printf("[DEBUG] Completed Loop %d\n", logflag);
		}

		sleep(15);
	}

	return 0;
}

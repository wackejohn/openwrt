/*
 * monitomcid.c - monitomcid.sh 1:1 C implementation
 * Platform: OpenWrt Lantiq / uClibc
 * Dependencies: shell_str.h, shell_str.c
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

#define ONU_BIN		 "/opt/lantiq/bin/onu"
#define DEBUG_BIN	   "/opt/lantiq/bin/debug"
#define OMCI_PIPE_SH	"/opt/lantiq/bin/omci_pipe"

static char omcidrestart[32];
static char lct_restart_try[32];
static char total_lct_wait_str[32];
static char total_lct_try_str[32];
static char trackip1[64];
static char trackip2[64];
static char rebootlog[32];


static int lctwaitnum = 0;
static int lcttrynum = 0;
static int total_lct_wait = 0;
static int total_lct_try = 0;
static int logflag = 0;

static char cmd_buf[SHELL_CMD_BUF];
static char line_buf[SHELL_LINE_MAX];

char vlandebug[32] = "";

static void logger_monit(const char *msg)
{

	if (logflag >= 5) return;
	syslog(LOG_NOTICE, "[monitomcid] %s", msg);
}

/* ---------- onustatus ---------- */
static void onustatus(void)
{
	int status_count = shell_cmd_grep_count("dmesg", "FIFO[device] overflow");

	if (status_count > 50) {
		if (shell_is_enabled(rebootlog)) {
			shell_run_cmd_no_capture(DEBUG_BIN);
			shell_run_cmd_no_capture("cp /tmp/log/one_click /root 2>/dev/null");
		}
		shell_fw_setenv("rebootcause", "2");
		shell_run_cmd_no_capture("reboot -f");
		exit(0);
	}
}

/* ---------- copreboot ---------- */
static void copreboot(void)
{
	snprintf(cmd_buf, sizeof(cmd_buf), "%s gpetr 10 1", ONU_BIN);
	if (shell_run_cmd(cmd_buf, line_buf, sizeof(line_buf)) != 0) return;

	char *eq = strchr(line_buf, '=');
	if (!eq) return;

	char *space = strchr(eq, ' ');
	if (space) *space = '\0';

	int errorcode = atoi(eq + 1);

	if (errorcode < -4000) {
		shell_run_cmd_no_capture(DEBUG_BIN);
		shell_run_cmd_no_capture("cp /tmp/log/one_click /root 2>/dev/null");

		snprintf(cmd_buf, sizeof(cmd_buf), "%s meas 256 0 6 1", OMCI_PIPE_SH);
		shell_run_cmd_no_capture(cmd_buf);

		sleep(10);
		shell_fw_setenv("rebootcause", "4");
		shell_run_cmd_no_capture("reboot -f");
		exit(0);
	}
}

/* ---------- lctstatus ---------- */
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
		snprintf(cmd_buf, sizeof(cmd_buf), "LCT total restart reached, current lct try times: %d, giving up ...", lcttrynum);
		logger_monit(cmd_buf);
	}
}

static void lctstatus(void)
{
	if (shell_is_enabled(lct_restart_try) &&
		total_lct_wait > 0 &&
		trackip1[0] != '\0' &&
		trackip2[0] != '\0')
	{
		int status1 = 0;
		int status2 = 0;

		snprintf(cmd_buf, sizeof(cmd_buf), "ping -W 1 -c 3 %s", trackip1);
		status1 = shell_cmd_grep_count(cmd_buf, "100% packet loss");

		snprintf(cmd_buf, sizeof(cmd_buf), "ping -W 1 -c 3 %s", trackip2);
		status2 = shell_cmd_grep_count(cmd_buf, "100% packet loss");

		if (status1 == 1 && status2 == 1 && lctwaitnum < total_lct_wait) {
			snprintf(cmd_buf, sizeof(cmd_buf), "LCT port link error detected, current lct wait times: %d ,waiting ...", lctwaitnum);
			logger_monit(cmd_buf);
			lctwaitnum++;
		}

		if (status1 != 1 || status2 != 1) {
			lctwaitnum = 0;
		}

		if (lctwaitnum == total_lct_wait) {
			snprintf(cmd_buf, sizeof(cmd_buf), "LCT total wait times: %d reached, restaring ...", lctwaitnum);
			logger_monit(cmd_buf);
			lctrestart();
		}
	}
}

/* ---------- Main Loop ---------- */
int main(int argc, char **argv)
{
	(void)argc;
	(void)argv;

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


	while (1) {

		if (logflag >= 5) {
			vlandebug[0] = '\0';
		}

		lctstatus();
		onustatus();

		copreboot();

		if (logflag < 5) {
			logflag++;
		}

		sleep(15);
	}

	return 0;
}

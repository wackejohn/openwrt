/*
 * monitoptic.c - monitoptic.sh 1:1 C implementation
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

#define OPTIC_BIN	   "/opt/lantiq/bin/optic"
#define FALCON_LIB	  "/lib/falcon.sh"

/* Global State */
static int sigstatenum = 0;
static int logflag = 0;
static char default_lct[64] = {0};

char vlandebug[32] = "";


static char cmd_buf[SHELL_CMD_BUF];
static char line_buf[SHELL_LINE_MAX];
static char small_buf[128];


static void run_falcon_func(const char *func, const char *arg, char *out, size_t out_size)
{
	if (!out || out_size == 0) return;
	out[0] = '\0';

	char sh_cmd[512];
	if (arg) {
		snprintf(sh_cmd, sizeof(sh_cmd), ". %s && %s %s", FALCON_LIB, func, arg);
	} else {
		snprintf(sh_cmd, sizeof(sh_cmd), ". %s && %s", FALCON_LIB, func);
	}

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

	char field8[64];
	shell_field(line_buf, ' ', 8, field8, sizeof(field8));


	char val[64];
	shell_field(field8, '=', 2, val, sizeof(val));

	shell_remove_whitespace(val);

	strncpy(out, val, out_size - 1);
	out[out_size - 1] = '\0';
}

/* ---------- sig_status ---------- */
static void sig_status(void)
{
	char disable_sigstatus[32];
	shell_uci_get("gpon.onu.disable_sigstatus", disable_sigstatus, sizeof(disable_sigstatus));

	// if [ -z $disable_sigstatus ]; then ... (如果为空则执行)
	if (disable_sigstatus[0] == '\0') {
		char sigstate[32];

		get_optic_value("bosa_rx_status_get", sigstate, sizeof(sigstate));

		if (strcmp(sigstate, "0") == 0) {
			sleep(1);

			get_optic_value("bosa_rx_status_get", sigstate, sizeof(sigstate));

			if (strcmp(sigstate, "1") == 0 && sigstatenum < 5) {
				sigstatenum++;
				return; // continue equivalent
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

					char mac_lct[64];
					run_falcon_func("falcon_mac_get", default_lct, mac_lct, sizeof(mac_lct));
					shell_uci_set("network.lct.macaddr", mac_lct);

					char mac_host[64];
					run_falcon_func("falcon_mac_get", "host", mac_host, sizeof(mac_host));
					shell_uci_set("network.host.macaddr", mac_host);

					shell_uci_commit("network");

					shell_run_cmd_no_capture("passwd -d root");
					shell_run_cmd_no_capture("reboot -f");
					exit(0);
				}
			}
		}
	}
}

/* ---------- tx_status ---------- */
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

			if (logflag < 5) {
				syslog(LOG_NOTICE, "[monit_optic] optic tx disabled detected, re-renabled tx ...");
			}
		}
	}
}

/* ---------- Main Loop ---------- */
int main(int argc, char **argv)
{
	(void)argc;
	(void)argv;

	shell_uci_get("gpon.onu.vlandebug", vlandebug, sizeof(vlandebug));

	run_falcon_func("falcon_default_lct_get", NULL, default_lct, sizeof(default_lct));

	// Main Loop
	while (1) {
		if (logflag < 5) {
			logflag++;
		} else {
			vlandebug[0] = '\0';
		}

		sig_status();
		tx_status();

		sleep(1);
	}

	return 0;
}

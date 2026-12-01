/*
 * vlanexec.c - vlanexec.sh 1:1 C 实现 (使用 shell_is_enabled)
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
#include <ctype.h>

#define ONU			"/opt/lantiq/bin/onu"
#define OMCI			"/opt/lantiq/bin/omci_pipe"
#define OMCI_SIMULATE  "/opt/lantiq/bin/omci_simulate_sh"
#define GTOP			"/opt/lantiq/bin/gtop"
#define OTOP			"/opt/lantiq/bin/otop"
#define OPTIC		  "/opt/lantiq/bin/optic"

/* ---------- 全局状态（对应脚本变量） ---------- */
static int initflag;
static int totalizerflag;
static int collectflag;
static int stateflag;
static int logflag;
static int rebootwaitnum;
static int reboottrynum;
static char tryreboot[32];
static char totalrebootwait[32];
static char totalreboottry[32];
static char rebootlog[32];
static char uvlan[64];
static char mtvlan[64];
static char tvlan[256];
static char mvlan[64];
static char mvlansource[64];
static char igmpversion[32];
static char forcemerule[32];
static char forceme309[32];
static char forceuvlan[32];

/* vlandebug 开关 (全局非 static) */
char vlandebug[32];

static char olt_type[32];
static int pptp_uni_bridge;
static int me171;
static int me309;

static char cmd_buf[SHELL_CMD_BUF];
static char line_buf[SHELL_LINE_MAX];
static char small_buf[128];

static void logger_vlanexec(const char *msg)
{
	if (logflag >= 5) return;
	char log_cmd[SHELL_CMD_BUF];
	snprintf(log_cmd, sizeof(log_cmd), "logger -t \"[vlanexec]\" \"%s\"", msg);
	system(log_cmd);
}

static void logger_vlan(const char *msg)
{
	if (logflag >= 5) return;
	char log_cmd[SHELL_CMD_BUF];
	snprintf(log_cmd, sizeof(log_cmd), "logger -t \"[vlan]\" \"%s\"", msg);
	system(log_cmd);
}

static void write_me171_rule(int instance, const char *rule_hex)
{
	if (instance < 0) {
		return;
	}

	snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 171 %d 6 %s", OMCI, instance, rule_hex);
	shell_run_cmd_no_capture(cmd_buf);

	char log_cmd[512];
	shell_run_cmd_no_capture(log_cmd);
}

/* ---------- status ---------- */
static char status_char(void)
{
	snprintf(cmd_buf, sizeof(cmd_buf), "%s ploamsg", ONU);
	if (shell_run_cmd(cmd_buf, cmd_buf, sizeof(cmd_buf)) != 0) {
		logger_vlanexec("Error executing ploamsg");
		return 0;
	}
	const char *p = strstr(cmd_buf, "curr_state=");
	if (p) {
		p += 11;
		if (*p >= '0' && *p <= '9') return *p;
	}
	return shell_char_at(cmd_buf, 24);
}

static char optic_char(void)
{
	snprintf(cmd_buf, sizeof(cmd_buf), "%s bosa_rx_status_get", OPTIC);
	if (shell_run_cmd(cmd_buf, cmd_buf, sizeof(cmd_buf)) != 0) {
		logger_vlanexec("Error executing bosa_rx_status_get");
		return 0;
	}
	const char *p = strstr(cmd_buf, "loss_of_signal=");
	if (p) {
		p += 15;
		if (*p >= '0' && *p <= '2') return *p;
	}
	return shell_char_at(cmd_buf, 166);
}

/* ---------- reboottry ---------- */
static void reboottry_fn(void)
{
	int total_try = atoi(totalreboottry);
	if (reboottrynum >= total_try) return;

	if (shell_is_enabled(rebootlog)) {
		shell_run_cmd_no_capture("/opt/lantiq/bin/debug");
		shell_run_cmd_no_capture("cp /tmp/log/one_click /root 2>/dev/null");
	}

	reboottrynum++;
	snprintf(cmd_buf, sizeof(cmd_buf), "fw_setenv reboottry %d", reboottrynum);
	shell_run_cmd_no_capture(cmd_buf);
	shell_run_cmd_no_capture("fw_setenv rebootcause 1");
	shell_run_cmd_no_capture("reboot -f");
	exit(0);
}

static void resetreboottry(void)
{
	shell_run_cmd_no_capture("fw_setenv reboottry 0");
}

static void rest(void)
{
	int time_sec = (stateflag < 20) ? 5 : 15;
	sleep((unsigned)time_sec);
}

static void resetrebootwait_fn(void)
{
	rebootwaitnum = 0;
}

/* ---------- oltstatus ---------- */
static void oltstatus1_fn(void)
{
	if (!shell_file_exists("/tmp/oltstatus1"))
		shell_write_file("/tmp/oltstatus1", "0");

	shell_read_file("/tmp/oltstatus1", line_buf, sizeof(line_buf));
	shell_trim(line_buf);
	int last_count = atoi(line_buf);

	int current_count = shell_cmd_grep_count("dmesg", "FSM O5");

	if (current_count > last_count) {
		logger_vlanexec("FSM O5 detected ...");
		totalizerflag++;
	}

	if (current_count != last_count) {
		snprintf(cmd_buf, sizeof(cmd_buf), "%d", current_count);
		shell_write_file("/tmp/oltstatus1", cmd_buf);
	}
}

static void oltstatus2_fn(void)
{
	char line_buf[32] = {0};
	if (shell_read_file("/tmp/oltstatus2", line_buf, sizeof(line_buf)) < 0) {
		strcpy(line_buf, "0");
	}
	shell_trim(line_buf);
	int last_count = atoi(line_buf);

	int current_count = shell_cmd_grep_count("dmesg", "PLOAM Rx - message lost");

	if (current_count > last_count) {
		logger_vlanexec("PLOAM Rx - message lost detected ...");
		totalizerflag++;
	}

	if (current_count != last_count) {
		char cmd_buf[32];
		snprintf(cmd_buf, sizeof(cmd_buf), "%d", current_count);
		shell_write_file("/tmp/oltstatus2", cmd_buf);
	}
}

/* ---------- resetparameter ---------- */
static void resetparameter(void)
{
	initflag = 0;
	totalizerflag = 0;
	stateflag = 0;
	shell_ls_grep("/tmp", "uvlandata", small_buf, sizeof(small_buf));
	if (small_buf[0]) {
		snprintf(cmd_buf, sizeof(cmd_buf), "rm -f /tmp/uvlandata");
		shell_run_cmd_no_capture(cmd_buf);
	}
	shell_ls_grep("/tmp", "mvlandata", small_buf, sizeof(small_buf));
	if (small_buf[0]) {
		shell_run_cmd_no_capture("rm -f /tmp/mvlandata");
	}
	shell_ls_grep("/tmp", "mvlansourcedata", small_buf, sizeof(small_buf));
	if (small_buf[0]) {
		shell_run_cmd_no_capture("rm -f /tmp/mvlansourcedata");
	}
	shell_ls_grep("/tmp", "mibcounter", small_buf, sizeof(small_buf));
	if (small_buf[0]) {
		shell_run_cmd_no_capture("rm -f /tmp/mibcounter");
	}
	int tvlannum = shell_count_char(tvlan, ':');
	for (int i = 1; i <= tvlannum; i++) {
		int tvlanseqa = i;
		int tvlanseqb = i;
		snprintf(small_buf, sizeof(small_buf), "vlan%d", tvlanseqa);
		shell_ls_grep("/tmp", small_buf, line_buf, sizeof(line_buf));
		if (!line_buf[0]) {
			snprintf(small_buf, sizeof(small_buf), "vlan%d", tvlanseqb);
			shell_ls_grep("/tmp", small_buf, line_buf, sizeof(line_buf));
		}
		if (line_buf[0]) {
			snprintf(cmd_buf, sizeof(cmd_buf), "rm -f /tmp/vlan%d /tmp/vlan%d", tvlanseqa, tvlanseqb);
			shell_run_cmd_no_capture(cmd_buf);
		}
	}
}

/* ---------- olttype ---------- */
static void olttype_fn(void)
{
	for (int i = 0; i < 30; i++) {
		snprintf(cmd_buf, sizeof(cmd_buf), "%s meadg 131 0 1", OMCI);
		shell_run_cmd(cmd_buf, cmd_buf, sizeof(cmd_buf));
		shell_line_n(cmd_buf, 1, line_buf, sizeof(line_buf));
		shell_meadg_attr(line_buf, olt_type, sizeof(olt_type));
		shell_remove_whitespace(olt_type);
		if (!olt_type[0]) strcpy(olt_type, "20202020");

		snprintf(cmd_buf, sizeof(cmd_buf), "%s meadg 45 1 1", OMCI);
		shell_run_cmd(cmd_buf, cmd_buf, sizeof(cmd_buf));
		shell_line_n(cmd_buf, 1, line_buf, sizeof(line_buf));
		shell_meadg_attr(line_buf, small_buf, sizeof(small_buf));
		shell_remove_whitespace(small_buf);

		if (strcmp(olt_type, "20202020") != 0 && small_buf[0]) {
			break;
		}
		logger_vlanexec("olt type and spanning tree not detected, waiting ...");
		sleep(2);
	}
	snprintf(cmd_buf, sizeof(cmd_buf), "olt type:%s", olt_type);
	shell_write_file("/tmp/collect", cmd_buf);
}

/* ---------- extendvlan ---------- */
static void extendvlan_fn(void)
{
	snprintf(cmd_buf, sizeof(cmd_buf), "%s md", OMCI);
	shell_run_cmd(cmd_buf, cmd_buf, sizeof(cmd_buf));
	shell_grep_first_line(cmd_buf, "Extended VLAN conf data", line_buf, sizeof(line_buf));
	if (!line_buf[0]) {
		shell_append_file("/tmp/collect", "\nextendvlan null");
		return;
	}
	shell_md_instance(line_buf, small_buf, sizeof(small_buf));
	shell_trim(small_buf);
	snprintf(line_buf, sizeof(line_buf), "\nextendvlan instance:%s", small_buf[0] ? small_buf : "?");
	shell_append_file("/tmp/collect", line_buf);
}

/* ---------- bridgeget ---------- */
static void bridgeget_fn(void)
{
	static char md_buf[SHELL_CMD_BUF];
	snprintf(cmd_buf, sizeof(cmd_buf), "%s md", OMCI);
	shell_run_cmd(cmd_buf, md_buf, sizeof(md_buf));
	int number = shell_grep_count(md_buf, "Bridge config data");
	snprintf(line_buf, sizeof(line_buf), "\nbridge number is:%d", number);
	shell_append_file("/tmp/collect", line_buf);

	const char *p = md_buf;
	while (*p) {
		const char *eol = strchr(p, '\n');
		size_t len = eol ? (size_t)(eol - p) : strlen(p);
		if (len >= sizeof(line_buf)) len = sizeof(line_buf) - 1;
		memcpy(line_buf, p, len);
		line_buf[len] = '\0';
		if (strstr(line_buf, "Bridge port config data")) {
			shell_md_instance(line_buf, small_buf, sizeof(small_buf));
			shell_trim(small_buf);
			if (!small_buf[0]) { if (eol) p = eol + 1; else break; continue; }
			int inst = atoi(small_buf);
			snprintf(cmd_buf, sizeof(cmd_buf), "%s meadg 47 %d 3", OMCI, inst);
			shell_run_cmd(cmd_buf, cmd_buf, sizeof(cmd_buf));
			shell_line_n(cmd_buf, 1, line_buf, sizeof(line_buf));
			shell_meadg_attr(line_buf, small_buf, sizeof(small_buf));
			shell_remove_whitespace(small_buf);
			char me47_tptype[32];
			strncpy(me47_tptype, small_buf, sizeof(me47_tptype) - 1);
			me47_tptype[sizeof(me47_tptype)-1] = '\0';

			snprintf(cmd_buf, sizeof(cmd_buf), "%s meadg 47 %d 4", OMCI, inst);
			shell_run_cmd(cmd_buf, cmd_buf, sizeof(cmd_buf));
			shell_line_n(cmd_buf, 1, line_buf, sizeof(line_buf));
			shell_meadg_attr(line_buf, small_buf, sizeof(small_buf));
			shell_remove_whitespace(small_buf);
			char me47_tpptr[32];
			strncpy(me47_tpptr, small_buf, sizeof(me47_tpptr) - 1);
			me47_tpptr[sizeof(me47_tpptr)-1] = '\0';

			snprintf(line_buf, sizeof(line_buf), "\nBridge port config data:%s,%s", me47_tptype, me47_tpptr);
			shell_append_file("/tmp/collect", line_buf);
			if (strcmp(me47_tptype, "01") == 0 && strcmp(me47_tpptr, "0101") == 0) {
				shell_append_file("/tmp/collect", "\npptp uni brige port already created");
				return;
			}
			if (strcmp(me47_tptype, "0b") == 0) {
				shell_append_file("/tmp/collect", "\nveip bridge port created");
				return;
			}
		}
		if (!eol) break;
		p = eol + 1;
	}
	shell_append_file("/tmp/collect", "\nwarning: pptp uni brige port or veip bridge port not created!!!!");
}

/* ---------- collect ---------- */
static void collect_fn(void)
{
	olttype_fn();
	extendvlan_fn();
	bridgeget_fn();
}

/* ---------- mibdata ---------- */
static void mibdata_fn(void)
{
	shell_ls_grep("/tmp", "mibcounter", small_buf, sizeof(small_buf));
	if (!small_buf[0]) {
		snprintf(cmd_buf, sizeof(cmd_buf), "%s meadg 2 0 1", OMCI);
		shell_run_cmd(cmd_buf, cmd_buf, sizeof(cmd_buf));
		shell_line_n(cmd_buf, 1, line_buf, sizeof(line_buf));
		shell_meadg_attr(line_buf, small_buf, sizeof(small_buf));
		shell_remove_whitespace(small_buf);
		shell_write_file("/tmp/mibcounter", small_buf);
	} else {
		snprintf(cmd_buf, sizeof(cmd_buf), "%s meadg 2 0 1", OMCI);
		shell_run_cmd(cmd_buf, cmd_buf, sizeof(cmd_buf));
		shell_line_n(cmd_buf, 1, line_buf, sizeof(line_buf));
		shell_meadg_attr(line_buf, small_buf, sizeof(small_buf));
		shell_remove_whitespace(small_buf);
		shell_read_file("/tmp/mibcounter", line_buf, sizeof(line_buf));
		shell_trim(line_buf);
		if (strcmp(small_buf, line_buf) != 0) {
			logger_vlanexec("mib data unsync");
			shell_write_file("/tmp/mibcounter", small_buf);
			totalizerflag++;
		}
	}
}

/* ---------- mecounter ---------- */
static void mecounter_fn(void)
{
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

/* ---------- me171create ---------- */
static void me171create_fn(int createflag)
{
	 me171 = -1;
	 int me171_line_count = 0;
	 int first_instance = -1;
	 int matched_instance = -1;

	 FILE *fp = popen(OMCI " md", "r");
	 if (fp) {
		  char line[SHELL_LINE_MAX];
		  while (fgets(line, sizeof(line), fp)) {
				if (strstr(line, "Extended VLAN conf data")) {
					 me171_line_count++;

					 shell_md_instance(line, small_buf, sizeof(small_buf));
					 shell_trim(small_buf);

					 if (small_buf[0]) {
						  int current_id = (int)strtol(small_buf, NULL, 0);
						  if (first_instance == -1) {
								first_instance = current_id;
						  }

						  char check_cmd[256];
						  char check_res[1024];
						  snprintf(check_cmd, sizeof(check_cmd), "%s meadg 171 %d 7", OMCI, current_id);
						  shell_run_cmd(check_cmd, check_res, sizeof(check_res));

						  char attr_line[256];
						  shell_line_n(check_res, 1, attr_line, sizeof(attr_line));
						  shell_meadg_attr(attr_line, small_buf, sizeof(small_buf));
						  shell_remove_whitespace(small_buf);

						  if (strcmp(small_buf, "0101") == 0) {
								matched_instance = current_id;
						  }
					 }
				}
		  }
		  pclose(fp);
	 }

	 if (matched_instance != -1) {

		  me171 = matched_instance;
	 } else {

		  me171 = first_instance;
	 }

	 if (me171 != -1 && shell_is_enabled(vlandebug) && logflag < 5) {
		  snprintf(line_buf, sizeof(line_buf), "me171 value: %d", me171);
		  logger_vlan(line_buf);
	 }

	int me47_instance = pptp_uni_bridge;

	if (createflag == 0) {
		if (me171 < 0 && shell_is_enabled(vlandebug))
			logger_vlan("me171 value should not be null.");
	} else if (createflag == 1) {
		if (me171 < 0) {
			char me171_instance_3[32];
			snprintf(me171_instance_3, sizeof(me171_instance_3), "%02x %02x", (me47_instance >> 8) & 0xFF, me47_instance & 0xFF);

			char src[32], dst[32];
			if (shell_read_file_line_n("/etc/me171", 2, line_buf, sizeof(line_buf)) == 0) {
				shell_substr(line_buf, 43, 50, src, sizeof(src));
				snprintf(dst, sizeof(dst), "ab %s", me171_instance_3);

				snprintf(cmd_buf, sizeof(cmd_buf), "sed -i 's/%s/%s/g' /etc/me171", src, dst);
				shell_run_cmd_no_capture(cmd_buf);

				snprintf(cmd_buf, sizeof(cmd_buf), "%s /etc/me171", OMCI_SIMULATE);
				shell_run_cmd_no_capture(cmd_buf);

				sleep(5);
				mecounter_fn();
			}

			if (shell_is_enabled(vlandebug)) {
				snprintf(line_buf, sizeof(line_buf), "me171 value: %d, creating ...", me47_instance);
				logger_vlan(line_buf);
			}
			me171 = me47_instance;
		}
	} else {
		if (shell_is_enabled(vlandebug))
			logger_vlan("create me171 value error.");
	}
}

/* ---------- me47pptpunibridge ---------- */
static void me47pptpunibridge_fn(void)
{
	static char md_buf2[SHELL_CMD_BUF];
	char instance_list[256] = {0};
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

			if (!small_buf[0]) {
				if (!eol) break;
				p = eol + 1;
				continue;
			}

			if (strlen(instance_list) + strlen(small_buf) + 2 < sizeof(instance_list)) {
				if (instance_list[0]) strcat(instance_list, " ");
				strcat(instance_list, small_buf);
			}

			int i = atoi(small_buf);

			if (found_target_id == -1) {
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

				if (strcmp(me47_tptype, "01") == 0 && strcmp(me47_tpptr, "0101") == 0) {
					found_target_id = i;
				}
			}
		}
		if (!eol) break;
		p = eol + 1;
	}

	if (shell_is_enabled(vlandebug)) {
		snprintf(line_buf, sizeof(line_buf), "me47_instance_number: %s", instance_list);
		logger_vlan(line_buf);
	}

	if (found_target_id != -1) {
		if (shell_is_enabled(vlandebug)) {
			snprintf(line_buf, sizeof(line_buf), "pptp uni bridge port: %d existed.", found_target_id);
			logger_vlan(line_buf);
		}
		pptp_uni_bridge = found_target_id;
		snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 47 %d 3 1", OMCI, found_target_id);
		shell_run_cmd_no_capture(cmd_buf);
		snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 47 %d 4 01 01", OMCI, found_target_id);
		shell_run_cmd_no_capture(cmd_buf);
		snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 47 %d 7 %s", OMCI, found_target_id, spanning_tree);
		shell_run_cmd_no_capture(cmd_buf);
		return;
	}

	snprintf(cmd_buf, sizeof(cmd_buf), "%s meadg 47 1 3", OMCI);
	shell_run_cmd(cmd_buf, cmd_buf, sizeof(cmd_buf));
	shell_line_n(cmd_buf, 1, line_buf, sizeof(line_buf));
	shell_meadg_attr(line_buf, small_buf, sizeof(small_buf));
	if (small_buf[0]) {
		snprintf(cmd_buf, sizeof(cmd_buf), "%s med 47 1", OMCI);
		shell_run_cmd_no_capture(cmd_buf);
	}

	snprintf(cmd_buf, sizeof(cmd_buf), "%s md", OMCI);
	shell_run_cmd(cmd_buf, cmd_buf, sizeof(cmd_buf));
	shell_grep_last_line(cmd_buf, "Bridge config data", line_buf, sizeof(line_buf));
	shell_md_instance(line_buf, small_buf, sizeof(small_buf));
	shell_trim(small_buf);

	int bridge_instance = atoi(small_buf);
	if (bridge_instance <= 0) bridge_instance = 1;

	if (shell_is_enabled(vlandebug))
		logger_vlan("no pptp uni bridge port, creating it and instance is fixed 1.");

	char st2[8];
	shell_substr(spanning_tree, 2, 3, st2, sizeof(st2));
	if (!st2[0]) strcpy(st2, "00");

	snprintf(cmd_buf, sizeof(cmd_buf), "%s mec 47 1 %d 1 1 257 0 1 %s 1 1", OMCI, bridge_instance, st2);
	shell_run_cmd_no_capture(cmd_buf);

	pptp_uni_bridge = 1;
}

/* ---------- tptypealcl ---------- */
static void tptypealcl_fn(void)
{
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
			if (strcmp(me47_tptype, "01") == 0 && strcmp(me47_tpptr, "0101") == 0) {
				if (shell_is_enabled(vlandebug)) {
					snprintf(line_buf, sizeof(line_buf), "pptp uni bridge port: %d existed.", i);
					logger_vlan(line_buf);
				}
				// [修正] 使用 shell_is_enabled
				if (shell_is_enabled(forcemerule)) {
					snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 47 %d 3 1", OMCI, i);
					shell_run_cmd_no_capture(cmd_buf);
					snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 47 %d 4 01 01", OMCI, i);
					shell_run_cmd_no_capture(cmd_buf);
				}
				snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 47 %d 7 %s", OMCI, i, spanning_tree);
				shell_run_cmd_no_capture(cmd_buf);
				pptp_uni_bridge = i;
				return;
			}
			if (strcmp(me47_tptype, "0b") == 0) {
				snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 47 %d 3 1", OMCI, i);
				shell_run_cmd_no_capture(cmd_buf);
				snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 47 %d 4 01 01", OMCI, i);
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

/* ---------- me309create ---------- */
static void me309create_fn(void)
{
	int me309line = 0;
	small_buf[0] = '\0';

	// [终极修复] 使用 popen 流式读取超长列表，绝不截断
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
		sleep(5);
	} else {
		if (shell_is_enabled(vlandebug))
			logger_vlan("me309 rule existed.");
		me309 = atoi(small_buf);
		int igmp = igmpversion[0] ? atoi(igmpversion) : 3;
		snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 309 %d 1 0%d", OMCI, me309, igmp);
		shell_run_cmd_no_capture(cmd_buf);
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
	const char *end_mark	= " 6 Associated ME ptr";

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

/* ---------- me171rulecheck ---------- */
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

/* ---------- meruleset ---------- */
static void meruleset_fn(void)
{
	const char *hw = "48575443";
	const char *alcl = "414c434c";
	const char *zte = "5a544547";
	if (strcmp(olt_type, "20202020") == 0) {
		snprintf(cmd_buf, sizeof(cmd_buf), "%s meadg 131 0 1", OMCI);
		shell_run_cmd(cmd_buf, cmd_buf, sizeof(cmd_buf));
		shell_line_n(cmd_buf, 1, line_buf, sizeof(line_buf));
		shell_meadg_attr(line_buf, olt_type, sizeof(olt_type));
		shell_remove_whitespace(olt_type);
		snprintf(cmd_buf, sizeof(cmd_buf), "olt type:%s", olt_type);
		shell_write_file("/tmp/collect", cmd_buf);
	}
	if (shell_is_enabled(vlandebug)) {
		snprintf(line_buf, sizeof(line_buf), "olt type:%s", olt_type);
		logger_vlan(line_buf);
	}
	if (strcmp(olt_type, hw) == 0) {
		me47pptpunibridge_fn();
		me171create_fn(0);
		me171rulecheck_fn();
	} else if (strcmp(olt_type, alcl) == 0) {
		tptypealcl_fn();
		me171create_fn(1);
	} else if (strcmp(olt_type, zte) == 0) {
		me47pptpunibridge_fn();
		me171create_fn(1);
	} else {
		me47pptpunibridge_fn();
		me171create_fn(1);
	}
}

/* ---------- uvlanset ---------- */
static void uvlanset_fn(void)
{
	char uvlan_last[64] = {0};
	shell_read_file_line_n("/tmp/uvlan_last", 1, uvlan_last, sizeof(uvlan_last));

	if (!uvlan[0]) {
		if (uvlan_last[0]) {
			if (shell_is_enabled(vlandebug) && logflag < 5)
				logger_vlan("uvlan config removed, cleaning up...");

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
		if (shell_is_enabled(vlandebug) && logflag < 5) {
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
		snprintf(match171, sizeof(match171),
				 "f8 00 00 00 f8 00 00 00 00 0f 80 00 00 00 %02x %02x",
				 (tmp171 >> 8) & 0xFF, tmp171 & 0xFF);
		snprintf(word_grep, sizeof(word_grep),
				 "0xf8 0x00 0x00 0x00 0xf8 0x00 0x00 0x00 0x00 0x0f 0x80 0x00 0x00 0x00 0x%02x 0x%02x",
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
		if (shell_is_enabled(vlandebug) && logflag < 5)
			logger_vlan("uvlan rule match or force uvlan not enabled.");
	} else {
		if (shell_is_enabled(vlandebug) && logflag < 5) {
			snprintf(cmd_buf, sizeof(cmd_buf), "uvlan %s configuring ...", uvlan);
			logger_vlan(cmd_buf);
		}

		if (me171 >= 0) {
			snprintf(cmd_buf, sizeof(cmd_buf), "%s meads 171 %d 6 %s", OMCI, me171, match171);
			shell_run_cmd_no_capture(cmd_buf);
		}
	}
}

/* ---------- mvlanset ---------- */
static void mvlanset_fn(void)
{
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
		if (shell_is_enabled(vlandebug) && logflag < 5) logger_vlan("mvlan configuring.");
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

		if (shell_is_enabled(vlandebug) && logflag < 5) {
			snprintf(line_buf, sizeof(line_buf), "got muticast gem tp, muticast port: %s, configuring ...", muti_port);
			logger_vlan(line_buf);
		}

		snprintf(cmd_buf, sizeof(cmd_buf),
			"%s meads 309 %d 7 40 00 %s %s 00 00 00 00 e0 00 01 00 ef ff ff ff 00 00 00 00 00 00",
			OMCI, me309, muti_port, sb309);
		shell_run_cmd_no_capture(cmd_buf);
	}
}

/* ---------- mtvlanset ---------- */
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

/* ---------- vlantransset ---------- */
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
					snprintf(line_buf, sizeof(line_buf), "vlantrans group %d removed from config, deleting hardware rule for VLAN %s", group_idx, old_vlan_val);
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
		if (strchr(line_buf, '@'))
			shell_field(line_buf, '@', 2, prioritya, sizeof(prioritya));
		else
			prioritya[0] = '\0';

		shell_field2(tvlan, ',', i, ':', 2, line_buf, sizeof(line_buf));
		if (strchr(line_buf, '@'))
			shell_field(line_buf, '@', 2, priorityb, sizeof(priorityb));
		else
			priorityb[0] = '\0';

		int tvlanseqa = i + (i - 1); // 1, 3, 5...
		int tvlanseqb = i + i;       // 2, 4, 6...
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
		snprintf(wordset, sizeof(wordset),
				 "f8 00 00 00 %x%01x %02x %x0 00 40 0f 00 00 00 0%x %02x %02x",
				 pa, (val_a >> 12) & 0xF, (val_a >> 4) & 0xFF, val_a & 0xF,
				 b_prio, b_high, b_low);

		snprintf(word_grep, sizeof(word_grep),
				 "0xf8 0x00 0x00 0x00 0x%x%01x 0x%02x 0x%x0 0x00 0x40 0x0f 0x00 0x00 0x00 0x0%x 0x%02x 0x%02x",
				 pa, (val_a >> 12) & 0xF, (val_a >> 4) & 0xFF, val_a & 0xF,
				 b_prio, b_high, b_low);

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

/* ---------- main_loop ---------- */
static void main_loop(void)
{
	char state = status_char();
	char sigstate = optic_char();

	static char last_state = '\0';

	if (state != last_state) {
		logflag = 0;
		initflag = 0;
		last_state = state;

		if (state == '5') {
			logger_vlanexec("ONU reached O5 state, starting configuration...");
		}
	}

	if (state != '5') {
		resetparameter();
		logflag = 0;

		int total_wait = atoi(totalrebootwait);
		int total_try = atoi(totalreboottry);
		int try_reboot_enabled = shell_is_enabled(tryreboot);

		if (try_reboot_enabled && total_wait > 0 && total_try > 0 && sigstate != '1' && reboottrynum < total_try) {
			if (rebootwaitnum >= total_wait) {
				 snprintf(line_buf, sizeof(line_buf), "reboot try enabled, total rebootwait times reached, current reboot try times: %d, rebooting ...", reboottrynum);
				 logger_vlanexec(line_buf);
				 reboottry_fn();
			} else {
				 snprintf(line_buf, sizeof(line_buf), "reboot try enabled, current reboot wait times: %d, waiting for reboot ...", rebootwaitnum);
				 logger_vlanexec(line_buf);
				 rebootwaitnum++;
				 rest();
			}
		} else {
			static int offline_log_count = 0;
			if (offline_log_count < 1) {
				if (sigstate == '1') {
					snprintf(line_buf, sizeof(line_buf), "current loss_of_signal state: %c, waiting ...", sigstate);
				} else if (!try_reboot_enabled || total_wait <= 0 || total_try <= 0) {
					 snprintf(line_buf, sizeof(line_buf), "reboot try not enabled or params not set, waiting ...");
				} else {
					 snprintf(line_buf, sizeof(line_buf), "reboot try limit reached, current reboot try times: %d, giving up ...", reboottrynum);
				}
				logger_vlanexec(line_buf);
				offline_log_count++;
			}
			rest();
		}
		return;
	}

	if (stateflag <= 20) stateflag++;

	if (status_char() == '5') {
		if (collectflag < 2) {
			collect_fn();
			collectflag++;
		}

		resetrebootwait_fn();
		resetreboottry();

		if (logflag >= 5) {
			vlandebug[0] = '\0';
		}

		mibdata_fn();
		oltstatus1_fn();
		oltstatus2_fn();

		if (initflag < 5) {
			meruleset_fn();
			uvlanset_fn();
			mvlanset_fn();
			mtvlanset_fn();
			vlantransset_fn();

			initflag++;

			if (logflag < 5) {
				logflag++;
			}

		} else if (totalizerflag >= 1) {
			totalizerflag = 0;
			logflag = 0;
			initflag = 0;

			shell_uci_get("gpon.onu.vlandebug", vlandebug, sizeof(vlandebug));

			meruleset_fn();
			uvlanset_fn();
			mvlanset_fn();
			mtvlanset_fn();
			vlantransset_fn();

		}
		rest();
	}
}

int main(int argc, char **argv)
{
	(void)argc;
	(void)argv;
	initflag = 0;
	totalizerflag = 0;
	collectflag = 0;
	stateflag = 0;
	logflag = 0;
	rebootwaitnum = 0;
	me171 = -1;
	me309 = -1;
	pptp_uni_bridge = 0;

	shell_read_file("/tmp/reboottrynum", small_buf, sizeof(small_buf));
	shell_trim(small_buf);
	reboottrynum = small_buf[0] ? atoi(small_buf) : 0;

	shell_uci_get("gpon.onu.tryreboot", tryreboot, sizeof(tryreboot));
	shell_uci_get("gpon.onu.totalrebootwait", totalrebootwait, sizeof(totalrebootwait));
	shell_uci_get("gpon.onu.totalreboottry", totalreboottry, sizeof(totalreboottry));
	shell_uci_get("gpon.onu.rebootlog", rebootlog, sizeof(rebootlog));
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

	for (;;)
		main_loop();
	return 0;
}

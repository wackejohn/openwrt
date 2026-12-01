/*
 * config_onu.c - config_onu.sh 1:1 Fully Refactored Modular C Implementation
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
#include <syslog.h>

#define ONU_BIN         "/opt/lantiq/bin/onu"

/* Buffers */
static char cmd_buf[SHELL_CMD_BUF];
static char line_buf[SHELL_LINE_MAX];

/* 调试开关 */
char vlandebug[32] = "";

/* ========================================================================== *
 * 基础工具函数模块                               *
 * ========================================================================== */

static void logger(const char *msg)
{
    syslog(LOG_NOTICE, "[config_onu] %s", msg);
}

static void hex_to_ascii(const char *hex, char *out, size_t out_size)
{
    out[0] = '\0';
    if (!hex) return;
    size_t i = 0, j = 0;
    size_t len = strlen(hex);
    while (i < len && j < out_size - 1) {
        char tmp[3] = { hex[i], hex[i+1], '\0' };
        long val = strtol(tmp, NULL, 16);
        out[j++] = (char)val;
        i += 2;
    }
    out[j] = '\0';
}

static void str_to_upper(char *str)
{
    if (!str) return;
    for (; *str; ++str) *str = toupper((unsigned char)*str);
}

static int patch_file(const char *path, long offset, const char *data, size_t data_len)
{
    FILE *f = fopen(path, "r+b");
    if (!f) return -1;
    if (fseek(f, offset, SEEK_SET) != 0) {
        fclose(f);
        return -1;
    }
    fwrite(data, 1, data_len, f);
    fclose(f);
    return 0;
}

static int is_nokia_device(void)
{
    char env_val[256];
    if (shell_fw_getenv("ver", env_val, sizeof(env_val)) == 0 && strstr(env_val, "2015.04") != NULL) {
        return 1;
    }
    return 0;
}

/* 统一管理 SFP EEPROM 的条件写入 (专用于 LOID, 密码等) */
static void update_sfp_i2c(int eeprom_offset, const char *new_val, const char *old_val, const char *name, int is_init_mode)
{
    if (is_init_mode) {
        // 开机 init 模式：只要非空就下发，为空则跳过
        if (new_val[0]) {
            snprintf(cmd_buf, sizeof(cmd_buf), "Setting %s: %s.", name, new_val);
            logger(cmd_buf);
            shell_sfp_i2c_set(eeprom_offset, new_val);
        }
    } else {
        // Web 提交 set 模式：
        if (new_val[0]) {
            // 有值且发生变化，则下发
            if (!old_val || strcmp(new_val, old_val) != 0) {
                snprintf(cmd_buf, sizeof(cmd_buf), "Setting %s: %s.", name, new_val);
                logger(cmd_buf);
                shell_sfp_i2c_set(eeprom_offset, new_val);
            }
        } else {
            // 原版逻辑的灵魂：用户留空，则无条件执行底层清空
            snprintf(cmd_buf, sizeof(cmd_buf), "Clearing %s.", name);
            logger(cmd_buf);
            shell_sfp_i2c_set(eeprom_offset, "");
        }
    }
}

/* 统一获取及格式化 SN 和 VendorID */
static void get_device_info(char *sn_out, char *vendor_out, int *nserial_changed)
{
    char nSerial[64], nSerial_old[64];
    shell_uci_get("gpon.onu.nSerial", nSerial, sizeof(nSerial));

    // 处理 16 字节超长序列号
    if (strlen(nSerial) == 16) {
        char part_a_hex[9], part_a[9], part_b[9];
        strncpy(part_a_hex, nSerial, 8); part_a_hex[8] = '\0';
        hex_to_ascii(part_a_hex, part_a, sizeof(part_a));
        strncpy(part_b, nSerial + 8, 8); part_b[8] = '\0';
        snprintf(sn_out, 64, "%s%s", part_a, part_b);
        if (vendor_out) strncpy(vendor_out, part_a, 64);
    } else {
        strncpy(sn_out, nSerial, 64);
        if (vendor_out && nSerial[0]) {
            strncpy(vendor_out, nSerial, 4);
            vendor_out[4] = '\0';
        }
    }

    if (nserial_changed) {
        *nserial_changed = 0;
        shell_fw_getenv("nSerial", nSerial_old, sizeof(nSerial_old));
        char up_new[64], up_old[64];
        strcpy(up_new, sn_out); str_to_upper(up_new);
        strcpy(up_old, nSerial_old); str_to_upper(up_old);
        if (up_new[0] && strcmp(up_new, up_old) != 0) {
            *nserial_changed = 1;
        }
    }
}

/* ========================================================================== *
 * 细粒度原子化功能模块 (可独立调用)                   *
 * ========================================================================== */

/* 从环境变量同步配置到 UCI (用于 load 命令) */
static void apply_env_to_uci(void)
{
    char val[128], val_ascii[128];

    // 底层 env 的 nSerial 是原生的 12 位，直接原样同步给 UCI
    if (shell_fw_getenv("nSerial", val, sizeof(val)) == 0) {
        shell_uci_set("gpon.onu.nSerial", val);
        shell_uci_set("gpon.onu.equipment_id", val);

        char vendor_id[5];
        strncpy(vendor_id, val, 4);
        vendor_id[4] = '\0';
        shell_uci_set("gpon.onu.vendor_id", vendor_id);
    }

    if (shell_fw_getenv("omci_loid", val, sizeof(val)) == 0) shell_uci_set("gpon.onu.omci_loid", val);
    if (shell_fw_getenv("omci_lpwd", val, sizeof(val)) == 0) shell_uci_set("gpon.onu.omci_lpwd", val);

    if (shell_fw_getenv("nPassword", val, sizeof(val)) == 0) {
        hex_to_ascii(val, val_ascii, sizeof(val_ascii));
        shell_uci_set("gpon.onu.ploam_password", val_ascii);
    }
    shell_uci_commit("gpon.onu");
}

static void apply_gpon_sn(int is_init_mode)
{
    char sn[64], old_sn[64], raw_sn[64];
    int changed = 0;

    get_device_info(sn, NULL, &changed);
    shell_fw_getenv("nSerial", old_sn, sizeof(old_sn));
    shell_uci_get("gpon.onu.nSerial", raw_sn, sizeof(raw_sn));

    // 【16转12位持久化】：如果用户在 Web 端填了 16 位，强制覆盖回 UCI 保存
    if (raw_sn[0] && strcmp(raw_sn, sn) != 0) {
        snprintf(cmd_buf, sizeof(cmd_buf), "Auto-converting UCI SN to 12-byte: %s", sn);
        logger(cmd_buf);
        shell_uci_set("gpon.onu.nSerial", sn);
        shell_uci_commit("gpon.onu");
    }

    if (is_init_mode) {
        if (sn[0]) {
            snprintf(cmd_buf, sizeof(cmd_buf), "Setting GPON SN: %s.", sn);
            logger(cmd_buf);
            shell_sfp_i2c_set(8, sn);
        }
    } else {
        if (sn[0] && changed) {
            snprintf(cmd_buf, sizeof(cmd_buf), "Setting GPON SN: %s.", sn);
            logger(cmd_buf);
            shell_sfp_i2c_set(8, sn);
        } else if (!sn[0]) {
            logger("Clearing GPON SN.");
            shell_sfp_i2c_set(8, "");
        }
    }
}

static void apply_equipment_id(int is_init_mode)
{
    char sn[64], mib_customized[32], eid[64];
    int changed = 0;
    get_device_info(sn, NULL, &changed);
    shell_uci_get("gpon.onu.mib_customized", mib_customized, sizeof(mib_customized));

    if (!is_init_mode && sn[0] && changed) {
        snprintf(cmd_buf, sizeof(cmd_buf), "Setting Equipment ID: %s.", sn);
        logger(cmd_buf);
        shell_sfp_i2c_set(6, sn);
        shell_uci_set("gpon.onu.equipment_id", sn);
    } else if (sn[0] && strcmp(mib_customized, "1") == 0) {
        shell_uci_get("gpon.onu.equipment_id", eid, sizeof(eid));
        snprintf(cmd_buf, sizeof(cmd_buf), "Setting Equipment ID: %s.", eid);
        logger(cmd_buf);
        shell_sfp_i2c_set(6, eid);
        shell_uci_set("gpon.onu.equipment_id", eid);
    } else if (mib_customized[0] == '\0') {
        logger("Resetting Equipment ID.");
        shell_uci_set("gpon.onu.equipment_id", "MA5671A-G1\\0\\0\\0\\0\\0\\0\\0\\0\\0\\0\\0");
    }
    shell_uci_commit("gpon.onu");
}

static void apply_vendor_id(int is_init_mode)
{
    char sn[64], vid_ext[64], mib_customized[32], vid_uci[64];
    int changed = 0;
    get_device_info(sn, vid_ext, &changed);
    shell_uci_get("gpon.onu.mib_customized", mib_customized, sizeof(mib_customized));

    if (!is_init_mode && sn[0] && changed) {
        snprintf(cmd_buf, sizeof(cmd_buf), "Setting Vendor ID: %s.", vid_ext);
        logger(cmd_buf);
        shell_sfp_i2c_set(7, vid_ext);
        shell_uci_set("gpon.onu.vendor_id", vid_ext);
    } else if (sn[0] && strcmp(mib_customized, "1") == 0) {
        shell_uci_get("gpon.onu.vendor_id", vid_uci, sizeof(vid_uci));
        snprintf(cmd_buf, sizeof(cmd_buf), "Setting Vendor ID: %s.", vid_uci);
        logger(cmd_buf);
        shell_sfp_i2c_set(7, vid_uci);
        shell_uci_set("gpon.onu.vendor_id", vid_uci);
    } else if (mib_customized[0] == '\0') {
        logger("Resetting Vendor ID.");
        shell_uci_set("gpon.onu.vendor_id", "HWTC");
    }
    shell_uci_commit("gpon.onu");
}

static void apply_ont_version(int is_init_mode)
{
    char sn[64], mib_customized[32], ont_version[64];
    int changed = 0;
    get_device_info(sn, NULL, &changed);
    shell_uci_get("gpon.onu.mib_customized", mib_customized, sizeof(mib_customized));
    shell_uci_get("gpon.onu.ont_version", ont_version, sizeof(ont_version));

    if (!is_init_mode && sn[0] && changed) {
        logger("Setting ONT Version.");
        shell_uci_set("gpon.onu.ont_version", "CC4.A\\0\\0\\0\\0\\0\\0\\0\\0");
    } else if (sn[0] && strcmp(mib_customized, "1") == 0) {
        if (ont_version[0]) {
            if (is_init_mode) {
                snprintf(cmd_buf, sizeof(cmd_buf), "Setting ONT Version: %s.", ont_version);
                logger(cmd_buf);
            }
            shell_uci_set("gpon.onu.ont_version", ont_version);
        }
    } else if (mib_customized[0] == '\0') {
        if (!is_init_mode) logger("Resetting ONT Version.");
        shell_uci_set("gpon.onu.ont_version", "CC4.A\\0\\0\\0\\0\\0\\0\\0\\0");
    }
    shell_uci_commit("gpon.onu");
}

static void apply_loid(int is_init_mode)
{
    char val[64], old[64];
    shell_uci_get("gpon.onu.omci_loid", val, sizeof(val));
    shell_fw_getenv("omci_loid", old, sizeof(old));
    update_sfp_i2c(9, val, old, "LOID", is_init_mode);
}

static void apply_loid_password(int is_init_mode)
{
    char val[64], old[64];
    shell_uci_get("gpon.onu.omci_lpwd", val, sizeof(val));
    shell_fw_getenv("omci_lpwd", old, sizeof(old));
    update_sfp_i2c(10, val, old, "LOID Password", is_init_mode);
}

static void apply_ploam_password(int is_init_mode)
{
    char val[64], old[64], hex[128];
    shell_uci_get("gpon.onu.ploam_password", val, sizeof(val));
    shell_fw_getenv("nPassword", hex, sizeof(hex));
    hex_to_ascii(hex, old, sizeof(old));
    update_sfp_i2c(11, val, old, "Ploam Password", is_init_mode);
}

static void apply_lct_ip(void)
{
    char val[32], old[32];
    shell_uci_get("network.lct.ipaddr", val, sizeof(val));
    shell_fw_getenv("ipaddr", old, sizeof(old));
    if (strcmp(val, old) != 0) {
        snprintf(cmd_buf, sizeof(cmd_buf), "Setting IP Address: %s.", val);
        logger(cmd_buf);
        shell_fw_setenv("ipaddr", val);
        shell_uci_set("network.lct.ipaddr", val);
        shell_uci_commit("network.lct");
    }
}

static void apply_lct_gateway(void)
{
    char val[32], old[32];
    shell_uci_get("network.lct.gateway", val, sizeof(val));
    shell_fw_getenv("gatewayip", old, sizeof(old));
    if (strcmp(val, old) != 0) {
        snprintf(cmd_buf, sizeof(cmd_buf), "Setting Gateway IP Address: %s.", val);
        logger(cmd_buf);
        shell_fw_setenv("gatewayip", val);
        shell_uci_set("network.lct.gateway", val);
        shell_uci_commit("network.lct");
    }
}

static void apply_lct_mac(void)
{
    char val[32];
    shell_uci_get("network.lct.macaddr", val, sizeof(val));
    if (val[0]) {
        str_to_upper(val);
        snprintf(cmd_buf, sizeof(cmd_buf), "Setting Lct MAC Address: %s.", val);
        logger(cmd_buf);
        shell_uci_set("network.lct.macaddr", val);
        shell_uci_commit("network.lct");
    }
}

static void apply_lct_proto(void)
{
    char val[32];
    shell_uci_get("network.lct.proto", val, sizeof(val));
    if (strcmp(val, "static") != 0) {
        logger("Setting Lct Proto back to static ...");
        shell_uci_set("network.lct.proto", "static");
        shell_uci_commit("network.lct");
    }
}

static void apply_host_mac(void)
{
    char val[32], old[32];
    shell_uci_get("network.host.macaddr", val, sizeof(val));
    shell_fw_getenv("ethaddr", old, sizeof(old));
    str_to_upper(val); str_to_upper(old);
    if (strcmp(val, old) != 0) {
        snprintf(cmd_buf, sizeof(cmd_buf), "Setting Host MAC Address: %s.", val);
        logger(cmd_buf);
        shell_fw_setenv("ethaddr", val);
        shell_uci_set("network.host.macaddr", val);
        shell_uci_commit("network.host");
    }
}

static void apply_lct_vlan(void)
{
    char lct_vlan[32], lct_vlan_id[32];
    shell_uci_get("network.lct.vlan", lct_vlan, sizeof(lct_vlan));
    shell_uci_get("network.lct.vlan_id", lct_vlan_id, sizeof(lct_vlan_id));

    int target_enable = (strcmp(lct_vlan, "1") == 0) ? 1 : 0;
    int target_vlan = (target_enable && lct_vlan_id[0]) ? atoi(lct_vlan_id) : 0;

    int cur_enable = -1, cur_vlan = -1;
    snprintf(cmd_buf, sizeof(cmd_buf), "%s lanplvcg 0 2>/dev/null", ONU_BIN);
    if (shell_run_cmd(cmd_buf, line_buf, sizeof(line_buf)) == 0) {
        char *en_ptr = strstr(line_buf, "enable=");
        if (en_ptr) cur_enable = atoi(en_ptr + 7);
        char *vid_ptr = strstr(line_buf, "vlan=");
        if (vid_ptr) cur_vlan = atoi(vid_ptr + 5);
    }

    if (target_enable != cur_enable || (target_enable && target_vlan != cur_vlan)) {
        snprintf(cmd_buf, sizeof(cmd_buf), "%s lanplvcs 0 %d %d >/dev/null 2>&1", ONU_BIN, target_enable, target_vlan);
        shell_run_cmd_no_capture(cmd_buf);
        if (target_enable) {
            snprintf(cmd_buf, sizeof(cmd_buf), "Setting LCT VLAN: %d.", target_vlan);
            logger(cmd_buf);
        } else {
            logger("Disabling LCT VLAN.");
        }
    }
}

/* ========================================================================== *
 * 高级特性操作模块                               *
 * ========================================================================== */

static void cmd_update_goi(void)
{
    char *goi_value = malloc(8192);
    char *goi_cur = malloc(8192);
    if (!goi_value || !goi_cur) {
        if (goi_value) free(goi_value);
        if (goi_cur) free(goi_cur);
        return;
    }

    shell_uci_get("gpon.goi.goivalue", goi_value, 8192);
    shell_fw_getenv("goi_config", goi_cur, 8192);

    int valid_format = (strstr(goi_value, "begin-base64 644 goi_config@") != NULL && strstr(goi_value, "@====@") != NULL);


    if (strcmp(goi_cur, goi_value) != 0 && valid_format) {
        shell_run_cmd_no_capture("rm -f /etc/optic/.goi_recovered");

        shell_fw_setenv("goi_config", goi_value);
        logger("GOI config updated successfully.");

        shell_uci_delete("gpon.goi.overwrite");
        shell_uci_delete("gpon.goi.goivalue");
        shell_uci_commit("gpon");
        logger("Cleared goi overwrite and goivalue from UCI.");

    } else {
        logger("Error goi config value or config value no change, will not update!");
    }

    free(goi_value);
    free(goi_cur);
}

static void cmd_switch_image(void)
{
    snprintf(cmd_buf, sizeof(cmd_buf), "cat /proc/mtd | grep image | cut -c 31");
    if (shell_run_cmd(cmd_buf, line_buf, sizeof(line_buf)) == 0) {
        shell_trim(line_buf);
        if (line_buf[0]) {
            char imagenext[2] = { line_buf[0], '\0' };
            shell_fw_setenv("committed_image", imagenext);
            snprintf(cmd_buf, sizeof(cmd_buf), "image%s_is_valid", imagenext);
            shell_fw_setenv(cmd_buf, "1");
            if (is_nokia_device()) shell_fw_setenv("next_active", imagenext);
        }
    }
}

static void cmd_switch_asc(void)
{
    char ascenv[32], asc[32];
    shell_fw_getenv("asc0", ascenv, sizeof(ascenv));
    shell_uci_get("gpon.onu.asc", asc, sizeof(asc));

    if (strcmp(ascenv, "0") != 0 && strcmp(asc, "1") == 0) {
        logger("Enabling TTL console, reboot required ...");
        shell_fw_setenv("asc0", "0");
    }
    if (strcmp(ascenv, "0") == 0 && strcmp(asc, "1") != 0) {
        logger("Disabling TTL console, reboot required ...");
        if (is_nokia_device()) shell_fw_setenv("asc0", "3");
        else shell_fw_setenv("asc0", "1");
    }
}

static void cmd_init_asc(void)
{
    char ascenv[32], asc[32];
    shell_fw_getenv("asc0", ascenv, sizeof(ascenv));
    shell_uci_get("gpon.onu.asc", asc, sizeof(asc));

    if (strcmp(ascenv, "0") == 0 && strcmp(asc, "1") != 0) {
        logger("TTL console enabled, syncing system config ...");
        shell_uci_set("gpon.onu.asc", "1");
        shell_uci_commit("gpon.onu.asc");
    }
    if (strcmp(ascenv, "0") != 0 && strcmp(asc, "1") == 0) {
        logger("TTL console disabled, syncing system config ...");
        shell_uci_delete("gpon.onu.asc");
        shell_uci_commit("gpon.onu.asc");
    }
}

static void cmd_mod_omcid(void)
{
    const char *src_bin = "/opt/lantiq/bin/omcid";
    const char *tmp_bin = "/tmp/omcid";
    const long offset = 316133;
    const size_t patch_len = 58;

    char mod_omcid_flag[32], omcid_version_user[128], patch_data[58], current_data[58];
    shell_uci_get("gpon.onu.mod_omcid", mod_omcid_flag, sizeof(mod_omcid_flag));
    if (mod_omcid_flag[0] == '\0') return;

    shell_uci_get("gpon.onu.omcid_version", omcid_version_user, sizeof(omcid_version_user));
    memset(patch_data, 0, patch_len);
    strncpy(patch_data, omcid_version_user, patch_len);

    int need_patch = 0;
    FILE *f_read = fopen(src_bin, "rb");
    if (f_read) {
        if (fseek(f_read, offset, SEEK_SET) == 0) {
            size_t n = fread(current_data, 1, patch_len, f_read);
            if (n != patch_len || memcmp(current_data, patch_data, patch_len) != 0) need_patch = 1;
        }
        fclose(f_read);
    }
    if (need_patch) {
        snprintf(cmd_buf, sizeof(cmd_buf), "Modding OMCID version: %.58s", patch_data);
        logger(cmd_buf);
        snprintf(cmd_buf, sizeof(cmd_buf), "cp %s %s", src_bin, tmp_bin);
        shell_run_cmd_no_capture(cmd_buf);
        patch_file(tmp_bin, offset, patch_data, patch_len);
        snprintf(cmd_buf, sizeof(cmd_buf), "cp %s %s", tmp_bin, src_bin);
        shell_run_cmd_no_capture(cmd_buf);
        unlink(tmp_bin);
    }
}

static void cmd_restore_omcid(void)
{
    const char *src_bin = "/opt/lantiq/bin/omcid";
    const char *tmp_bin = "/tmp/omcid";
    const long offset = 316133;
    const size_t patch_len = 58;
    const char *default_ver = "6BA1896SPE2C05, internal_version =1620-00802-05-00-000D-01";

    char current_data[58], patch_data[58];
    memset(patch_data, 0, patch_len);
    strncpy(patch_data, default_ver, patch_len);

    int need_restore = 0;
    FILE *f_read = fopen(src_bin, "rb");
    if (f_read) {
        if (fseek(f_read, offset, SEEK_SET) == 0) {
            if (fread(current_data, 1, patch_len, f_read) != patch_len || memcmp(current_data, patch_data, patch_len) != 0) need_restore = 1;
        }
        fclose(f_read);
    }
    if (need_restore) {
        logger("Restoring OMCID to default version ...");
        snprintf(cmd_buf, sizeof(cmd_buf), "cp %s %s", src_bin, tmp_bin);
        shell_run_cmd_no_capture(cmd_buf);
        if (patch_file(tmp_bin, offset, patch_data, patch_len) == 0) {
            snprintf(cmd_buf, sizeof(cmd_buf), "cp %s %s", tmp_bin, src_bin);
            shell_run_cmd_no_capture(cmd_buf);
        }
        unlink(tmp_bin);
    }
}

static void cmd_disable_rx_los(void)
{
    char disable_rx_los_status[32];
    shell_uci_get("gpon.onu.disable_rx_los_status", disable_rx_los_status, sizeof(disable_rx_los_status));

    FILE *f = fopen("/lib/modules/3.10.49/mod_optic.ko", "rb");
    if (!f) return;
    fseek(f, 79687, SEEK_SET);
    unsigned char current_status;
    fread(&current_status, 1, 1, f);
    fclose(f);

    long mod_optic_offset = 79607;
    char patch_val;
    if (strcmp(disable_rx_los_status, "1") == 0 && current_status != 0x00) {
        logger("Disabling rx_los status ...");
        patch_val = 0x00;
    } else if (disable_rx_los_status[0] == '\0' && current_status == 0x00) {
        logger("Enabling rx_los status ...");
        patch_val = 0x01;
        shell_uci_delete("gpon.onu.disable_rx_los_status");
        shell_uci_commit("gpon.onu");
    } else return;

    shell_run_cmd_no_capture("cp /lib/modules/3.10.49/mod_optic.ko /tmp/mod_optic.ko");
    patch_file("/tmp/mod_optic.ko", mod_optic_offset, &patch_val, 1);
    shell_run_cmd_no_capture("cp /tmp/mod_optic.ko /lib/modules/3.10.49/mod_optic.ko");
}

static void cmd_ignore_rx_loss(void)
{
    char ignore_rx_loss[32];
    shell_uci_get("gpon.onu.ignore_rx_loss", ignore_rx_loss, sizeof(ignore_rx_loss));
    if (strcmp(ignore_rx_loss, "1") == 0) {
        logger("Ignoring rx loss message ...");
        shell_run_cmd_no_capture("/opt/lantiq/bin/onu onutms ignore_ploam_rx_loss_enable=1 > /dev/null");
    } else {
        logger("Unignoring rx loss message ...");
        shell_uci_delete("gpon.onu.ignore_rx_loss");
        shell_uci_commit("gpon.onu");
        shell_run_cmd_no_capture("/opt/lantiq/bin/onu onutms ignore_ploam_rx_loss_enable=0 > /dev/null");
    }
}

static void cmd_reboot_cause(void)
{
    char rc[32];
    shell_fw_getenv("rebootcause", rc, sizeof(rc));
    shell_write_file("/tmp/rebootcause", rc);
    shell_fw_setenv("rebootcause", "0");
}

static void cmd_reboot_num(void)
{
    char try_num[32], omcid_num[32];
    if (shell_fw_getenv("reboottry", try_num, sizeof(try_num)) != 0 || try_num[0] == '\0') strcpy(try_num, "0");
    if (shell_fw_getenv("omcidreboot", omcid_num, sizeof(omcid_num)) != 0 || omcid_num[0] == '\0') strcpy(omcid_num, "0");
    shell_write_file("/tmp/reboottrynum", try_num);
    shell_write_file("/tmp/omcidrebootnum", omcid_num);
}

static void cmd_reboot_delay(void)
{
    char direct[32], wait[32];
    shell_uci_get("gpon.onu.rebootdirect", direct, sizeof(direct));
    shell_uci_get("gpon.onu.rebootwait", wait, sizeof(wait));
    if (strcmp(direct, "1") == 0 && wait[0]) {
        logger("Reboot enabled, waiting ...");
        snprintf(cmd_buf, sizeof(cmd_buf), "reboot -f -d %s &", wait);
        shell_run_cmd_no_capture(cmd_buf);
    }
}

static void cmd_factory_reset(void)
{
    logger("Factory Resetting ...");
    shell_sfp_i2c_set(6, "");
    shell_sfp_i2c_set(7, "");
    shell_sfp_i2c_set(8, "");
    shell_sfp_i2c_set(9, "");
    shell_sfp_i2c_set(10, "");
    shell_sfp_i2c_set(11, "");
    shell_fw_setenv("ipaddr", "192.168.1.10");
    shell_fw_setenv("netmask", "255.255.255.0");
    shell_fw_setenv("gatewayip", "192.168.2.0");
    shell_fw_setenv("ethaddr", "ac:9a:96:00:00:00");
}

/* ========================================================================== *
 * 复合批处理逻辑 (对老接口的兼容)                       *
 * ========================================================================== */

static void cmd_set(void) {
    apply_gpon_sn(0);
    apply_equipment_id(0);
    apply_vendor_id(0);
    apply_ont_version(0);
    apply_loid(0);
    apply_loid_password(0);
    apply_ploam_password(0);
}

static void cmd_init(void) {
    apply_gpon_sn(1);
    apply_equipment_id(1);
    apply_vendor_id(1);
    apply_ont_version(1);
    apply_loid(1);
    apply_loid_password(1);
    apply_ploam_password(1);
    shell_uci_delete("gpon.onu.rebootdirect");
    shell_uci_commit("gpon.onu");
}

static void cmd_setip(void) {
    apply_lct_ip();
    apply_lct_gateway();
    apply_lct_mac();
    apply_lct_proto();
    apply_host_mac();
    apply_lct_vlan();
}

/* ========================================================================== *
 * CLI 命令行入口编排器                               *
 * ========================================================================== */

int main(int argc, char **argv)
{
    if (argc < 2) {
        printf("Usage: %s <command>\n", argv[0]);
        return 1;
    }

    shell_uci_get("gpon.onu.vlandebug", vlandebug, sizeof(vlandebug));
    const char *cmd = argv[1];

    /* --- 1. 原版聚合指令 (批量执行) --- */
    if (strcmp(cmd, "load") == 0)             apply_env_to_uci();
    else if (strcmp(cmd, "set") == 0)         cmd_set();
    else if (strcmp(cmd, "init") == 0)        cmd_init();
    else if (strcmp(cmd, "setip") == 0)       cmd_setip();

    /* --- 2. [新增] 细粒度单项配置，支持被外部单独触发 --- */
    else if (strcmp(cmd, "set_gpon_sn") == 0)      apply_gpon_sn(0);
    else if (strcmp(cmd, "set_equip_id") == 0)     apply_equipment_id(0);
    else if (strcmp(cmd, "set_vendor_id") == 0)    apply_vendor_id(0);
    else if (strcmp(cmd, "set_ont_version") == 0)  apply_ont_version(0);
    else if (strcmp(cmd, "set_loid") == 0)         apply_loid(0);
    else if (strcmp(cmd, "set_loid_pwd") == 0)     apply_loid_password(0);
    else if (strcmp(cmd, "set_ploam_pwd") == 0)    apply_ploam_password(0);
    else if (strcmp(cmd, "set_lct_ip") == 0)       apply_lct_ip();
    else if (strcmp(cmd, "set_lct_gw") == 0)       apply_lct_gateway();
    else if (strcmp(cmd, "set_lct_mac") == 0)      apply_lct_mac();
    else if (strcmp(cmd, "set_lct_proto") == 0)    apply_lct_proto();
    else if (strcmp(cmd, "set_host_mac") == 0)     apply_host_mac();
    else if (strcmp(cmd, "set_lct_vlan") == 0)     apply_lct_vlan();

    /* --- 3. 杂项高级指令 --- */
    else if (strcmp(cmd, "update") == 0)      cmd_update_goi();
    else if (strcmp(cmd, "mod") == 0)         cmd_mod_omcid();
    else if (strcmp(cmd, "restore") == 0)     cmd_restore_omcid();
    else if (strcmp(cmd, "ignore") == 0)      cmd_ignore_rx_loss();
    else if (strcmp(cmd, "disable") == 0)     cmd_disable_rx_los();
    else if (strcmp(cmd, "rebootcause") == 0) cmd_reboot_cause();
    else if (strcmp(cmd, "rebootnum") == 0)   cmd_reboot_num();
    else if (strcmp(cmd, "reboot") == 0)      cmd_reboot_delay();
    else if (strcmp(cmd, "switch") == 0)      cmd_switch_image();
    else if (strcmp(cmd, "switchasc") == 0)   cmd_switch_asc();
    else if (strcmp(cmd, "initasc") == 0)     cmd_init_asc();
    else if (strcmp(cmd, "factoryreset") == 0)cmd_factory_reset();
    else {
        printf("Error Command %s\n", cmd);
        return 1;
    }

    return 0;
}

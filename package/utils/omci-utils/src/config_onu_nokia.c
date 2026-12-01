/*
 * config_onu.c - config_onu.sh 1:1 Complete C implementation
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

/* [修复] 默认关闭调试 */
char vlandebug[32] = "";

/* ---------- Basic Helpers ---------- */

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

/* ---------- Core Functions ---------- */

static void load_config(void)
{
    char nSerial[64], omci_loid[64], omci_password[64], ploam_password_hex[128], ploam_password[64], vendorid[64];

    shell_fw_getenv("nSerial", nSerial, sizeof(nSerial));
    shell_fw_getenv("omci_loid", omci_loid, sizeof(omci_loid));
    shell_fw_getenv("omci_lpwd", omci_password, sizeof(omci_password));

    shell_fw_getenv("nPassword", ploam_password_hex, sizeof(ploam_password_hex));
    hex_to_ascii(ploam_password_hex, ploam_password, sizeof(ploam_password));

    strncpy(vendorid, nSerial, 4); vendorid[4] = '\0';

    shell_uci_set("gpon.onu.nSerial", nSerial);
    shell_uci_commit("gpon.onu.nSerial");
    shell_uci_set("gpon.onu.omci_loid", omci_loid);
    shell_uci_commit("gpon.onu.omci_loid");
    shell_uci_set("gpon.onu.omci_lpwd", omci_password);
    shell_uci_commit("gpon.onu.omci_lpwd");
    shell_uci_set("gpon.onu.ploam_password", ploam_password);
    shell_uci_commit("gpon.onu.ploam_password");
    shell_uci_set("gpon.onu.equipment_id", nSerial);
    shell_uci_commit("gpon.onu.equipment_id");
    shell_uci_set("gpon.onu.vendor_id", vendorid);
    shell_uci_commit("gpon.onu.vendor_id");
}

static void set_config(void)
{
    char nSerial[64], omci_loid[64], omci_password[64], ploam_password[64];
    char mib_customized[32], vendorid[64], equipmentid[64], ont_version[64];
    char nSerial_old[64], omci_loid_old[64], omci_password_old[64], ploam_password_old_hex[128], ploam_password_old[64];

    shell_uci_get("gpon.onu.nSerial", nSerial, sizeof(nSerial));
    shell_uci_get("gpon.onu.omci_loid", omci_loid, sizeof(omci_loid));
    shell_uci_get("gpon.onu.omci_lpwd", omci_password, sizeof(omci_password));
    shell_uci_get("gpon.onu.ploam_password", ploam_password, sizeof(ploam_password));
    shell_uci_get("gpon.onu.mib_customized", mib_customized, sizeof(mib_customized));
    shell_uci_get("gpon.onu.ont_version", ont_version, sizeof(ont_version));

    strncpy(vendorid, nSerial, 4); vendorid[4] = '\0';
    strcpy(equipmentid, nSerial);

    shell_fw_getenv("nSerial", nSerial_old, sizeof(nSerial_old));
    shell_fw_getenv("omci_loid", omci_loid_old, sizeof(omci_loid_old));
    shell_fw_getenv("omci_lpwd", omci_password_old, sizeof(omci_password_old));
    shell_fw_getenv("nPassword", ploam_password_old_hex, sizeof(ploam_password_old_hex));
    hex_to_ascii(ploam_password_old_hex, ploam_password_old, sizeof(ploam_password_old));

    if (strlen(nSerial) == 16) {
        char part_a_hex[9], part_a[9];
        char part_b[9];
        strncpy(part_a_hex, nSerial, 8); part_a_hex[8] = '\0';
        hex_to_ascii(part_a_hex, part_a, sizeof(part_a));
        strncpy(part_b, nSerial + 8, 8); part_b[8] = '\0';
        snprintf(nSerial, sizeof(nSerial), "%s%s", part_a, part_b);
        strcpy(vendorid, part_a);
    }

    char nSerial_upper[64], nSerial_old_upper[64];
    strcpy(nSerial_upper, nSerial); str_to_upper(nSerial_upper);
    strcpy(nSerial_old_upper, nSerial_old); str_to_upper(nSerial_old_upper);

    if (nSerial_upper[0] && strcmp(nSerial_upper, nSerial_old_upper) != 0) {
        snprintf(cmd_buf, sizeof(cmd_buf), "Setting Equipment ID: %s.", nSerial);
        logger(cmd_buf);
        shell_sfp_i2c_set(6, nSerial);
        shell_uci_set("gpon.onu.equipment_id", nSerial);
        shell_uci_commit("gpon.onu.equipment_id");

        snprintf(cmd_buf, sizeof(cmd_buf), "Setting Vendor ID: %s.", vendorid);
        logger(cmd_buf);
        shell_sfp_i2c_set(7, vendorid);
        shell_uci_set("gpon.onu.vendor_id", vendorid);
        shell_uci_commit("gpon.onu.vendor_id");

        logger("Setting ONT Version.");
        shell_uci_set("gpon.onu.ont_version", "CC4.A\\0\\0\\0\\0\\0\\0\\0\\0");
        shell_uci_commit("gpon.onu.ont_version");

        snprintf(cmd_buf, sizeof(cmd_buf), "Setting GPON SN: %s.", nSerial);
        logger(cmd_buf);
        shell_sfp_i2c_set(8, nSerial);
    } else if (nSerial[0] == '\0') {
        logger("Clearing GPON SN.");
        shell_sfp_i2c_set(8, "");
    }

    if (nSerial[0] && strcmp(mib_customized, "1") == 0) {
        char vid[64], eid[64];
        shell_uci_get("gpon.onu.vendor_id", vid, sizeof(vid));
        shell_uci_get("gpon.onu.equipment_id", eid, sizeof(eid));

        snprintf(cmd_buf, sizeof(cmd_buf), "Setting Equipment ID: %s.", eid);
        logger(cmd_buf);
        shell_sfp_i2c_set(6, eid);
        shell_uci_set("gpon.onu.equipment_id", eid);
        shell_uci_commit("gpon.onu.equipment_id");

        snprintf(cmd_buf, sizeof(cmd_buf), "Setting Vendor ID: %s.", vid);
        logger(cmd_buf);
        shell_sfp_i2c_set(7, vid);
        shell_uci_set("gpon.onu.vendor_id", vid);
        shell_uci_commit("gpon.onu.vendor_id");
    } else if (mib_customized[0] == '\0') {
        logger("Resetting Equipment ID.");
        shell_uci_set("gpon.onu.equipment_id", "MA5671A-G1\\0\\0\\0\\0\\0\\0\\0\\0\\0\\0\\0");
        shell_uci_commit("gpon.onu.equipment_id");
        logger("Resetting Vendor ID.");
        shell_uci_set("gpon.onu.vendor_id", "HWTC");
        shell_uci_commit("gpon.onu.vendor_id");
    }

    if (ont_version[0] && strcmp(mib_customized, "1") == 0) {
        snprintf(cmd_buf, sizeof(cmd_buf), "Setting ONT Version: %s.", ont_version);
        logger(cmd_buf);
        shell_uci_set("gpon.onu.ont_version", ont_version);
        shell_uci_commit("gpon.onu.ont_version");
    } else if (mib_customized[0] == '\0') {
        logger("Resetting ONT Version.");
        shell_uci_set("gpon.onu.ont_version", "CC4.A\\0\\0\\0\\0\\0\\0\\0\\0");
        shell_uci_commit("gpon.onu.ont_version");
    }

    if (omci_loid[0] && strcmp(omci_loid, omci_loid_old) != 0) {
        snprintf(cmd_buf, sizeof(cmd_buf), "Setting LOID: %s.", omci_loid);
        logger(cmd_buf);
        shell_sfp_i2c_set(9, omci_loid);
    } else if (omci_loid[0] == '\0') {
        logger("Clearing LOID.");
        shell_sfp_i2c_set(9, "");
    }

    if (omci_password[0] && strcmp(omci_password, omci_password_old) != 0) {
        snprintf(cmd_buf, sizeof(cmd_buf), "Setting LOID Password: %s.", omci_password);
        logger(cmd_buf);
        shell_sfp_i2c_set(10, omci_password);
    } else if (omci_password[0] == '\0') {
        logger("Clearing LOID Password.");
        shell_sfp_i2c_set(10, "");
    }

    if (ploam_password[0] && strcmp(ploam_password, ploam_password_old) != 0) {
        snprintf(cmd_buf, sizeof(cmd_buf), "Setting Ploam Password: %s.", ploam_password);
        logger(cmd_buf);
        shell_sfp_i2c_set(11, ploam_password);
    } else if (ploam_password[0] == '\0') {
        logger("Clearing Ploam Password.");
        shell_sfp_i2c_set(11, "");
    }
}

static void init_config(void)
{
    char nSerial[64], omci_loid[64], omci_password[64], ploam_password[64];
    char mib_customized[32], vendorid[64], equipmentid[64], ont_version[64];

    shell_uci_get("gpon.onu.nSerial", nSerial, sizeof(nSerial));
    shell_uci_get("gpon.onu.omci_loid", omci_loid, sizeof(omci_loid));
    shell_uci_get("gpon.onu.omci_lpwd", omci_password, sizeof(omci_password));
    shell_uci_get("gpon.onu.ploam_password", ploam_password, sizeof(ploam_password));
    shell_uci_get("gpon.onu.mib_customized", mib_customized, sizeof(mib_customized));
    shell_uci_get("gpon.onu.ont_version", ont_version, sizeof(ont_version));

    if (strlen(nSerial) == 16) {
        char part_a_hex[9], part_a[9];
        char part_b[9];
        strncpy(part_a_hex, nSerial, 8); part_a_hex[8] = '\0';
        hex_to_ascii(part_a_hex, part_a, sizeof(part_a));
        strncpy(part_b, nSerial + 8, 8); part_b[8] = '\0';
        snprintf(nSerial, sizeof(nSerial), "%s%s", part_a, part_b);
    }

    if (nSerial[0] && strcmp(mib_customized, "1") == 0) {
        char vid[64], eid[64];
        shell_uci_get("gpon.onu.vendor_id", vid, sizeof(vid));
        shell_uci_get("gpon.onu.equipment_id", eid, sizeof(eid));

        snprintf(cmd_buf, sizeof(cmd_buf), "Setting Equipment ID: %s.", eid);
        logger(cmd_buf);
        shell_sfp_i2c_set(6, eid);
        shell_uci_set("gpon.onu.equipment_id", eid);
        shell_uci_commit("gpon.onu.equipment_id");

        snprintf(cmd_buf, sizeof(cmd_buf), "Setting Vendor ID: %s.", vid);
        logger(cmd_buf);
        shell_sfp_i2c_set(7, vid);
        shell_uci_set("gpon.onu.vendor_id", vid);
        shell_uci_commit("gpon.onu.vendor_id");
    } else if (mib_customized[0] == '\0') {
        logger("Resetting Equipment ID.");
        shell_uci_set("gpon.onu.equipment_id", "MA5671A-G1\\0\\0\\0\\0\\0\\0\\0\\0\\0\\0\\0");
        shell_uci_commit("gpon.onu.equipment_id");
        logger("Resetting Vendor ID.");
        shell_uci_set("gpon.onu.vendor_id", "HWTC");
        shell_uci_commit("gpon.onu.vendor_id");
    }

    if (ont_version[0] && strcmp(mib_customized, "1") == 0) {
        snprintf(cmd_buf, sizeof(cmd_buf), "Setting ONT Version: %s.", ont_version);
        logger(cmd_buf);
        shell_uci_set("gpon.onu.ont_version", ont_version);
        shell_uci_commit("gpon.onu.ont_version");
    } else if (mib_customized[0] == '\0') {
        logger("Resetting ONT Version.");
        shell_uci_set("gpon.onu.ont_version", "CC4.A\\0\\0\\0\\0\\0\\0\\0\\0");
        shell_uci_commit("gpon.onu.ont_version");
    }

    if (nSerial[0]) {
        snprintf(cmd_buf, sizeof(cmd_buf), "Setting GPON SN: %s.", nSerial);
        logger(cmd_buf);
        shell_sfp_i2c_set(8, nSerial);
    }
    if (omci_loid[0]) {
        snprintf(cmd_buf, sizeof(cmd_buf), "Setting LOID: %s.", omci_loid);
        logger(cmd_buf);
        shell_sfp_i2c_set(9, omci_loid);
    }
    if (omci_password[0]) {
        snprintf(cmd_buf, sizeof(cmd_buf), "Setting LOID Password: %s.", omci_password);
        logger(cmd_buf);
        shell_sfp_i2c_set(10, omci_password);
    }
    if (ploam_password[0]) {
        snprintf(cmd_buf, sizeof(cmd_buf), "Setting Ploam Password: %s.", ploam_password);
        logger(cmd_buf);
        shell_sfp_i2c_set(11, ploam_password);
    }

    shell_uci_delete("gpon.onu.rebootdirect");
    shell_uci_commit("gpon.onu");
}

static void set_ip(void)
{
    char lct_addr[32], lct_gateway[32], lct_mac[32], lct_proto[32], host_mac[32];
    char lct_addr_old[32], lct_gateway_old[32], host_mac_old[32];

    shell_uci_get("network.lct.ipaddr", lct_addr, sizeof(lct_addr));
    shell_uci_get("network.lct.gateway", lct_gateway, sizeof(lct_gateway));
    shell_uci_get("network.lct.macaddr", lct_mac, sizeof(lct_mac));
    shell_uci_get("network.lct.proto", lct_proto, sizeof(lct_proto));
    shell_uci_get("network.host.macaddr", host_mac, sizeof(host_mac));

    shell_fw_getenv("ipaddr", lct_addr_old, sizeof(lct_addr_old));
    shell_fw_getenv("gatewayip", lct_gateway_old, sizeof(lct_gateway_old));
    shell_fw_getenv("ethaddr", host_mac_old, sizeof(host_mac_old));

    str_to_upper(lct_mac);
    str_to_upper(host_mac);
    str_to_upper(host_mac_old);

    if (strcmp(lct_addr, lct_addr_old) != 0) {
        snprintf(cmd_buf, sizeof(cmd_buf), "Setting IP Address: %s.", lct_addr);
        logger(cmd_buf);
        shell_fw_setenv("ipaddr", lct_addr);
        shell_uci_set("network.lct.ipaddr", lct_addr);
        shell_uci_commit("network.lct");
    }
    if (strcmp(lct_gateway, lct_gateway_old) != 0) {
        snprintf(cmd_buf, sizeof(cmd_buf), "Setting Gateway IP Adress: %s.", lct_gateway);
        logger(cmd_buf);
        shell_fw_setenv("gatewayip", lct_gateway);
        shell_uci_set("network.lct.gateway", lct_gateway);
        shell_uci_commit("network.lct");
    }
    if (lct_mac[0]) {
        snprintf(cmd_buf, sizeof(cmd_buf), "Setting Lct MAC Address: %s.", lct_mac);
        logger(cmd_buf);
        shell_uci_set("network.lct.macaddr", lct_mac);
        shell_uci_commit("network.lct");
    }
    if (strcmp(lct_proto, "static") != 0) {
        logger("Setting Lct Proto back to static ...");
        shell_uci_set("network.lct.proto", "static");
        shell_uci_commit("network.lct");
    }
    if (strcmp(host_mac, host_mac_old) != 0) {
        snprintf(cmd_buf, sizeof(cmd_buf), "Setting Host MAC Address: %s.", host_mac);
        logger(cmd_buf);
        shell_fw_setenv("ethaddr", host_mac);
        shell_uci_set("network.host.macaddr", host_mac);
        shell_uci_commit("network.host");
    }
}

/* ---------- Advanced Functions (update, switch, etc) ---------- */

static void update_goi(void)
{
    // Need large buffer for GOI config (base64)
    char *goi_value = malloc(8192);
    char *goi_cur = malloc(8192);

    if (!goi_value || !goi_cur) {
        logger("Memory allocation failed for GOI update");
        if (goi_value) free(goi_value);
        if (goi_cur) free(goi_cur);
        return;
    }

    shell_uci_get("gpon.goi.goivalue", goi_value, 8192);
    shell_fw_getenv("goi_config", goi_cur, 8192);

    // Validate header and footer
    int valid_format = (strstr(goi_value, "begin-base64 644 goi_config@") != NULL &&
                        strstr(goi_value, "@====@") != NULL);

    if (strcmp(goi_cur, goi_value) != 0 && valid_format) {
        shell_run_cmd_no_capture("rm -f /etc/optic/.goi_recovered");
        shell_fw_setenv("goi_config", goi_value);
    } else {
        logger("Error goi config value or config value no change, will not update!");
    }

    free(goi_value);
    free(goi_cur);
}

static void switchimage(void)
{
    // Script: imagenext=`cat /proc/mtd | grep image | cut -c 31`
    // We run the exact command pipeline to ensure compatibility
    snprintf(cmd_buf, sizeof(cmd_buf), "cat /proc/mtd | grep image | cut -c 31");
    if (shell_run_cmd(cmd_buf, line_buf, sizeof(line_buf)) == 0) {
        shell_trim(line_buf);
        if (line_buf[0]) {
            char imagenext[2] = { line_buf[0], '\0' }; // take first char

            shell_fw_setenv("committed_image", imagenext);

            snprintf(cmd_buf, sizeof(cmd_buf), "image%s_is_valid", imagenext);
            shell_fw_setenv(cmd_buf, "1");
            shell_fw_setenv("next_active", imagenext);
        }
    }
}

static void switchasc(void)
{
    char ascenv[32], asc[32];
    shell_fw_getenv("asc0", ascenv, sizeof(ascenv));
    shell_uci_get("gpon.onu.asc", asc, sizeof(asc));

    // ascenv != 0 (Disabled) AND asc == 1 (Want Enable?)
    // Note: Script logic: "asc" 1 means ENABLE console in script description, but sets asc0=0
    // Lantiq Logic: asc0=0 means UART Enabled.

    if (strcmp(ascenv, "0") != 0 && strcmp(asc, "1") == 0) {
        logger("Enabling TTL console, reboot required ...");
        shell_fw_setenv("asc0", "0");
    }

    if (strcmp(ascenv, "0") == 0 && strcmp(asc, "1") != 0) {
        logger("Disabling TTL console, reboot required ...");
        shell_fw_setenv("asc0", "3");
    }
}

static void initasc(void)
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

static void mod_omcid(void)
{
    // 1. 定义常量
    const char *src_bin = "/opt/lantiq/bin/omcid";
    const char *tmp_bin = "/tmp/omcid";
    const long offset = 316133;
    const size_t patch_len = 58; // 116 hex chars / 2 = 58 bytes

    char mod_omcid_flag[32];
    char omcid_version_user[128];
    char patch_data[58];   // 目标数据
    char current_data[58]; // 当前文件中的数据

    // 2. 获取配置
    shell_uci_get("gpon.onu.mod_omcid", mod_omcid_flag, sizeof(mod_omcid_flag));

    // 如果没有开启 mod_omcid，直接退出
    if (mod_omcid_flag[0] == '\0') {
        return;
    }

    shell_uci_get("gpon.onu.omcid_version", omcid_version_user, sizeof(omcid_version_user));

    // 3. 构建补零后的目标数据 (核心逻辑)
    // [重要] 先全部填充 0x00
    memset(patch_data, 0, patch_len);

    // 复制用户字符串到 buffer
    // strncpy 特性：如果 src 长度 < n，剩余部分会自动填 0；如果 > n，则截断
    // 这里我们已经 memset 了，使用 strncpy 可以确保截断逻辑正确
    strncpy(patch_data, omcid_version_user, patch_len);
    // 强制确保最后一位不会溢出 (虽然 memset 已经保证了安全性，但为了逻辑严谨)
    // 注意：原脚本是二进制补0，不是字符串，所以不需要强制 patch_data[57] = \0，
    // 它是作为 binary data 写入的。

    // 4. 读取当前文件对应位置的数据进行对比 (模拟原脚本的 if != check)
    int need_patch = 0;
    FILE *f_read = fopen(src_bin, "rb");
    if (f_read) {
        if (fseek(f_read, offset, SEEK_SET) == 0) {
            size_t n = fread(current_data, 1, patch_len, f_read);
            if (n == patch_len) {
                // 对比内存：如果当前文件内容 和 目标内容 不一致，则标记需要补丁
                if (memcmp(current_data, patch_data, patch_len) != 0) {
                    need_patch = 1;
                }
            } else {
                // 读取长度不对，文件可能损坏，强制覆盖
                need_patch = 1;
            }
        }
        fclose(f_read);
    } else {
        // 打开失败，可能是文件不存在？但在这种环境下通常不会
        return;
    }

    // 5. 执行修改
    if (need_patch) {
        // 打印日志，注意 patch_data 可能没有 \0 结尾，限制打印长度
        snprintf(cmd_buf, sizeof(cmd_buf), "Modding OMCID version: %.58s", patch_data);
        logger(cmd_buf);

        // cp /opt/lantiq/bin/omcid /tmp/omcid
        snprintf(cmd_buf, sizeof(cmd_buf), "cp %s %s", src_bin, tmp_bin);
        shell_run_cmd_no_capture(cmd_buf);

        // 执行 Patch (dd seek=...)
        // 复用之前定义的 patch_file 函数
        patch_file(tmp_bin, offset, patch_data, patch_len);

        // cp /tmp/omcid /opt/lantiq/bin/omcid
        snprintf(cmd_buf, sizeof(cmd_buf), "cp %s %s", tmp_bin, src_bin);
        shell_run_cmd_no_capture(cmd_buf);

        // 清理临时文件
        unlink(tmp_bin);
    }
}

static void restore_omcid(void)
{
    // 1. 定义常量
    const char *src_bin = "/opt/lantiq/bin/omcid";
    const char *tmp_bin = "/tmp/omcid";
    const long offset = 316133;
    const size_t patch_len = 58;

    // 默认版本号 (正好 58 字节)
    const char *default_ver = "6BA1896SPE2C05, internal_version =1620-00802-05-00-000D-01";

    char current_data[58]; // 用于读取当前文件内容
    char patch_data[58];   // 用于构造目标内容

    // 2. 构造目标数据 (补零逻辑，确保格式统一)
    memset(patch_data, 0, patch_len);
    strncpy(patch_data, default_ver, patch_len);

    // 3. 读取当前文件进行对比
    int need_restore = 0;
    FILE *f_read = fopen(src_bin, "rb");
    if (f_read) {
        if (fseek(f_read, offset, SEEK_SET) == 0) {
            // 读取 58 字节
            if (fread(current_data, 1, patch_len, f_read) == patch_len) {
                // 如果当前内容与默认版本不一致，则需要恢复
                if (memcmp(current_data, patch_data, patch_len) != 0) {
                    need_restore = 1;
                }
            } else {
                // 读取长度不足，文件可能损坏，强制恢复
                need_restore = 1;
            }
        }
        fclose(f_read);
    } else {
        // 文件不存在? 这种情况理论上不应发生，但如果发生则直接退出或报错
        return;
    }

    // 4. 如果需要，执行恢复操作
    if (need_restore) {
        logger("Restoring OMCID to default version ...");

        // 复制到 /tmp
        snprintf(cmd_buf, sizeof(cmd_buf), "cp %s %s", src_bin, tmp_bin);
        shell_run_cmd_no_capture(cmd_buf);

        // 执行 Patch
        // 复用 patch_file 函数 (该函数内含 fopen/fseek/fwrite)
        if (patch_file(tmp_bin, offset, patch_data, patch_len) == 0) {
            // Patch 成功后，覆盖回原文件
            snprintf(cmd_buf, sizeof(cmd_buf), "cp %s %s", tmp_bin, src_bin);
            shell_run_cmd_no_capture(cmd_buf);
        }

        // 清理临时文件
        unlink(tmp_bin);
    }
}

static void disable_rx_los_status(void)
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
    } else {
        return;
    }

    shell_run_cmd_no_capture("cp /lib/modules/3.10.49/mod_optic.ko /tmp/mod_optic.ko");
    patch_file("/tmp/mod_optic.ko", mod_optic_offset, &patch_val, 1);
    shell_run_cmd_no_capture("cp /tmp/mod_optic.ko /lib/modules/3.10.49/mod_optic.ko");
}

static void ignore_rx_loss(void)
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

static void rebootcause(void)
{
    char rc[32];
    shell_fw_getenv("rebootcause", rc, sizeof(rc));
    shell_write_file("/tmp/rebootcause", rc);
    shell_fw_setenv("rebootcause", "0");
}

static void rebootnum(void)
{
    char try_num[32];
    char omcid_num[32];

    /* 1. 获取 reboottry */
    // shell_fw_getenv 返回 0 表示成功找到 value
    // 如果返回 -1 (失败) 或者结果为空字符串，则默认设为 "0"
    if (shell_fw_getenv("reboottry", try_num, sizeof(try_num)) != 0 || try_num[0] == '\0') {
        strcpy(try_num, "0");
    }

    /* 2. 获取 omcidreboot */
    if (shell_fw_getenv("omcidreboot", omcid_num, sizeof(omcid_num)) != 0 || omcid_num[0] == '\0') {
        strcpy(omcid_num, "0");
    }

    /* 3. 写入临时文件 */
    shell_write_file("/tmp/reboottrynum", try_num);
    shell_write_file("/tmp/omcidrebootnum", omcid_num);
}

static void rebootdelay(void)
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

static void factoryreset(void)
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

int main(int argc, char **argv)
{
    if (argc < 2) {
        printf("Usage: %s <command>\n", argv[0]);
        return 1;
    }

    // [修复] 读取 vlandebug
    shell_uci_get("gpon.onu.vlandebug", vlandebug, sizeof(vlandebug));

    const char *cmd = argv[1];

    if (strcmp(cmd, "load") == 0) load_config();
    else if (strcmp(cmd, "set") == 0) set_config();
    else if (strcmp(cmd, "init") == 0) init_config();
    else if (strcmp(cmd, "setip") == 0) set_ip();
    else if (strcmp(cmd, "update") == 0) update_goi();      // Added
    else if (strcmp(cmd, "mod") == 0) mod_omcid();
    else if (strcmp(cmd, "restore") == 0) restore_omcid();
    else if (strcmp(cmd, "ignore") == 0) ignore_rx_loss();
    else if (strcmp(cmd, "disable") == 0) disable_rx_los_status();
    else if (strcmp(cmd, "rebootcause") == 0) rebootcause();
    else if (strcmp(cmd, "rebootnum") == 0) rebootnum();
    else if (strcmp(cmd, "reboot") == 0) rebootdelay();
    else if (strcmp(cmd, "switch") == 0) switchimage();     // Added
    else if (strcmp(cmd, "switchasc") == 0) switchasc();    // Added
    else if (strcmp(cmd, "initasc") == 0) initasc();        // Added
    else if (strcmp(cmd, "factoryreset") == 0) factoryreset();
    else {
        printf("Error Command %s\n", cmd);
        return 1;
    }

    return 0;
}

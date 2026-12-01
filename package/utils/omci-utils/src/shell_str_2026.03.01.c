/*
 * shell_str.c - C 实现 shell 字符串操作等价函数
 * uClibc 0.9.33, GCC 5.5, OpenWrt 19.07 Lantiq
 */

/* [关键] 启用 POSIX 扩展功能 (包括 usleep, popen 等) */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#define _BSD_SOURCE

#define SFP_I2C_BIN "/opt/lantiq/bin/sfp_i2c"

#include "shell_str.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>
#include <dirent.h>
#include <errno.h>
#include <syslog.h>   // 用于写日志
#include <sys/wait.h> // 用于 WEXITSTATUS 等宏

extern char vlandebug[32];

/* ---------- 基础：裁剪与空白 ---------- */

void shell_trim(char *buf)
{
    if (!buf) return;
    char *p = buf;
    // [修正] 增加 \r 和 \n 的判断
    while (*p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;

    if (p != buf)
        memmove(buf, p, strlen(p) + 1);

    p = buf + strlen(buf);
    // [修正] 同样增加 \r 和 \n 的判断
    while (p > buf && (p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\r' || p[-1] == '\n')) p--;
    *p = '\0';
}

void shell_remove_whitespace(char *buf)
{
    if (!buf) return;
    char *w = buf;
    for (const char *r = buf; *r; r++) {
        if (*r != ' ' && *r != '\t' && *r != '\r' && *r != '\n')
            *w++ = *r;
    }
    *w = '\0';
}

char shell_char_at(const char *str, int one_based_index)
{
    if (!str || one_based_index < 1) return '\0';
    int i = one_based_index - 1;
    size_t len = strlen(str);
    if ((size_t)i >= len) return '\0';
    return str[i];
}

void shell_substr(const char *str, int start_one, int end_one, char *out, size_t out_size)
{
    if (!str || !out || out_size == 0) return;
    out[0] = '\0';
    if (start_one < 1 || end_one < start_one) return;
    size_t len = strlen(str);
    size_t start = (size_t)(start_one - 1);
    size_t end   = (size_t)end_one;
    if (start >= len) return;
    if (end > len) end = len;
    size_t n = end - start;
    if (n >= out_size) n = out_size - 1;
    memcpy(out, str + start, n);
    out[n] = '\0';
}

static int field_at(const char *str, char delim, int field_one, const char **start, size_t *len)
{
    if (!str || field_one < 1) return -1;
    const char *p = str;
    int cur = 1;
    for (;;) {
        if (cur == field_one) {
            *start = p;
            const char *q = strchr(p, delim);
            if (q)
                *len = (size_t)(q - p);
            else
                *len = strlen(p);
            return 0;
        }
        p = strchr(p, delim);
        if (!p) return -1;
        p++;
        cur++;
    }
}

void shell_field(const char *str, char delim, int field_one, char *out, size_t out_size)
{
    // 1. 参数检查
    if (!out || out_size == 0) return;

    // 如果 str 为空，直接返回空结果
    if (!str) { out[0] = '\0'; return; }

    const char *start;
    size_t len;

    // 2. 解析字段位置
    if (field_at(str, delim, field_one, &start, &len) != 0) {
        out[0] = '\0';
        return;
    }

    // 3. 截断长度
    if (len >= out_size) len = out_size - 1;

    // 4. 使用 memmove 允许 str 和 out 重叠
    memmove(out, start, len);
    out[len] = '\0';
}

void shell_field2(const char *str, char delim1, int f1, char delim2, int f2, char *out, size_t out_size)
{
    if (!out || out_size == 0) return;
    if (!str) { out[0] = '\0'; return; }

    const char *start1;
    size_t len1;
    // 找第一层
    if (field_at(str, delim1, f1, &start1, &len1) != 0) {
        out[0] = '\0';
        return;
    }

    // 复制第一层结果到堆内存(防止原地修改或超出1024)，再找第二层
    char *tmp = malloc(len1 + 1);
    if (!tmp) { out[0] = '\0'; return; }
    memcpy(tmp, start1, len1);
    tmp[len1] = '\0';

    shell_field(tmp, delim2, f2, out, out_size);
    free(tmp);
}

/* ---------- 行与计数 ---------- */
void shell_line_n(const char *multiline, int line_one, char *out, size_t out_size)
{
    // 1. 参数检查
    if (!multiline || !out || out_size == 0 || line_one < 1) return;

    const char *p = multiline;
    int cur = 1;

    // 2. 查找目标行起始位置
    while (cur < line_one) {
        p = strchr(p, '\n');
        if (!p) {
            out[0] = '\0'; // 找不到指定行时才清空
            return;
        }
        p++;
        cur++;
    }

    // 3. 计算行长度 (不包含换行符)
    const char *q = strchr(p, '\n');
    size_t len = q ? (size_t)(q - p) : strlen(p);

    // [修正] 去除行尾可能存在的 '\r' (CR)，防止 strcmp 失败
    if (len > 0 && p[len - 1] == '\r') {
        len--;
    }

    // 4. 截断保护
    if (len >= out_size) len = out_size - 1;

    // 5. 使用 memmove 支持原地操作
    memmove(out, p, len);
    out[len] = '\0';
}

/* ---------- 字符串搜索与统计 ---------- */

int shell_grep_count(const char *multiline, const char *substr)
{
    if (!multiline || !substr) return 0;

    int count = 0;
    const char *p = multiline;
    char line[SHELL_LINE_MAX];

    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);

        // 截取当前行，防止缓冲区溢出
        if (len >= sizeof(line)) len = sizeof(line) - 1;
        memcpy(line, p, len);
        line[len] = '\0';

        // 检查该行是否包含子串
        if (strstr(line, substr)) {
            count++;
        }

        if (!eol) break;
        p = eol + 1;
    }
    return count;
}

int shell_count_char(const char *str, char ch)
{
    if (!str) return 0;
    int n = 0;
    for (const char *p = str; *p; p++)
        if (*p == ch) n++;
    return n;
}

int shell_line_count(const char *multiline)
{
    if (!multiline) return 0;
    int n = 0;
    for (const char *p = multiline; *p; p++)
        if (*p == '\n') n++;
    if (strlen(multiline) > 0 && multiline[strlen(multiline)-1] != '\n')
        n++;
    return n;
}

long shell_hex_to_long(const char *hex)
{
    if (!hex) return -1;
    char *end;
    long v = strtol(hex, &end, 16);
    if (end == hex || *end != '\0') return -1;
    return v;
}

/* ---------- 简单“正则”判断 ---------- */

int shell_match_positive_int(const char *str)
{
    if (!str || !*str) return 0;
    if (*str < '1' || *str > '9') return 0;
    for (str++; *str; str++)
        if (*str < '0' || *str > '9') return 0;
    return 1;
}

int shell_match_exact_u(const char *str)
{
    return str && str[0] == 'u' && str[1] == '\0';
}

int shell_match_0_7(const char *str)
{
    if (!str || str[0] == '\0') return 0;
    return (str[0] >= '0' && str[0] <= '7' && str[1] == '\0');
}

int shell_match_u_or_positive(const char *str)
{
    if (!str || !*str) return 0;
    if (str[0] == 'u' && str[1] == '\0') return 1;
    if (str[0] == 'u' && str[1] >= '1' && str[1] <= '9') {
        for (str += 2; *str; str++)
            if (*str < '0' || *str > '9') return 0;
        return 1;
    }
    if (str[0] >= '1' && str[0] <= '9') {
        for (str++; *str; str++)
            if (*str < '0' || *str > '9') return 0;
        return 1;
    }
    return 0;
}

int shell_contains_u(const char *str)
{
    return str && strchr(str, 'u') != NULL;
}

/* ---------- 命令与文件 ---------- */
int shell_run_cmd(const char *cmd, char *buf, size_t buf_size)
{
    if (!cmd || !buf || buf_size == 0) return -1;

    // [新增] 调试模式下记录即将执行的命令
    if (shell_is_enabled(vlandebug)) {
        syslog(LOG_DEBUG, "[vlanexec cmd] executing: '%s'", cmd);
    }

    // [关键] 不要在这里写 buf[0] = '\0';
    // 或者至少在 popen 之后再写，或者检查 cmd != buf

    FILE *fp = popen(cmd, "r"); // 先执行命令
    if (!fp) {
        buf[0] = '\0'; // 失败了再清空
        return -1;
    }

    // [安全] 现在可以操作 buf 了，因为命令已经发给系统了
    // 即使覆盖了 buf (也就是 cmd)，也不会影响正在运行的子进程
    size_t total = 0;
    while (total < buf_size - 1) {
        size_t n = fread(buf + total, 1, buf_size - 1 - total, fp);
        if (n == 0) break;
        total += n;
    }
    buf[total] = '\0';

    int status = pclose(fp);
    int ret = 0;

    if (WIFEXITED(status)) {
        ret = WEXITSTATUS(status);
    } else {
        ret = -1;
    }

    if (ret != 0) {
        // 去掉可能的换行符，防止日志格式乱
        size_t len = strlen(cmd);
        if (len > 0 && cmd[len-1] == '\n') {
            char tmp[SHELL_CMD_BUF];
            strncpy(tmp, cmd, sizeof(tmp)-1);
            tmp[len-1] = '\0';
            if (shell_is_enabled(vlandebug)) {
                syslog(LOG_WARNING, "[vlanexec fail] ret=%d cmd='%s'", ret, tmp);
            }
        } else {
            if (shell_is_enabled(vlandebug)) {
                syslog(LOG_WARNING, "[vlanexec fail] ret=%d cmd='%s'", ret, cmd);
            }
        }
    }

    return ret;
}

int shell_run_cmd_no_capture(const char *cmd)
{
    // [关键修正] 增加对空字符串 cmd[0] == '\0' 的检查
    // 如果命令为空，直接返回 0 (视为成功/忽略)，不执行 system
    if (!cmd || cmd[0] == '\0') return 0;

    // [新增] 调试模式下记录即将执行的命令
    if (shell_is_enabled(vlandebug)) {
        syslog(LOG_DEBUG, "[vlanexec cmd] executing: '%s'", cmd);
    }

    char quiet_cmd[SHELL_CMD_BUF];
    if (strchr(cmd, '>') == NULL) {
        snprintf(quiet_cmd, sizeof(quiet_cmd), "%s > /dev/null 2>&1", cmd);
    } else {
        strncpy(quiet_cmd, cmd, sizeof(quiet_cmd) - 1);
        quiet_cmd[sizeof(quiet_cmd) - 1] = '\0';
    }

    int status = system(quiet_cmd);
    int ret = 0;

    if (status == -1) {
        ret = -1;
        if (shell_is_enabled(vlandebug)) {
            syslog(LOG_WARNING, "[vlanexec fail] ret=%d cmd='%s'", ret, cmd);
        }
    } else {
        if (WIFEXITED(status)) {
            ret = WEXITSTATUS(status);
        } else {
            ret = -1;
        }
    }

    if (ret != 0) {
        if (shell_is_enabled(vlandebug)) {
            syslog(LOG_WARNING, "[vlanexec fail] ret=%d cmd='%s'", ret, cmd);
        }
    }

    usleep(100000);
    return ret;
}

/* [新增] C 语言原生 grep 计数实现 */
int shell_cmd_grep_count(const char *cmd, const char *substr)
{
    if (!cmd || !substr) return 0;

    // 调试日志
    if (shell_is_enabled(vlandebug)) {
        syslog(LOG_DEBUG, "[shell_grep] executing: '%s' (seeking: '%s')", cmd, substr);
    }

    FILE *fp = popen(cmd, "r");
    if (!fp) {
        if (shell_is_enabled(vlandebug)) {
            syslog(LOG_ERR, "[shell_grep] popen failed for cmd: %s", cmd);
        }
        return 0;
    }

    char line[SHELL_LINE_MAX];
    int count = 0;
    // 流式读取，无需担心缓冲区溢出
    while (fgets(line, sizeof(line), fp)) {
        if (strstr(line, substr)) {
            count++;
        }
    }
    pclose(fp);

    // 只有在找到了匹配项时，才根据 debug 开关打印结果，减少噪音
    if (count > 0 && shell_is_enabled(vlandebug)) {
        syslog(LOG_DEBUG, "[shell_grep] found matches: %d", count);
    }

    return count;
}

int shell_read_file(const char *path, char *buf, size_t buf_size)
{
    if (!path || !buf || buf_size == 0) return -1;
    buf[0] = '\0';
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    size_t n = fread(buf, 1, buf_size - 1, f);
    buf[n] = '\0';
    fclose(f);
    return 0;
}

int shell_read_file_line_n(const char *path, int line_one, char *out, size_t out_size)
{
    if (!path || !out || out_size == 0 || line_one < 1) return -1;
    out[0] = '\0';
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[SHELL_LINE_MAX];
    int cur = 0;
    while (fgets(line, (int)sizeof(line), f)) {
        cur++;
        if (cur == line_one) {
            line[strcspn(line, "\r\n")] = '\0';
            strncpy(out, line, out_size - 1);
            out[out_size - 1] = '\0';
            fclose(f);
            return 0;
        }
    }
    fclose(f);
    return -1;
}

int shell_write_file(const char *path, const char *buf)
{
    if (!path || !buf) return -1;
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    size_t len = strlen(buf);
    int ok = (fwrite(buf, 1, len, f) == len);
    fclose(f);
    return ok ? 0 : -1;
}

int shell_append_file(const char *path, const char *buf)
{
    if (!path || !buf) return -1;
    FILE *f = fopen(path, "a");
    if (!f) return -1;
    size_t len = strlen(buf);
    int ok = (fwrite(buf, 1, len, f) == len);
    fclose(f);
    return ok ? 0 : -1;
}

int shell_file_replace_first(const char *path, const char *old, const char *new)
{
    if (!path || !old || !new) return -1;

    // 【修正】大块内存改为 malloc，防止把 MIPS 路由器栈撑爆
    char *buf = malloc(SHELL_CMD_BUF);
    char *out = malloc(SHELL_CMD_BUF);
    if (!buf || !out) {
        if (buf) free(buf);
        if (out) free(out);
        return -1;
    }

    int ret = -1;
    if (shell_read_file(path, buf, SHELL_CMD_BUF) == 0) {
        shell_replace_first(buf, old, new, out, SHELL_CMD_BUF);
        if (strcmp(buf, out) == 0) {
            ret = 0; /* 无变化也算成功 */
        } else {
            ret = shell_write_file(path, out);
        }
    }

    free(buf);
    free(out);
    return ret;
}

void shell_replace_first(const char *src, const char *old, const char *new, char *out, size_t out_size)
{
    if (!src || !out || out_size == 0) { if (out) out[0] = '\0'; return; }
    if (!old) { memmove(out, src, strlen(src) + 1); return; }

    const char *pos = strstr(src, old);
    if (!pos) {
        memmove(out, src, strlen(src) + 1);
        return;
    }

    // 【修正】使用堆内存防止 8KB 爆栈，并支持原地修改
    char *tmp = malloc(out_size);
    if (!tmp) return;
    tmp[0] = '\0';

    size_t n1 = (size_t)(pos - src);
    size_t nnew = strlen(new);
    if (n1 + nnew + strlen(pos + strlen(old)) + 1 > out_size) {
        memmove(out, src, out_size - 1);
        out[out_size - 1] = '\0';
        free(tmp);
        return;
    }

    memcpy(tmp, src, n1);
    memcpy(tmp + n1, new, nnew); // 不需要 nnew + 1
    strcpy(tmp + n1 + nnew, pos + strlen(old));

    strncpy(out, tmp, out_size);
    free(tmp);
}

/* ---------- OMCI 解析 ---------- */

void shell_meadg_attr(const char *line, char *out, size_t out_size)
{
    if (!line || !out || out_size == 0) { if (out) out[0] = '\0'; return; }
    out[0] = '\0';
    const char *p = strstr(line, "attr_data=");
    if (!p) return;
    p += 10;
    size_t i = 0;
    while (i < out_size - 1 && *p) {
        char c = *p++;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))
            out[i++] = c;
    }
    out[i] = '\0';
}

/* 从 "|      171 |     1 (0x0001) | Extended VLAN..." 取 "1" */
int shell_md_instance(const char *line, char *out, size_t out_size)
{
    if (!line || !out || out_size == 0) return -1;
    out[0] = '\0';
    /* 找第二个 | 和第三个 | 之间的数字（括号前） */
    const char *p = strchr(line, '|');
    if (!p) return -1;
    p = strchr(p + 1, '|');
    if (!p) return -1;
    p++;
    while (*p == ' ' || *p == '\t') p++;
    if (!*p || (*p != '-' && (*p < '0' || *p > '9'))) return -1;
    size_t i = 0;
    if (*p == '-') { out[i++] = '-'; p++; }
    while (*p >= '0' && *p <= '9' && i < out_size - 1)
        out[i++] = *p++;
    out[i] = '\0';
    return 0;
}

void shell_grep_first_line(const char *multiline, const char *substr, char *out, size_t out_size)
{
    if (!multiline || !substr || !out || out_size == 0) { if (out) out[0] = '\0'; return; }
    out[0] = '\0';
    const char *p = multiline;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (len > 0 && strstr(p, substr) != NULL) {
            if (len >= out_size) len = out_size - 1;
            memmove(out, p, len); // 【修正】改用 memmove
            out[len] = '\0';
            return;
        }
        if (!eol) break;
        p = eol + 1;
    }
}

void shell_grep_last_line(const char *multiline, const char *substr, char *out, size_t out_size)
{
    if (!multiline || !substr || !out || out_size == 0) { if (out) out[0] = '\0'; return; }
    out[0] = '\0';
    const char *last = NULL;
    size_t last_len = 0;
    const char *p = multiline;
    for (;;) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (strstr(p, substr))
            last = p, last_len = len;
        if (!eol) break;
        p = eol + 1;
    }
    if (last) {
        if (last_len >= out_size) last_len = out_size - 1;
        memmove(out, last, last_len); // 【修正】改用 memmove
        out[last_len] = '\0';
    }
}

/* ---------- 目录 ---------- */

void shell_ls_grep(const char *dir, const char *pattern, char *out, size_t out_size)
{
    if (!dir || !pattern || !out || out_size == 0) { if (out) out[0] = '\0'; return; }
    out[0] = '\0';
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (strstr(e->d_name, pattern)) {
            strncpy(out, e->d_name, out_size - 1);
            out[out_size - 1] = '\0';
            closedir(d);
            return;
        }
    }
    closedir(d);
}

int shell_file_exists(const char *path)
{
    return path && access(path, F_OK) == 0;
}

/* ---------- UCI 统一接口 ---------- */

int shell_uci_get(const char *key, char *out, size_t out_size)
{
    if (!key || !out || out_size == 0) {
        if (out && out_size > 0) out[0] = '\0';
        return -1;
    }

    char cmd[SHELL_CMD_BUF];
    // 使用 -q 禁止 uci 找不到键时的报错，2>/dev/null 屏蔽标准错误
    snprintf(cmd, sizeof(cmd), "/sbin/uci -q get %s 2>/dev/null", key);

    char buf[SHELL_CMD_BUF];
    // 复用 shell_run_cmd，它会自动处理 debug 日志
    int ret = shell_run_cmd(cmd, buf, sizeof(buf));

    if (ret == 0) {
        shell_trim(buf);
        strncpy(out, buf, out_size - 1);
        out[out_size - 1] = '\0';
    } else {
        out[0] = '\0';
    }

    return ret;
}

int shell_uci_set(const char *key, const char *val)
{
    if (!key || !val) return -1;
    char cmd[SHELL_CMD_BUF];
    // 构造 uci set 命令
    snprintf(cmd, sizeof(cmd), "/sbin/uci -q set %s=%s", key, val);
    return shell_run_cmd_no_capture(cmd);
}

int shell_uci_commit(const char *config)
{
    if (!config) return -1;
    char cmd[SHELL_CMD_BUF];
    snprintf(cmd, sizeof(cmd), "/sbin/uci -q commit %s", config);
    return shell_run_cmd_no_capture(cmd);
}

int shell_uci_delete(const char *key)
{
    if (!key) return -1;
    char cmd[SHELL_CMD_BUF];
    snprintf(cmd, sizeof(cmd), "/sbin/uci -q delete %s", key);
    return shell_run_cmd_no_capture(cmd);
}

/* ---------- 通用工具 ---------- */

int shell_is_enabled(const char *val)
{
    // 只有非空且严格等于 "1" 时才视为启用
    return (val && val[0] == '1' && val[1] == '\0');
}

/* ---------- FW_ENV (U-Boot Env) 实现 ---------- */

#define FW_PRINTENV_BIN "/usr/sbin/fw_printenv"
#define FW_SETENV_BIN   "/usr/sbin/fw_setenv"

int shell_fw_getenv(const char *key, char *out, size_t out_size)
{
    if (!key || !out || out_size == 0) return -1;
    out[0] = '\0';

    char cmd[SHELL_CMD_BUF];
    char line[SHELL_LINE_MAX];

    // 构造命令: fw_printenv key 2>/dev/null
    snprintf(cmd, sizeof(cmd), "%s %s 2>/dev/null", FW_PRINTENV_BIN, key);

    // 运行命令
    if (shell_run_cmd(cmd, line, sizeof(line)) == 0) {
        // 输出格式通常为 "key=value"
        char *eq = strchr(line, '=');
        if (eq) {
            // 复制 '=' 之后的内容
            strncpy(out, eq + 1, out_size - 1);
            out[out_size - 1] = '\0';
            shell_trim(out);
            return 0; // 成功找到
        }
    }

    // 如果 fw_printenv 失败或找不到 '='，out 保持为空
    return -1;
}

int shell_fw_setenv(const char *key, const char *val)
{
    if (!key) return -1;
    char cmd[SHELL_CMD_BUF];
    const char *safe_val = val ? val : "";

    // 构造命令: fw_setenv key 'val'
    snprintf(cmd, sizeof(cmd), "%s %s '%s'", FW_SETENV_BIN, key, safe_val);

    return shell_run_cmd_no_capture(cmd);
}

/* ---------- SFP I2C 实现 ---------- */

int shell_sfp_i2c_set(int index, const char *val)
{
    char cmd[SHELL_CMD_BUF];
    // 防止 val 为 NULL，如果是 NULL 则设为空字符串
    const char *v = val ? val : "";

    // 构造命令: /opt/lantiq/bin/sfp_i2c -i[index] -s "[val]"
    snprintf(cmd, sizeof(cmd), "%s -i%d -s \"%s\"", SFP_I2C_BIN, index, v);

    return shell_run_cmd_no_capture(cmd);
}

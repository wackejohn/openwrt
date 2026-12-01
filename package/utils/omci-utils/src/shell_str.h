/*
 * shell_str.h - C 等价于 shell 的字符串/文本操作
 * 用于 vlanexec 等脚本转 C (uClibc 0.9.33, OpenWrt 19.07 Lantiq)
 *
 * 对应关系:
 *   cut -b N        -> shell_char_at()
 *   cut -c S-E      -> shell_substr()
 *   cut -f N -d D   -> shell_field()
 *   sed s/[:space:]//g -> shell_trim_whitespace() / shell_remove_whitespace()
 *   sed -n 'Np'     -> shell_line_n()
 *   grep -c "pat"   -> shell_grep_count() / shell_count_char()
 *   printf "%04x"   -> shell_hex4()
 *   echo X | sed 's/../& /g' -> shell_hex_to_spaced()
 *   attr_data= 解析 -> shell_meadg_attr()
 *   md 表实例解析   -> shell_md_instance()
 */

#ifndef SHELL_STR_H
#define SHELL_STR_H

#include <stddef.h>
#include <stdint.h>

/* 缓冲区建议大小 */
#define SHELL_STR_BUF  4096
#define SHELL_CMD_BUF  8192
#define SHELL_LINE_MAX 1024

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- 基础：裁剪与空白 ---------- */

/* 去掉首尾空白，结果写回 buf（会修改原串） */
void shell_trim(char *buf);

/* 去掉串中所有空白（空格、\t 等），结果写回 buf */
void shell_remove_whitespace(char *buf);

/* cut -b N：取第 N 个字符（1-based），返回该字符，若越界返回 '\0' */
char shell_char_at(const char *str, int one_based_index);

/* cut -c START-END：取 1-based [START,END] 子串，写入 out，最多 out_size-1 字符 */
void shell_substr(const char *str, int start_one, int end_one, char *out, size_t out_size);

/* cut -f N -d DELIM：取第 N 段（1-based），delim 单字符，写入 out */
void shell_field(const char *str, char delim, int field_one, char *out, size_t out_size);

/* 多分隔符链：先按 delim1 取第 f1 段，再在该段内按 delim2 取第 f2 段；可多次链式调用 */
void shell_field2(const char *str, char delim1, int f1, char delim2, int f2, char *out, size_t out_size);

/* ---------- 行与计数 ---------- */

/* sed -n 'Np'：从多行文本中取第 N 行（1-based），写入 out */
void shell_line_n(const char *multiline, int line_one, char *out, size_t out_size);

/* grep -c "substr"：在 multiline 中统计包含 substr 的行数 */
int shell_grep_count(const char *multiline, const char *substr);

/* 在 str 中统计字符 ch 出现次数（等价 echo $x | grep -o ':' | wc -l 当 ch==':'） */
int shell_count_char(const char *str, char ch);

/* 统计行数（按 \n） */
int shell_line_count(const char *multiline);

/* 十六进制串转数值，返回 -1 表示非法 */
long shell_hex_to_long(const char *hex);

/* ---------- 简单“正则”判断（不用 regex.h，避免 uClibc 差异） ---------- */

/* 是否为正整数 [1-9][0-9]*（不含前导零） */
int shell_match_positive_int(const char *str);

/* 是否恰好一个字符 'u' */
int shell_match_exact_u(const char *str);

/* 是否为 0-7 单数字 */
int shell_match_0_7(const char *str);

/* 是否为 u 或正整数 [u1-9][0-9]* */
int shell_match_u_or_positive(const char *str);

/* 是否包含字符 'u'（用于 uvlan 等判断） */
int shell_contains_u(const char *str);

/* ---------- 命令与文件 ---------- */

/* 执行 cmd，将 stdout 读入 buf，最多 buf_size-1 字符，保证 \0 结尾；返回 0 成功 */
int shell_run_cmd(const char *cmd, char *buf, size_t buf_size);

/* 执行 cmd，无输出捕获（如 system），返回退出码 */
int shell_run_cmd_no_capture(const char *cmd);

/* [新增] 执行 cmd (如 "dmesg") 并统计输出中包含 substr 的行数 (原生 grep -c 实现) */
int shell_cmd_grep_count(const char *cmd, const char *substr);

/* 读文件path 全部内容到 buf（或前 buf_size-1 字节），保证 \0；返回 0 成功 */
int shell_read_file(const char *path, char *buf, size_t buf_size);

/* 读 path 第 line_one 行（1-based）到 out */
int shell_read_file_line_n(const char *path, int line_one, char *out, size_t out_size);

/* 写 buf 到 path（覆盖） */
int shell_write_file(const char *path, const char *buf);

/* 追加 buf 到 path */
int shell_append_file(const char *path, const char *buf);

/* 在 path 中把第一次出现的 old 替换为 new（整行或整文件按需）；若 old 在 line 中则替换该行后写回 */
int shell_file_replace_first(const char *path, const char *old, const char *new);

/* 在内存中把 src 里第一次出现的 old 替换为 new，结果写入 out，最多 out_size-1 字符 */
void shell_replace_first(const char *src, const char *old, const char *new, char *out, size_t out_size);

/* ---------- OMCI 解析（meadg / md 输出） ---------- */

/* 从 meadg 输出行取 attr_data= 后的十六进制并去掉空格，写入 out（如 "5a544547"） */
void shell_meadg_attr(const char *line, char *out, size_t out_size);

/* 从 md 表行 "| 171 | 1 (0x0001) | Extended VLAN..." 取实例数字，写入 out（如 "1"）；找不到返回 -1 */
int shell_md_instance(const char *line, char *out, size_t out_size);

/* 在 multiline 中找包含 substr 的第一行，写入 out */
void shell_grep_first_line(const char *multiline, const char *substr, char *out, size_t out_size);

/* 在 multiline 中找包含 substr 的最后一行，写入 out */
void shell_grep_last_line(const char *multiline, const char *substr, char *out, size_t out_size);

/* ---------- 目录/存在性 ---------- */

/* ls dir | grep pattern：在 dir 下找名字包含 pattern 的第一个文件名，写入 out；找不到 out[0]='\0' */
void shell_ls_grep(const char *dir, const char *pattern, char *out, size_t out_size);

/* 文件是否存在 */
int shell_file_exists(const char *path);

/* ---------- UCI 统一接口 ---------- */

/* uci -q get key，结果写入 out，返回 0 成功 */
int shell_uci_get(const char *key, char *out, size_t out_size);

/* uci -q set key=val，返回 0 成功 */
int shell_uci_set(const char *key, const char *val);

/* uci -q commit config，返回 0 成功 */
int shell_uci_commit(const char *config);

/* uci -q delete key，返回 0 成功 */
int shell_uci_delete(const char *key);

/* ---------- 通用工具 ---------- */

/* 判断配置值是否启用 (仅当值为 "1" 时返回 1，否则返回 0) */
int shell_is_enabled(const char *val);

/* ---------- FW_ENV (U-Boot Env) ---------- */
int shell_fw_getenv(const char *key, char *out, size_t out_size);
int shell_fw_setenv(const char *key, const char *val);

/* ---------- SFP I2C ---------- */
int shell_sfp_i2c_set(int index, const char *val);

#ifdef __cplusplus
}
#endif

#endif /* SHELL_STR_H */

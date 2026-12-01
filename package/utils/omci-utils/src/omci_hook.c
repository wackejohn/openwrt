#include <stdio.h>

int main(int argc, char *argv[]) {
    // 获取参数，如果参数不存在则使用空字符串 "" 代替，防止 Segfault
    // Shell 中的 $1, $2, $3 对应 argv[1], argv[2], argv[3]
    const char *cmd      = (argc > 1) ? argv[1] : "";
    const char *class_id = (argc > 2) ? argv[2] : "";
    const char *instance = (argc > 3) ? argv[3] : "";

    // 输出日志信息
    // 对应: echo "[omcid-hook] cmd $1 class $2 instance $3"
    printf("[omcid-hook] cmd %s class %s instance %s\n", cmd, class_id, instance);

    return 0;
}

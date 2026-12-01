#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/select.h>
#include <sys/time.h>

// 定义管道路径格式，这里改成了 ocal
#define CMD_PIPE_FMT "/tmp/pipe/ocal_%d_cmd"
#define ACK_PIPE_FMT "/tmp/pipe/ocal_%d_ack"
#define MAX_BUF 4096
#define TIMEOUT_SEC 3  // 设置超时时间为3秒

int main(int argc, char *argv[]) {
    int pipe_no = 0;
    int start_arg = 1;

    // --- 1. 参数解析 (对应 case "$1" in ...) ---
    if (argc > 1) {
        if (strcmp(argv[1], "0") == 0 || strcmp(argv[1], "1") == 0 || strcmp(argv[1], "2") == 0) {
            pipe_no = atoi(argv[1]);
            start_arg = 2; // 跳过管道号参数
        }
    }

    // --- 2. 拼接命令字符串 (对应 echo "$*") ---
    char cmd_buffer[MAX_BUF];
    cmd_buffer[0] = '\0';

    for (int i = start_arg; i < argc; i++) {
        strncat(cmd_buffer, argv[i], sizeof(cmd_buffer) - strlen(cmd_buffer) - 1);
        // 参数之间加空格
        if (i < argc - 1) {
            strncat(cmd_buffer, " ", sizeof(cmd_buffer) - strlen(cmd_buffer) - 1);
        }
    }
    // 补充换行符
    strncat(cmd_buffer, "\n", sizeof(cmd_buffer) - strlen(cmd_buffer) - 1);

    char path_buf[128];

    // --- 3. 写入命令管道 (对应 echo "$*" > ..._cmd) ---
    snprintf(path_buf, sizeof(path_buf), CMD_PIPE_FMT, pipe_no);

    FILE *fp_cmd = fopen(path_buf, "w");
    if (fp_cmd == NULL) {
        perror("Error opening CMD pipe");
        return 1;
    }
    fputs(cmd_buffer, fp_cmd);
    fclose(fp_cmd);

    // --- 4. 读取响应管道 (对应 result=`cat ..._ack`) ---
    snprintf(path_buf, sizeof(path_buf), ACK_PIPE_FMT, pipe_no);

    // 使用非阻塞方式打开，配合 select 防止卡死
    int fd_ack = open(path_buf, O_RDONLY | O_NONBLOCK);
    if (fd_ack < 0) {
        perror("Error opening ACK pipe");
        return 1;
    }

    fd_set read_fds;
    struct timeval tv;
    char result_buf[MAX_BUF];
    int ret;

    while (1) {
        FD_ZERO(&read_fds);
        FD_SET(fd_ack, &read_fds);

        // 设置超时
        tv.tv_sec = TIMEOUT_SEC;
        tv.tv_usec = 0;

        // 等待数据
        ret = select(fd_ack + 1, &read_fds, NULL, NULL, &tv);

        if (ret == -1) {
            perror("Select error");
            close(fd_ack);
            return 1;
        } else if (ret == 0) {
            // --- 超时退出 ---
            fprintf(stderr, "Error: Timeout waiting for OCAL response (pipe %d)\n", pipe_no);
            close(fd_ack);
            return 1;
        } else {
            // --- 有数据可读 ---
            if (FD_ISSET(fd_ack, &read_fds)) {
                int n = read(fd_ack, result_buf, sizeof(result_buf) - 1);
                if (n > 0) {
                    result_buf[n] = '\0';
                    printf("%s", result_buf); // 输出结果
                    // 假设读到数据即结束，如果数据量大可能需要继续读，视具体协议而定
                    // 对于简单的 echo/cat 交互，通常一次 read 后如果后面没数据了会再次 select 然后读到 0
                    // 这里为了简单和快速响应，读到数据后继续循环直到 EOF 或超时
                    continue;
                } else if (n == 0) {
                    // EOF
                    break;
                } else {
                    perror("Read error");
                    break;
                }
            }
        }
    }

    close(fd_ack);
    return 0;
}

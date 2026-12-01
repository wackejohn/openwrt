#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/select.h>
#include <sys/time.h>

#define CMD_PIPE_FMT "/tmp/pipe/omci_%d_cmd"
#define ACK_PIPE_FMT "/tmp/pipe/omci_%d_ack"
#define MAX_BUF 4096
#define TIMEOUT_SEC 3  // 设置超时时间为3秒，防止卡死

int main(int argc, char *argv[]) {
    int pipe_no = 0;
    int start_arg = 1;

    // --- 1. 参数解析 (对应脚本中的 case "$1" in ...) ---
    if (argc > 1) {
        if (strcmp(argv[1], "0") == 0 || strcmp(argv[1], "1") == 0 || strcmp(argv[1], "2") == 0) {
            pipe_no = atoi(argv[1]);
            start_arg = 2; // 类似于脚本中的 shift，从第2个参数开始处理
        }
    }

    // --- 2. 拼接命令字符串 (对应 echo "$*") ---
    char cmd_buffer[MAX_BUF];
    cmd_buffer[0] = '\0';

    for (int i = start_arg; i < argc; i++) {
        // 拼接参数
        strncat(cmd_buffer, argv[i], sizeof(cmd_buffer) - strlen(cmd_buffer) - 1);
        // 如果不是最后一个参数，加空格
        if (i < argc - 1) {
            strncat(cmd_buffer, " ", sizeof(cmd_buffer) - strlen(cmd_buffer) - 1);
        }
    }
    // 补充换行符，模拟 echo 的行为
    strncat(cmd_buffer, "\n", sizeof(cmd_buffer) - strlen(cmd_buffer) - 1);

    char path_buf[128];

    // --- 3. 写入命令管道 (对应 echo "$*" > ..._cmd) ---
    snprintf(path_buf, sizeof(path_buf), CMD_PIPE_FMT, pipe_no);

    // 打开命令管道 (Write Only)
    FILE *fp_cmd = fopen(path_buf, "w");
    if (fp_cmd == NULL) {
        perror("Error opening CMD pipe");
        return 1;
    }
    fputs(cmd_buffer, fp_cmd);
    fclose(fp_cmd);

    // --- 4. 读取响应管道 (对应 result=`cat ..._ack`) ---
    // 关键改进：使用非阻塞 I/O + Select 防止卡死
    snprintf(path_buf, sizeof(path_buf), ACK_PIPE_FMT, pipe_no);

    int fd_ack = open(path_buf, O_RDONLY | O_NONBLOCK);
    if (fd_ack < 0) {
        perror("Error opening ACK pipe");
        return 1;
    }

    fd_set read_fds;
    struct timeval tv;
    char result_buf[MAX_BUF];
    int ret,total_read = 0;
    while (1) {
        FD_ZERO(&read_fds);
        FD_SET(fd_ack, &read_fds);

        // 第一次等待 3 秒，如果已经读到了部分数据，后续切片等待只需 100 毫秒
        tv.tv_sec = (total_read == 0) ? TIMEOUT_SEC : 0;
        tv.tv_usec = (total_read == 0) ? 0 : 100000;

        ret = select(fd_ack + 1, &read_fds, NULL, NULL, &tv);

        if (ret == -1) {
            break;
        } else if (ret == 0) {
            // 超时！
            if (total_read > 0) {
                // 如果已经读过数据了，现在的超时说明对方发完了，这是正常结束
                break;
            } else {
                // 如果一个字节都没读到就超时，说明 OMCID 真的没响应（或者挂了）
                fprintf(stderr, "Error: Timeout waiting for response (pipe %d)\n", pipe_no);
                close(fd_ack);
                return 1;
            }
        } else {
            if (FD_ISSET(fd_ack, &read_fds)) {
                int n = read(fd_ack, result_buf, sizeof(result_buf) - 1);
                if (n > 0) {
                    result_buf[n] = '\0';
                    printf("%s", result_buf);
                    total_read += n; // 记录已读字节数
                    continue;
                } else {
                    break; // EOF 或读取错误
                }
            }
        }
    }

    close(fd_ack);
    return 0;
}

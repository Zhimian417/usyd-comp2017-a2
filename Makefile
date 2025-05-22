# 编译器和编译参数
CC := gcc
CFLAGS := -Wall -Wextra -pthread

# 默认目标
all: server

# 生成 server 可执行文件
server: source/server.c
	$(CC) $(CFLAGS) -o server source/server.c

# 清理目标
clean:
	rm -f server
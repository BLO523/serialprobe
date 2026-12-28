#ifndef SERIALPROBE_H
#define SERIALPROBE_H

#include <windows.h>

#define APP_NAME    "SerialProbe"
#define APP_VERSION "2.1.0"
#define MAX_PORTS   128

/* 单个串口设备信息（由 core 枚举填充，GUI 与 CLI 共用） */
typedef struct {
    char port[16];       /* COM10 */
    int  com;            /* 10 */
    char desc[320];      /* 友好名称，如 USB-SERIAL CH340 (COM10) */
    char dev_desc[256];  /* 设备描述 */
    char mfg[160];       /* 厂商 */
    char vid[8];         /* 4 位十六进制 USB VID，如 1A86 */
    char pid[8];         /* 4 位十六进制 USB PID，如 7523 */
    char serial[128];    /* 真实序列号（自动生成的实例 ID 不计入） */
    char instance[400];  /* 设备实例 ID */
    char service[96];    /* 驱动服务名，如 CH341SER / usbser */
    char location[192];  /* 端口位置信息 */
    char source[16];     /* setupapi | registry */
    int  state;          /* 0 未知 / 1 空闲 / 2 占用 / 3 异常 */
} PortInfo;

/* 枚举当前在位串口，返回数量（<= max），按 COM 号升序 */
int enumerate_ports(PortInfo *out, int max);

/* 尝试独占打开端口：0 未知 / 1 空闲 / 2 占用 / 3 异常 */
int probe_port_state(const char *port);

/* 命令行模式入口（真实入口 main 位于 gui.c，负责分派 GUI/CLI） */
int cli_main(int argc, char **argv);

/* 图形界面模式入口 */
int gui_main(void);

#endif

/*
 * serialprobe.c — 轻量级 Windows 串口设备探测工具
 *
 * 设计目标：体积最小、零运行库依赖、毫秒级启动。
 * 实现方式：纯 C + Win32 SetupAPI（枚举设备）+ 注册表 SERIALCOMM（兜底）。
 * 构建方式：build.bat（MSVC /MT 静态运行库）→ 单文件 serialprobe.exe。
 */
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include <initguid.h>
#include <devguid.h>
#include <setupapi.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

#include "serialprobe.h"

typedef struct {
    int json;
    int test;
    int watch;
    int list;
} Options;

/* ───────────────────────── 轻量输出（不依赖 stdio） ───────────────────────── */

/* 直接 WriteFile 到标准输出/错误句柄（which: 0=输出, 1=错误），
 * 把 '\n' 展开为 "\r\n"，与文本模式 printf 的行为保持一致。 */
static void out_raw(int which, const char *s, int n) {
    if (n <= 0) return;
    HANDLE h = GetStdHandle(which ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE);
    if (h == NULL || h == INVALID_HANDLE_VALUE) return;
    char buf[512];
    int p = 0;
    DWORD wr;
    for (int i = 0; i < n; i++) {
        if (s[i] == '\n') { buf[p++] = '\r'; buf[p++] = '\n'; }
        else buf[p++] = s[i];
        if (p >= 508) { WriteFile(h, buf, (DWORD)p, &wr, NULL); p = 0; }
    }
    if (p > 0) WriteFile(h, buf, (DWORD)p, &wr, NULL);
}

static void out_str(int which, const char *s) {
    if (s) out_raw(which, s, (int)strlen(s));
}

static void out_ch(int which, char c) {
    out_raw(which, &c, 1);
}

/* 用 user32 的 wvsprintfA 做格式化（支持 %s %c %d %u %x、宽度与 0 填充），
 * 从而不必链接 CRT 里约 40KB 的格式化实现。 */
static void out_fmt(int which, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = wvsprintfA(buf, fmt, ap);
    va_end(ap);
    if (n > 1024) n = 1024;
    out_raw(which, buf, n);
}

static void fmt_small(char *buf, size_t sz, const char *fmt, ...) {
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = wvsprintfA(tmp, fmt, ap);
    va_end(ap);
    if (!buf || sz == 0) return;
    if (n < 0) n = 0;
    if ((size_t)n >= sz) n = (int)(sz - 1);
    memcpy(buf, tmp, (size_t)n);
    buf[n] = '\0';
}


/* ───────────────────────── 字符串工具 ───────────────────────── */

static char *to_utf8(const wchar_t *w, char *out, int outsz) {
    if (!out || outsz <= 0) return out;
    out[0] = '\0';
    if (w && w[0]) {
        if (WideCharToMultiByte(CP_UTF8, 0, w, -1, out, outsz, NULL, NULL) <= 0)
            out[0] = '\0';
    }
    return out;
}

static const wchar_t *wcsistr(const wchar_t *hay, const wchar_t *needle) {
    if (!hay || !needle) return NULL;
    size_t nlen = wcslen(needle);
    if (!nlen) return hay;
    for (const wchar_t *p = hay; *p; ++p) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               towlower((wint_t)p[i]) == towlower((wint_t)needle[i]))
            ++i;
        if (i == nlen) return p;
    }
    return NULL;
}

static int hexval(wchar_t c) {
    if (c >= L'0' && c <= L'9') return c - L'0';
    if (c >= L'a' && c <= L'f') return c - L'a' + 10;
    if (c >= L'A' && c <= L'F') return c - L'A' + 10;
    return -1;
}

/* 在 s 中查找 key（如 "VID_"）并读取其后 4 位十六进制 */
static BOOL hex4_after(const wchar_t *s, const wchar_t *key, char out[5]) {
    static const char HEX[] = "0123456789ABCDEF";
    if (!s || !out) return FALSE;
    out[0] = '\0';
    const wchar_t *p = wcsistr(s, key);
    if (!p) return FALSE;
    p += wcslen(key);
    char tmp[5];
    for (int i = 0; i < 4; i++) {
        int h = hexval(p[i]);
        if (h < 0) { out[0] = '\0'; return FALSE; }
        tmp[i] = HEX[h];
    }
    tmp[4] = '\0';
    memcpy(out, tmp, 5);
    return TRUE;
}

/* 从友好名称中解析 "(COM10)" 里的端口号 */
static int parse_com_w(const wchar_t *s) {
    if (!s) return 0;
    const wchar_t *p = s;
    while ((p = wcsistr(p, L"(COM")) != NULL) {
        p += 4;
        int num = 0, digits = 0;
        while (*p >= L'0' && *p <= L'9' && digits < 5) {
            num = num * 10 + (int)(*p - L'0');
            ++p;
            ++digits;
        }
        if (digits > 0 && *p == L')') return num;
    }
    return 0;
}

static int port_number(const char *port) {
    if (!port || _strnicmp(port, "COM", 3) != 0) return 0;
    return atoi(port + 3);
}

/* 从实例 ID 末段提取真实序列号（末段含 '&' 则为系统自动生成，跳过） */
static void extract_serial(const wchar_t *inst, char out[128]) {
    out[0] = '\0';
    if (!inst) return;
    const wchar_t *last = wcsrchr(inst, L'\\');
    if (!last) return;
    ++last;
    if (!*last) return;
    wchar_t buf[128];
    wcsncpy(buf, last, 127);
    buf[127] = L'\0';
    if (_wcsicmp(buf, L"0") == 0) return;
    for (const wchar_t *q = buf; *q; ++q)
        if (*q == L'&') return;
    to_utf8(buf, out, 128);
}

/* ───────────────────────── 设备枚举 ───────────────────────── */

static BOOL get_prop(HDEVINFO hi, PSP_DEVINFO_DATA di, DWORD prop,
                     wchar_t *buf, DWORD cch) {
    DWORD type = 0, size = 0;
    buf[0] = L'\0';
    if (!SetupDiGetDeviceRegistryPropertyW(hi, di, prop, &type,
                                           (PBYTE)buf, cch * sizeof(wchar_t), &size))
        return FALSE;
    if (type != REG_SZ && type != REG_MULTI_SZ) {
        buf[0] = L'\0';
        return FALSE;
    }
    DWORD n = size / sizeof(wchar_t);
    if (n >= cch) n = cch - 1;
    buf[n] = L'\0';
    return TRUE;
}

static int find_port(PortInfo *list, int n, const char *port) {
    for (int i = 0; i < n; i++)
        if (_stricmp(list[i].port, port) == 0) return i;
    return -1;
}

/* 注册表 SERIALCOMM 兜底：列出驱动层已注册的串口 */
static int read_serialcomm(char out[][16], int max) {
    HKEY hk;
    int n = 0;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"HARDWARE\\DEVICEMAP\\SERIALCOMM", 0, KEY_READ, &hk) != ERROR_SUCCESS)
        return 0;
    for (DWORD i = 0; n < max; i++) {
        wchar_t name[256];
        WCHAR data[256];
        DWORD nlen = 256, type = 0, dlen = sizeof(data);
        LONG rc = RegEnumValueW(hk, i, name, &nlen, NULL, &type, (LPBYTE)data, &dlen);
        if (rc == ERROR_NO_MORE_ITEMS) break;
        if (rc != ERROR_SUCCESS) continue;
        if ((type != REG_SZ && type != REG_EXPAND_SZ) || dlen < sizeof(wchar_t)) continue;
        data[(dlen / sizeof(wchar_t)) - 1] = L'\0';
        char tmp[16];
        to_utf8(data, tmp, sizeof(tmp));
        if (port_number(tmp) > 0) {
            fmt_small(out[n], 16, "%s", tmp);
            ++n;
        }
    }
    RegCloseKey(hk);
    return n;
}

int enumerate_ports(PortInfo *out, int max) {
    int n = 0;

    /* 1) SetupAPI：从"端口 (COM 和 LPT)"设备类枚举当前在位的设备 */
    HDEVINFO hi = SetupDiGetClassDevsW(&GUID_DEVCLASS_PORTS, NULL, NULL, DIGCF_PRESENT);
    if (hi != INVALID_HANDLE_VALUE) {
        SP_DEVINFO_DATA di;
        di.cbSize = sizeof(di);
        for (DWORD idx = 0; n < max && SetupDiEnumDeviceInfo(hi, idx, &di); ++idx) {
            wchar_t friendly[512], desc[256], mfg[128], svc[64];
            wchar_t hwid[512], loc[128], inst[512];

            get_prop(hi, &di, SPDRP_FRIENDLYNAME, friendly, 512);
            get_prop(hi, &di, SPDRP_DEVICEDESC, desc, 256);
            int com = parse_com_w(friendly);
            if (com <= 0) com = parse_com_w(desc);
            if (com <= 0) continue; /* 跳过 LPT 等非串口设备 */

            get_prop(hi, &di, SPDRP_MFG, mfg, 128);
            get_prop(hi, &di, SPDRP_SERVICE, svc, 64);
            get_prop(hi, &di, SPDRP_HARDWAREID, hwid, 512);
            get_prop(hi, &di, SPDRP_LOCATION_INFORMATION, loc, 128);
            inst[0] = L'\0';
            SetupDiGetDeviceInstanceIdW(hi, &di, inst, 512, NULL);

            PortInfo *p = &out[n];
            memset(p, 0, sizeof(*p));
            fmt_small(p->port, sizeof(p->port), "COM%d", com);
            p->com = com;
            if (friendly[0]) to_utf8(friendly, p->desc, sizeof(p->desc));
            else             to_utf8(desc, p->desc, sizeof(p->desc));
            to_utf8(desc, p->dev_desc, sizeof(p->dev_desc));
            to_utf8(mfg, p->mfg, sizeof(p->mfg));
            to_utf8(svc, p->service, sizeof(p->service));
            to_utf8(loc, p->location, sizeof(p->location));
            to_utf8(inst, p->instance, sizeof(p->instance));

            if (!hex4_after(inst, L"VID_", p->vid) || !hex4_after(inst, L"PID_", p->pid)) {
                if (!p->vid[0]) hex4_after(hwid, L"VID_", p->vid);
                if (!p->pid[0]) hex4_after(hwid, L"PID_", p->pid);
            }
            extract_serial(inst, p->serial);
            fmt_small(p->source, sizeof(p->source), "%s", "setupapi");
            ++n;
        }
        SetupDiDestroyDeviceInfoList(hi);
    }

    /* 2) 注册表兜底：补上 SetupAPI 没覆盖到的端口 */
    char reg_ports[MAX_PORTS][16];
    int rn = read_serialcomm(reg_ports, MAX_PORTS);
    for (int i = 0; i < rn && n < max; i++) {
        if (find_port(out, n, reg_ports[i]) >= 0) continue;
        PortInfo *p = &out[n];
        memset(p, 0, sizeof(*p));
        fmt_small(p->port, sizeof(p->port), "%s", reg_ports[i]);
        p->com = port_number(p->port);
        fmt_small(p->desc, sizeof(p->desc), "%s", "(device info unavailable)");
        fmt_small(p->source, sizeof(p->source), "%s", "registry");
        ++n;
    }

    /* 3) 按 COM 编号升序排序 */
    for (int i = 1; i < n; i++) {
        PortInfo key = out[i];
        int j = i - 1;
        while (j >= 0 && out[j].com > key.com) {
            out[j + 1] = out[j];
            --j;
        }
        out[j + 1] = key;
    }
    return n;
}

/* 尝试独占打开端口，判断空闲/占用（注意：可能复位部分 Arduino 等设备） */
int probe_port_state(const char *port) {
    wchar_t path[32] = L"\\\\.\\";
    size_t len = strlen(port);
    if (len == 0 || len > 20) return 3;
    for (size_t i = 0; i < len; i++)
        path[4 + i] = (wchar_t)(unsigned char)port[i];
    path[4 + len] = L'\0';

    HANDLE h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                           OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        if (e == ERROR_ACCESS_DENIED || e == ERROR_SHARING_VIOLATION) return 2;
        return 3;
    }
    CloseHandle(h);
    return 1;
}

static const char *state_text(int s) {
    switch (s) {
    case 1: return "Free";
    case 2: return "In use";
    case 3: return "Error";
    default: return "-";
    }
}

static const char *state_json(int s) {
    switch (s) {
    case 1: return "free";
    case 2: return "in_use";
    case 3: return "error";
    default: return "unknown";
    }
}

/* ───────────────────────── 终端显示宽度（UTF-8） ───────────────────────── */

static int cp_width(unsigned cp) {
    if (cp == 0 || cp < 0x20 || (cp >= 0x7f && cp < 0xa0)) return 0;
    if (cp >= 0x0300 && cp <= 0x036f) return 0; /* 组合字符 */
    if ((cp >= 0x1100 && cp <= 0x115f) || (cp >= 0x2e80 && cp <= 0x303e) ||
        (cp >= 0x3041 && cp <= 0x33ff) || (cp >= 0x3400 && cp <= 0x4dbf) ||
        (cp >= 0x4e00 && cp <= 0x9fff) || (cp >= 0xa000 && cp <= 0xa4cf) ||
        (cp >= 0xac00 && cp <= 0xd7a3) || (cp >= 0xf900 && cp <= 0xfaff) ||
        (cp >= 0xfe30 && cp <= 0xfe4f) || (cp >= 0xff00 && cp <= 0xff60) ||
        (cp >= 0xffe0 && cp <= 0xffe6) || (cp >= 0x20000 && cp <= 0x3fffd))
        return 2;
    return 1;
}

static int utf8_decode(const unsigned char *p, unsigned *cp) {
    if (*p < 0x80) { *cp = *p; return 1; }
    if ((*p & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) {
        *cp = ((unsigned)(*p & 0x1F) << 6) | (unsigned)(p[1] & 0x3F);
        return 2;
    }
    if ((*p & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
        *cp = ((unsigned)(*p & 0x0F) << 12) | ((unsigned)(p[1] & 0x3F) << 6) |
              (unsigned)(p[2] & 0x3F);
        return 3;
    }
    if ((*p & 0xF8) == 0xF0 && (p[1] & 0xC0) == 0x80 &&
        (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80) {
        *cp = ((unsigned)(*p & 0x07) << 18) | ((unsigned)(p[1] & 0x3F) << 12) |
              ((unsigned)(p[2] & 0x3F) << 6) | (unsigned)(p[3] & 0x3F);
        return 4;
    }
    *cp = *p;
    return 1;
}

static int display_width(const char *s) {
    int w = 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        unsigned cp;
        int len = utf8_decode(p, &cp);
        p += len;
        w += cp_width(cp);
    }
    return w;
}

static void print_padded(const char *s, int width) {
    out_str(0, s);
    int w = display_width(s);
    while (w++ < width) out_ch(0, ' ');
}

static void truncate_utf8(const char *s, int maxw, char *out, size_t outsz) {
    int w = 0;
    size_t o = 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        unsigned cp;
        int len = utf8_decode(p, &cp);
        int cw = cp_width(cp);
        if (w + cw > maxw || o + (size_t)len + 1 > outsz) break;
        memcpy(out + o, p, (size_t)len);
        o += (size_t)len;
        w += cw;
        p += len;
    }
    out[o] = '\0';
}

/* ───────────────────────── 输出：表格 ───────────────────────── */

static void make_vidpid(const PortInfo *p, char *out, size_t sz) {
    if (p->vid[0] && p->pid[0])      fmt_small(out, sz, "%s:%s", p->vid, p->pid);
    else if (p->vid[0])              fmt_small(out, sz, "%s:----", p->vid);
    else if (p->pid[0])              fmt_small(out, sz, "----:%s", p->pid);
    else                             fmt_small(out, sz, "%s", "-");
}

enum { C_PORT, C_VIDPID, C_MFG, C_DESC, C_SVC, C_SERIAL, C_STATE, C_COUNT };

static int col_cap(int c) {
    switch (c) {
    case C_DESC:   return 64;
    case C_MFG:    return 28;
    case C_SERIAL: return 24;
    default:       return 24;
    }
}

static void fill_cells(const PortInfo *p, char vp[16], const char *cells[C_COUNT]) {
    make_vidpid(p, vp, 16);
    cells[C_PORT]   = p->port;
    cells[C_VIDPID] = vp;
    cells[C_MFG]    = p->mfg[0] ? p->mfg : "-";
    cells[C_DESC]   = p->desc[0] ? p->desc : "-";
    cells[C_SVC]    = p->service[0] ? p->service : "-";
    cells[C_SERIAL] = p->serial[0] ? p->serial : "-";
    cells[C_STATE]  = state_text(p->state);
}

static void print_table(PortInfo *ports, int n, int test) {
    static const char *heads[C_COUNT] = { "Port", "VID:PID", "Manufacturer", "Description", "Driver", "Serial", "State" };
    int cols = test ? C_COUNT : C_STATE;
    int widths[C_COUNT];

    for (int c = 0; c < cols; c++) widths[c] = display_width(heads[c]);

    for (int i = 0; i < n; i++) {
        char vp[16];
        const char *cells[C_COUNT];
        fill_cells(&ports[i], vp, cells);
        for (int c = 0; c < cols; c++) {
            int w = display_width(cells[c]);
            int cap = col_cap(c);
            if (w > cap) w = cap;
            if (w > widths[c]) widths[c] = w;
        }
    }

    for (int c = 0; c < cols; c++) {
        print_padded(heads[c], widths[c]);
        out_str(0, c == cols - 1 ? "\n" : "  ");
    }
    for (int c = 0; c < cols; c++) {
        for (int k = 0; k < widths[c]; k++) out_ch(0, '-');
        out_str(0, c == cols - 1 ? "\n" : "  ");
    }

    for (int i = 0; i < n; i++) {
        char vp[16], tbuf[256];
        const char *cells[C_COUNT];
        fill_cells(&ports[i], vp, cells);
        for (int c = 0; c < cols; c++) {
            int cap = col_cap(c);
            if (display_width(cells[c]) > cap) {
                truncate_utf8(cells[c], cap, tbuf, sizeof(tbuf));
                cells[c] = tbuf;
            }
            print_padded(cells[c], widths[c]);
            out_str(0, c == cols - 1 ? "\n" : "  ");
        }
    }

    if (n == 0) {
        out_str(0, "\nNo serial ports found.\n");
    } else if (test) {
        int free_n = 0, busy = 0, err = 0;
        for (int i = 0; i < n; i++) {
            if (ports[i].state == 1) ++free_n;
            else if (ports[i].state == 2) ++busy;
            else if (ports[i].state == 3) ++err;
        }
        out_fmt(0, "\n%d serial port(s) found (free %d, in use %d, error %d).\n",
                n, free_n, busy, err);
    } else {
        out_fmt(0, "\n%d serial port(s) found.\n", n);
    }
}

/* ───────────────────────── 输出：JSON ───────────────────────── */

static void json_escape(const char *s) {
    out_ch(0, '"');
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        unsigned char c = *p;
        if (c == '"')       out_str(0, "\\\"");
        else if (c == '\\') out_str(0, "\\\\");
        else if (c == '\n') out_str(0, "\\n");
        else if (c == '\r') out_str(0, "\\r");
        else if (c == '\t') out_str(0, "\\t");
        else if (c < 0x20)  out_fmt(0, "\\u%04x", c);
        else                out_ch(0, (char)c);
    }
    out_ch(0, '"');
}

static void jstr(const char *key, const char *val) {
    out_fmt(0, "\"%s\": ", key);
    json_escape(val);
    out_str(0, ", ");
}

static void print_json_port(const PortInfo *p) {
    out_str(0, "{");
    jstr("port", p->port);
    jstr("description", p->desc);
    jstr("device_description", p->dev_desc);
    jstr("manufacturer", p->mfg);
    jstr("vid", p->vid);
    jstr("pid", p->pid);
    jstr("serial", p->serial);
    jstr("instance_id", p->instance);
    jstr("service", p->service);
    jstr("location", p->location);
    jstr("source", p->source);
    out_str(0, "\"state\": ");
    json_escape(state_json(p->state));
    out_str(0, "}");
}

static void print_json(PortInfo *ports, int n, int compact) {
    if (compact) {
        out_fmt(0, "{\"count\": %d, \"ports\": [", n);
        for (int i = 0; i < n; i++) {
            if (i) out_str(0, ", ");
            print_json_port(&ports[i]);
        }
        out_str(0, "]}\n");
        return;
    }
    out_fmt(0, "{\n  \"count\": %d,\n  \"ports\": [", n);
    if (n == 0) {
        out_str(0, "]\n}\n");
        return;
    }
    out_str(0, "\n");
    for (int i = 0; i < n; i++) {
        out_str(0, "    ");
        print_json_port(&ports[i]);
        out_fmt(0, "%s\n", i + 1 < n ? "," : "");
    }
    out_str(0, "  ]\n}\n");
}

/* ───────────────────────── 监视模式 ───────────────────────── */

static void timestamp(char *buf, size_t sz) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    fmt_small(buf, sz, "[%02u:%02u:%02u]", st.wHour, st.wMinute, st.wSecond);
}

static int run_watch(const Options *opt) {
    static PortInfo prev[MAX_PORTS], cur[MAX_PORTS];
    int prev_n = 0, first = 1;

    for (;;) {
        int cur_n = enumerate_ports(cur, MAX_PORTS);

        if (opt->test) {
            for (int i = 0; i < cur_n; i++) {
                int pi = first ? -1 : find_port(prev, prev_n, cur[i].port);
                if (pi >= 0 && strcmp(prev[pi].instance, cur[i].instance) == 0)
                    cur[i].state = prev[pi].state; /* 已在位设备沿用旧状态，避免反复打开 */
                else
                    cur[i].state = probe_port_state(cur[i].port);
            }
        }

        if (first) {
            if (opt->json) print_json(cur, cur_n, 0);
            else {
                print_table(cur, cur_n, opt->test);
                out_str(0, "\nMonitoring every 500ms, press Ctrl+C to exit...\n");
            }
            first = 0;
        } else {
            int changed = 0;
            for (int i = 0; i < prev_n; i++) {
                if (find_port(cur, cur_n, prev[i].port) < 0) {
                    char ts[16];
                    timestamp(ts, sizeof(ts));
                    out_fmt(0, "%s - removed %s  %s\n", ts, prev[i].port, prev[i].desc);
                    changed = 1;
                }
            }
            for (int i = 0; i < cur_n; i++) {
                int pi = find_port(prev, prev_n, cur[i].port);
                if (pi < 0) {
                    char ts[16];
                    timestamp(ts, sizeof(ts));
                    out_fmt(0, "%s + added %s  %s\n", ts, cur[i].port, cur[i].desc);
                    changed = 1;
                } else if (strcmp(prev[pi].instance, cur[i].instance) != 0 ||
                           strcmp(prev[pi].desc, cur[i].desc) != 0) {
                    char ts[16];
                    timestamp(ts, sizeof(ts));
                    out_fmt(0, "%s ~ changed %s  %s\n", ts, cur[i].port, cur[i].desc);
                    changed = 1;
                }
            }
            if (changed) {
                if (opt->json) {
                    print_json(cur, cur_n, 1);
                } else {
                    out_ch(0, '\n');
                    print_table(cur, cur_n, opt->test);
                }
            }
        }

        prev_n = cur_n;
        if (cur_n > 0) memcpy(prev, cur, (size_t)cur_n * sizeof(PortInfo));
        Sleep(500);
    }
}

/* ───────────────────────── 命令行接口 ───────────────────────── */

static void usage(int which) {
    /* wvsprintfA 的输出缓冲上限为 1024 字符，帮助文本分成多段输出 */
    out_fmt(which,
        "%s %s - lightweight Windows serial port probe / serial monitor\n"
        "\n"
        "Usage: serialprobe [options]\n"
        "  Run with no arguments (or double-click the exe) to open the GUI: Serial Monitor.\n"
        "  Run with any option below to use CLI mode (for scripts and automation; from\n"
        "  cmd/PowerShell use a pipe or redirection, e.g. serialprobe -j > ports.json).\n"
        "\n",
        APP_NAME, APP_VERSION);
    out_fmt(which,
        "Options:\n"
        "  -g, --gui       Open the GUI (Serial Monitor)\n"
        "  -l, --list      List serial ports as a table\n"
        "  -j, --json      Output in JSON format\n"
        "  -t, --test      Try to open each port exclusively to detect free / in-use\n"
        "                  (note: may reset some devices such as Arduino boards)\n"
        "  -w, --watch     Watch for port changes, refresh every 500ms (Ctrl+C to exit)\n"
        "  -h, --help      Show this help\n"
        "  -V, --version   Show version\n"
        "\n");
    out_fmt(which,
        "Examples:\n"
        "  serialprobe                 Open the GUI (Serial Monitor)\n"
        "  serialprobe -l              List serial ports as a table\n"
        "  serialprobe -t              List ports and check whether they are in use\n"
        "  serialprobe -j              Output JSON\n"
        "  serialprobe -w              Watch serial port changes\n"
        "  serialprobe -jt             JSON including port state\n"
        "\n"
        "Exit codes: 0 = ports found, 1 = no ports found, 2 = bad arguments\n");
}

/* 返回值: 0 继续运行, 1 已输出帮助/版本(退出码 0), -1 参数错误(退出码 2) */
static int parse_args(int argc, char **argv, Options *opt) {
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--json") == 0)       opt->json = 1;
        else if (strcmp(a, "--test") == 0)  opt->test = 1;
        else if (strcmp(a, "--watch") == 0) opt->watch = 1;
        else if (strcmp(a, "--list") == 0)  opt->list = 1;
        else if (strcmp(a, "--help") == 0)  { usage(0); return 1; }
        else if (strcmp(a, "--version") == 0) { out_fmt(0, "%s %s\n", APP_NAME, APP_VERSION); return 1; }
        else if (a[0] == '-' && a[1] && a[1] != '-') {
            for (const char *c = a + 1; *c; ++c) {
                if (*c == 'j')      opt->json = 1;
                else if (*c == 't') opt->test = 1;
                else if (*c == 'w') opt->watch = 1;
                else if (*c == 'l') opt->list = 1;
                else if (*c == 'h') { usage(0); return 1; }
                else if (*c == 'V') { out_fmt(0, "%s %s\n", APP_NAME, APP_VERSION); return 1; }
                else {
                    out_fmt(1, "Unknown option: -%c\n\n", *c);
                    usage(1);
                    return -1;
                }
            }
        } else {
            out_fmt(1, "Unknown argument: %s\n\n", a);
            usage(1);
            return -1;
        }
    }
    return 0;
}

int cli_main(int argc, char **argv) {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    Options opt = { 0, 0, 0, 0 };
    int pr = parse_args(argc, argv, &opt);
    if (pr == 1) return 0;
    if (pr < 0)  return 2;

    if (opt.watch) return run_watch(&opt);

    static PortInfo ports[MAX_PORTS];
    int n = enumerate_ports(ports, MAX_PORTS);
    if (opt.test)
        for (int i = 0; i < n; i++)
            ports[i].state = probe_port_state(ports[i].port);

    if (opt.json) print_json(ports, n, 0);
    else          print_table(ports, n, opt.test);
    return n > 0 ? 0 : 1;
}

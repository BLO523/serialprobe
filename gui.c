/*
 * gui.c — SerialProbe 图形界面：串口监视器
 *
 * 纯 Win32/GDI 实现（无第三方框架）：
 *   - 端口 / 波特率选择（波特率可手动输入）
 *   - 后台线程实时读取串口数据，RichEdit 日志视图（时间戳 / HEX / 清空 / 保存）
 *   - 轻量主题：浅色卡片 + 青色强调色 + 大窗口
 *
 * 入口 main() 也在这里：无参数 -> GUI；带参数 -> 接上父控制台后走 CLI。
 * 编译时加 /DPROBE_DEMO 可生成“界面自测版”（不打开真实串口，模拟持续发送数据）。
 */
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#define _RICHEDIT_VER 0x0500

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#pragma warning(push)
#pragma warning(disable: 4201) /* SDK richedit.h 匿名 struct/union 扩展 */
#include <richedit.h>
#pragma warning(pop)
#include <dwmapi.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

#include "serialprobe.h"

/* ───────────────────────── 主题配色 ───────────────────────── */

#define C_BG         RGB(243, 246, 249)   /* 窗口底色 #F3F6F9 */
#define C_CARD       RGB(255, 255, 255)   /* 卡片白 */
#define C_BORDER     RGB(219, 226, 234)   /* 卡片描边 #DBE2EA */
#define C_TEXT       RGB(31, 42, 55)      /* 主文字 #1F2A37 */
#define C_MUTED      RGB(100, 116, 139)   /* 次要文字 #64748B */
#define C_ACCENT     RGB(13, 148, 136)    /* 强调色 teal #0D9488 */
#define C_ACCENT_H   RGB(15, 118, 110)
#define C_ACCENT_P   RGB(17, 94, 89)
#define C_DANGER     RGB(225, 29, 72)     /* 关闭按钮 rose #E11D48 */
#define C_DANGER_H   RGB(190, 18, 60)
#define C_DANGER_P   RGB(159, 18, 57)
#define C_RED        RGB(220, 38, 38)
#define C_LOG_TEXT   RGB(30, 41, 59)
#define C_LOG_HEX    RGB(15, 118, 110)
#define C_LOG_TX     RGB(37, 99, 235)
#define C_LOG_TS     RGB(148, 163, 184)
#define C_LOG_PLACE  RGB(148, 163, 184)

/* ───────────────────────── 控件 ID / 自定义消息 ───────────────────────── */

#define IDC_COMBO_PORT   101
#define IDC_COMBO_BAUD   102
#define IDC_BTN_OPEN     103
#define IDC_BTN_CLEAR    104
#define IDC_BTN_SAVE     105
#define IDC_BTN_REFRESH  106
#define IDC_CHK_AUTO     107
#define IDC_CHK_TS       108
#define IDC_CHK_HEX      109
#define IDC_LOG          110
#define IDC_EDIT_TX      111
#define IDC_COMBO_FMT    112
#define IDC_CHK_CRLF     113
#define IDC_BTN_SEND     114

#define TX_MAX_BYTES     4096
#define TX_MAX_CHARS     1024

#define WM_APP_RX        (WM_APP + 1)
#define WM_APP_LOST      (WM_APP + 2)
#define WM_APP_SHOWDROP  (WM_APP + 3)
#define TIMER_STATUS     1

#define BTN_PRIMARY 0
#define BTN_DANGER  1
#define BTN_SECOND  2

#ifndef SF_UNICODE
#define SF_UNICODE 0x0010
#endif

#ifndef EM_SETCUEBANNER
#define EM_SETCUEBANNER 0x1501
#endif

#define IDI_APPICON 1   /* 与 serialprobe.rc 中的图标资源 ID 对应 */

typedef struct {
    wchar_t text[64];
    int kind;
    BOOL hover, pressed, tracking;
} BtnData;

typedef struct {
    HWND hwnd;
    HWND cbPort, cbBaud;
    HWND btnOpen, btnClear, btnSave, btnRefresh;
    HWND chkAuto, chkTs, chkHex;
    HWND hLog;
    HWND editTx, cbFormat, chkCrlf, btnSend;
    HFONT fontUI, fontBold, fontTitle, fontSub, fontSplash;
    HBRUSH brBg, brCard;
    HMODULE hRichLib;
    int dpi;
    RECT rcTool, rcLog, rcLogCard, rcBottom, rcSendCard, rcInput, rcLblPort, rcLblBaud;

    /* 串口状态 */
    BOOL connected;
    HANDLE hComm, hThread, hStop;
    wchar_t port[32];
    DWORD baud;
    CRITICAL_SECTION cs;
    BYTE *rx;
    size_t rx_len, rx_cap;
    BOOL rx_posted;
    LONGLONG rx_total, tx_total;

    /* 显示状态 */
    BOOL auto_scroll, show_ts, show_hex;
    BOOL at_line_start, placeholder_shown, dropdown_guard;
    int hex_col;
    BYTE utf8_pending[4];
    int utf8_pending_len;

    /* 发送状态 */
    BOOL send_hex, send_crlf, edit_focus;

    /* 状态栏 */
    wchar_t status[512];
    COLORREF status_color;
    BOOL status_override;
} App;

static App g;

/* ───────────────────────── 小工具 ───────────────────────── */

static int sc(int px) { return MulDiv(px, g.dpi, 96); }

/* 焦点放到日志区，并清掉波特率输入框可能残留的整段选中高亮 */
static void focus_log(void) {
    SetFocus(g.hLog);
    SendMessageW(g.cbBaud, CB_SETEDITSEL, 0, MAKELPARAM(6, 6));
}

static void u8_to_w(const char *s, wchar_t *out, int cch) {
    out[0] = L'\0';
    if (s && s[0] && cch > 0)
        MultiByteToWideChar(CP_UTF8, 0, s, -1, out, cch);
}

static void win_error_text(DWORD e, wchar_t *buf, int cch) {
    buf[0] = L'\0';
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   NULL, e, 0, buf, (DWORD)cch, NULL);
    size_t n = wcslen(buf);
    while (n > 0 && (buf[n - 1] == L'\r' || buf[n - 1] == L'\n' || buf[n - 1] == L' '))
        buf[--n] = L'\0';
    if (!buf[0])
        wsprintfW(buf, L"Error %lu", (unsigned long)e);
}

static void fmt_bytes(LONGLONG v, wchar_t *out, int cch) {
    /* 手动转十进制：user32 的 wsprintfW 不支持 64 位整数（%lld） */
    wchar_t raw[32], rev[24];
    int len = 0, k = 0;
    unsigned long long u = v < 0 ? (unsigned long long)(-v) : (unsigned long long)v;
    do { rev[k++] = (wchar_t)(L'0' + (u % 10)); u /= 10; } while (u > 0);
    if (v < 0) raw[len++] = L'-';
    while (k > 0) raw[len++] = rev[--k];
    raw[len] = L'\0';
    int j = 0;
    for (int i = 0; i < len && j < cch - 1; i++) {
        if (i > 0 && ((len - i) % 3) == 0 && j < cch - 2) out[j++] = L',';
        out[j++] = raw[i];
    }
    out[j] = L'\0';
}

static void now_hms(wchar_t *buf, int cch) {
    (void)cch;
    SYSTEMTIME st;
    GetLocalTime(&st);
    wsprintfW(buf, L"[%02u:%02u:%02u.%03u] ",
             st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
}

/* ───────────────────────── 日志视图（RichEdit） ───────────────────────── */

static LRESULT log_len(void) {
    GETTEXTLENGTHEX gtl;
    gtl.flags = GTL_NUMCHARS | GTL_PRECISE;
    gtl.codepage = 1200;
    return SendMessageW(g.hLog, EM_GETTEXTLENGTHEX, (WPARAM)&gtl, 0);
}

static void re_append_n(const wchar_t *w, int n, COLORREF color) {
    if (!g.hLog || n <= 0) return;
    wchar_t *tmp = (wchar_t *)malloc(((size_t)n + 1) * sizeof(wchar_t));
    if (!tmp) return;
    memcpy(tmp, w, (size_t)n * sizeof(wchar_t));
    tmp[n] = L'\0';

    LRESULT len = log_len();
    if (len > 1000000) {
        /* 只保留最近约 60 万字符，避免长时间运行内存无限增长 */
        SendMessageW(g.hLog, EM_SETSEL, 0, 400000);
        SendMessageW(g.hLog, EM_REPLACESEL, FALSE, (LPARAM)L"");
        len = log_len();
    }
    SendMessageW(g.hLog, EM_SETSEL, (WPARAM)len, (LPARAM)len);
    CHARFORMAT2W cf;
    memset(&cf, 0, sizeof(cf));
    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_COLOR;
    cf.dwEffects = 0;
    cf.crTextColor = color;
    SendMessageW(g.hLog, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
    SendMessageW(g.hLog, EM_REPLACESEL, FALSE, (LPARAM)tmp);
    if (g.auto_scroll) SendMessageW(g.hLog, EM_SCROLLCARET, 0, 0);
    free(tmp);
}

static void rich_clear(void) {
    SendMessageW(g.hLog, EM_SETSEL, 0, -1);
    SendMessageW(g.hLog, EM_REPLACESEL, FALSE, (LPARAM)L"");
    g.at_line_start = TRUE;
    g.hex_col = 0;
    g.utf8_pending_len = 0;
    g.rx_total = 0;
}

static void show_placeholder(void) {
    rich_clear();
    static const wchar_t *p =
        L"\r\n"
        L"  No port open\r\n\r\n"
        L"  Select a port and baud rate, then click \"Open Port\" to see live data here.\r\n"
        L"  Enable Timestamps or HEX display, and clear or save the log at any time.\r\n"
        L"  Type in the send box below and press Enter to send data (Text or HEX).\r\n";
    re_append_n(p, (int)wcslen(p), C_LOG_PLACE);
    g.placeholder_shown = TRUE;
    SendMessageW(g.hLog, EM_SETSEL, 0, 0);
    SendMessageW(g.hLog, EM_SCROLLCARET, 0, 0);
}

static void append_timestamp(void) {
    wchar_t ts[40];
    now_hms(ts, 40);
    re_append_n(ts, (int)wcslen(ts), C_LOG_TS);
}

/* ───────────────────────── 字节流解码（UTF-8 优先，失败回退系统 ANSI） ───────────────────────── */

/* 返回 1 表示到 complete 为止是合法 UTF-8（complete 之后最多 3 字节为不完整尾序列）；
 * 返回 -1 表示遇到非法序列。 */
static int utf8_walk(const BYTE *b, int m, int *complete) {
    int i = 0;
    while (i < m) {
        BYTE c = b[i];
        int len;
        if (c < 0x80) { i++; continue; }
        else if (c >= 0xC2 && c <= 0xDF) len = 2;
        else if (c >= 0xE0 && c <= 0xEF) len = 3;
        else if (c >= 0xF0 && c <= 0xF4) len = 4;
        else return -1;
        if (i + len > m) { *complete = i; return 1; }
        for (int k = 1; k < len; k++)
            if ((b[i + k] & 0xC0) != 0x80) return -1;
        if (len == 3) {
            if (c == 0xE0 && b[i + 1] < 0xA0) return -1;
            if (c == 0xED && b[i + 1] >= 0xA0) return -1;
        }
        if (len == 4) {
            if (c == 0xF0 && b[i + 1] < 0x90) return -1;
            if (c == 0xF4 && b[i + 1] >= 0x90) return -1;
        }
        i += len;
    }
    *complete = m;
    return 1;
}

static wchar_t *decode_bytes(const BYTE *data, int n, int *out_len) {
    *out_len = 0;
    int m = g.utf8_pending_len + n;
    BYTE *buf = (BYTE *)malloc((size_t)(m > 0 ? m : 1));
    if (!buf) return NULL;
    if (g.utf8_pending_len > 0)
        memcpy(buf, g.utf8_pending, (size_t)g.utf8_pending_len);
    memcpy(buf + g.utf8_pending_len, data, (size_t)n);
    g.utf8_pending_len = 0;

    int complete = 0;
    int ok = utf8_walk(buf, m, &complete);
    UINT cp = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    int use = m;
    if (ok < 0) {
        cp = CP_ACP;
        flags = 0;
        use = m;
    } else {
        use = complete;
        if (complete < m) {
            g.utf8_pending_len = m - complete; /* 1..3 字节，等下一批数据再解码 */
            memcpy(g.utf8_pending, buf + complete, (size_t)g.utf8_pending_len);
        }
    }

    wchar_t *w = NULL;
    if (use > 0) {
        int need = MultiByteToWideChar(cp, flags, (const char *)buf, use, NULL, 0);
        if (need <= 0 && cp == CP_UTF8) {
            cp = CP_ACP;
            flags = 0;
            need = MultiByteToWideChar(CP_ACP, 0, (const char *)buf, use, NULL, 0);
        }
        if (need > 0) {
            w = (wchar_t *)malloc(((size_t)need + 1) * sizeof(wchar_t));
            if (w) {
                int got = MultiByteToWideChar(cp, flags, (const char *)buf, use, w, need);
                if (got < 0) got = 0;
                w[got] = L'\0';
                *out_len = got;
            }
        }
    }
    free(buf);
    return w;
}

/* ───────────────────────── 接收数据 → 日志渲染 ───────────────────────── */

static void process_rx(const BYTE *data, int n) {
    if (n <= 0) return;
    g.rx_total += n;

    if (g.show_hex) {
        static const wchar_t HEXD[] = L"0123456789ABCDEF";
        int i = 0;
        while (i < n) {
            if (g.hex_col == 0 && g.show_ts) append_timestamp();
            wchar_t line[80];
            int p = 0;
            while (i < n && g.hex_col < 16) {
                BYTE b = data[i++];
                line[p++] = HEXD[b >> 4];
                line[p++] = HEXD[b & 15];
                line[p++] = L' ';
                g.hex_col++;
                if (g.hex_col == 16) {
                    line[p++] = L'\r';
                    line[p++] = L'\n';
                    g.hex_col = 0;
                    break; /* 16 字节一行结束：回到外层开新行（时间戳只在行首加一次） */
                }
            }
            re_append_n(line, p, C_LOG_HEX);
        }
    } else {
        int wlen = 0;
        wchar_t *w = decode_bytes(data, n, &wlen);
        if (w && wlen > 0) {
            int start = 0;
            for (int i = 0; i < wlen; i++) {
                wchar_t ch = w[i];
                if (g.at_line_start && g.show_ts && ch != L'\r' && ch != L'\n') {
                    if (i > start) re_append_n(w + start, i - start, C_LOG_TEXT);
                    append_timestamp();
                    start = i;
                    g.at_line_start = FALSE;
                }
                if (ch == L'\n') g.at_line_start = TRUE;
                else if (ch != L'\r') g.at_line_start = FALSE;
            }
            if (wlen > start) re_append_n(w + start, wlen - start, C_LOG_TEXT);
        }
        free(w);
    }
    InvalidateRect(g.hwnd, &g.rcBottom, FALSE);
}

/* ───────────────────────── 后台读取线程 ───────────────────────── */

static void push_rx(const BYTE *data, DWORD n) {
    if (n == 0) return;
    BOOL post = FALSE;
    EnterCriticalSection(&g.cs);
    if (g.rx_len + n > g.rx_cap) {
        size_t ncap = g.rx_cap ? g.rx_cap : 8192;
        while (ncap < g.rx_len + n) ncap *= 2;
        if (ncap > 8u * 1024u * 1024u) ncap = 8u * 1024u * 1024u;
        if (g.rx_len + n > ncap) { /* 极端积压：丢弃最旧数据 */
            size_t drop = g.rx_len + n - ncap;
            memmove(g.rx, g.rx + drop, g.rx_len - drop);
            g.rx_len -= drop;
        }
        if (ncap > g.rx_cap) {
            BYTE *nb = (BYTE *)realloc(g.rx, ncap);
            if (!nb) { LeaveCriticalSection(&g.cs); return; }
            g.rx = nb;
            g.rx_cap = ncap;
        }
    }
    memcpy(g.rx + g.rx_len, data, (size_t)n);
    g.rx_len += n;
    if (!g.rx_posted) { g.rx_posted = TRUE; post = TRUE; }
    LeaveCriticalSection(&g.cs);
    if (post) PostMessageW(g.hwnd, WM_APP_RX, 0, 0);
}

static void drain_rx(void) {
    BYTE *buf = NULL;
    size_t len = 0;
    EnterCriticalSection(&g.cs);
    if (g.rx_len > 0) {
        buf = (BYTE *)malloc(g.rx_len);
        if (buf) { memcpy(buf, g.rx, g.rx_len); len = g.rx_len; }
        g.rx_len = 0;
    }
    g.rx_posted = FALSE;
    LeaveCriticalSection(&g.cs);
    if (buf) {
        process_rx(buf, (int)len);
        free(buf);
    }
}

#ifdef PROBE_DEMO
/* 界面自测专用：模拟设备持续输出（ASCII / UTF-8 中文 / GBK 中文） */
static DWORD WINAPI demo_thread(void) {
    static const BYTE gbk_sample[] = { 0xD6, 0xD0, 0xCE, 0xC4, 0xCA, 0xB1, 0xBC, 0xE4 }; /* "中文时间" GBK */
    int tick = 0;
    while (WaitForSingleObject(g.hStop, 220) == WAIT_TIMEOUT) {
        if (tick % 5 == 0) {
            const char *u8 = "\xE6\xB8\xA9\xE5\xBA\xA6: 24.6\xC2\xB0" "C  \xE6\xB9\xBF\xE5\xBA\xA6: 55%  \xE7\x8A\xB6\xE6\x80\x81: OK\r\n";
            push_rx((const BYTE *)u8, (DWORD)strlen(u8));
        } else if (tick % 5 == 1) {
            push_rx(gbk_sample, (DWORD)sizeof(gbk_sample));
            push_rx((const BYTE *)"\r\n", 2);
        } else {
            char line[128];
            int n = wsprintfA(line, "[%04d] UART RX OK  baud=%lu  payload=%d bytes\r\n",
                              tick, (unsigned long)g.baud, (tick * 7) % 64);
            if (n > 0) push_rx((const BYTE *)line, (DWORD)n);
        }
        tick++;
    }
    return 0;
}
#endif

static DWORD WINAPI rx_thread(LPVOID lp) {
    (void)lp;
#ifdef PROBE_DEMO
    return demo_thread();
#else
    BYTE buf[4096];
    int err_count = 0;
    for (;;) {
        if (WaitForSingleObject(g.hStop, 0) == WAIT_OBJECT_0) break;
        DWORD n = 0;
        if (ReadFile(g.hComm, buf, sizeof(buf), &n, NULL)) {
            err_count = 0;
            if (n > 0) push_rx(buf, n);
        } else {
            DWORD e = GetLastError();
            if (e == ERROR_OPERATION_ABORTED) break;
            if (++err_count >= 5) {
                PostMessageW(g.hwnd, WM_APP_LOST, (WPARAM)e, 0);
                break;
            }
            Sleep(50);
        }
    }
    return 0;
#endif
}

/* ───────────────────────── 串口打开 / 关闭 / 状态 ───────────────────────── */

static void set_status(COLORREF color, const wchar_t *text) {
    g.status_color = color;
    wcsncpy(g.status, text, 511);
    g.status[511] = L'\0';
    InvalidateRect(g.hwnd, &g.rcBottom, FALSE);
}

static void temporary_status(const wchar_t *msg) {
    set_status(C_MUTED, msg);
    g.status_override = TRUE;
    SetTimer(g.hwnd, TIMER_STATUS, 4000, NULL);
}

static BOOL get_selected_port(wchar_t *out, int cch) {
    wchar_t item[512];
    int len = GetWindowTextW(g.cbPort, item, 512);
    if (len <= 0) return FALSE;
    int i = 0;
    while (i < len && item[i] != L' ' && item[i] != 0x00B7 && i < cch - 1) {
        out[i] = item[i];
        i++;
    }
    out[i] = L'\0';
    return i >= 4 && _wcsnicmp(out, L"COM", 3) == 0;
}

static void show_conn_status(void) {
    wchar_t msg[256];
    if (g.connected) {
        wsprintfW(msg, L"Connected %ls · %lu · 8N1", g.port, (unsigned long)g.baud);
        set_status(C_MUTED, msg);
    } else {
        int cnt = (int)SendMessageW(g.cbPort, CB_GETCOUNT, 0, 0);
        if (cnt <= 0) set_status(C_MUTED, L"No serial ports found. Connect a device and click Refresh.");
        else set_status(C_MUTED, L"Ready: select a port and baud rate, then click Open Port");
    }
}

static void update_controls(void) {
    BtnData *bd = (BtnData *)GetWindowLongPtrW(g.btnOpen, GWLP_USERDATA);
    if (bd) {
        wcscpy(bd->text, g.connected ? L"Close Port" : L"Open Port");
        bd->kind = g.connected ? BTN_DANGER : BTN_PRIMARY;
        bd->hover = FALSE;
        bd->pressed = FALSE;
        InvalidateRect(g.btnOpen, NULL, FALSE);
    }
    EnableWindow(g.cbPort, !g.connected);
    EnableWindow(g.cbBaud, !g.connected);
    EnableWindow(g.btnRefresh, !g.connected);
    EnableWindow(g.btnSend, g.connected);
    InvalidateRect(g.hwnd, NULL, FALSE);
}

static void refresh_ports(BOOL keep) {
    if (g.connected) return;
    wchar_t oldp[32] = L"";
    if (keep) get_selected_port(oldp, 32);

    SendMessageW(g.cbPort, CB_RESETCONTENT, 0, 0);
    static PortInfo ports[MAX_PORTS];
    int n = enumerate_ports(ports, MAX_PORTS);
    int sel = -1;
    for (int i = 0; i < n; i++) {
        wchar_t wdesc[384], vp[32] = L"", item[600];
        u8_to_w(ports[i].desc, wdesc, 384);
        if (ports[i].vid[0] && ports[i].pid[0])
            wsprintfW(vp, L"%hs:%hs", ports[i].vid, ports[i].pid);
        if (vp[0]) wsprintfW(item, L"%hs  ·  %ls  ·  %ls", ports[i].port, wdesc, vp);
        else       wsprintfW(item, L"%hs  ·  %ls", ports[i].port, wdesc);
        SendMessageW(g.cbPort, CB_ADDSTRING, 0, (LPARAM)item);
        if (oldp[0]) {
            wchar_t token[32];
            int k = 0;
            while (ports[i].port[k] && k < 31) { token[k] = (wchar_t)(unsigned char)ports[i].port[k]; k++; }
            token[k] = L'\0';
            if (_wcsicmp(token, oldp) == 0) sel = i;
        }
    }
    if (n > 0) {
        if (sel < 0) sel = 0;
        SendMessageW(g.cbPort, CB_SETCURSEL, (WPARAM)sel, 0);
    }
    EnableWindow(g.btnOpen, n > 0);
    InvalidateRect(g.btnOpen, NULL, FALSE);
}

static HANDLE open_serial_device(const wchar_t *path, DWORD baud, wchar_t *err, int errcch) {
#ifdef PROBE_DEMO
    (void)path; (void)baud; (void)errcch;
    if (err && errcch > 0) err[0] = L'\0';
    return NULL; /* 演示模式：不打开真实设备 */
#else
    (void)errcch; /* wsprintfW 不做长度截断，缓冲区由调用方保证足够大 */
    HANDLE h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        wchar_t eb[160];
        win_error_text(e, eb, 160);
        if (e == ERROR_ACCESS_DENIED)
            wsprintfW(err, L"Cannot open %ls: %ls (port may be in use by another program)", path + 4, eb);
        else
            wsprintfW(err, L"Cannot open %ls: %ls", path + 4, eb);
        return INVALID_HANDLE_VALUE;
    }
    DCB dcb;
    memset(&dcb, 0, sizeof(dcb));
    dcb.DCBlength = sizeof(dcb);
    if (!GetCommState(h, &dcb)) {
        DWORD e = GetLastError();
        CloseHandle(h);
        wsprintfW(err, L"Failed to read serial parameters (error %lu)", (unsigned long)e);
        return INVALID_HANDLE_VALUE;
    }
    dcb.BaudRate = baud;
    dcb.ByteSize = 8;
    dcb.Parity = NOPARITY;
    dcb.StopBits = ONESTOPBIT;
    dcb.fBinary = TRUE;
    dcb.fParity = FALSE;
    dcb.fOutxCtsFlow = FALSE;
    dcb.fOutxDsrFlow = FALSE;
    dcb.fDtrControl = DTR_CONTROL_ENABLE;
    dcb.fDsrSensitivity = FALSE;
    dcb.fOutX = FALSE;
    dcb.fInX = FALSE;
    dcb.fNull = FALSE;
    dcb.fRtsControl = RTS_CONTROL_ENABLE;
    dcb.fAbortOnError = FALSE;
    dcb.XonLim = 2048;
    dcb.XoffLim = 512;
    dcb.XonChar = 0x11;
    dcb.XoffChar = 0x13;
    if (!SetCommState(h, &dcb)) {
        DWORD e = GetLastError();
        CloseHandle(h);
        wsprintfW(err, L"Failed to configure port (baud %lu, error %lu)",
                 (unsigned long)baud, (unsigned long)e);
        return INVALID_HANDLE_VALUE;
    }
    COMMTIMEOUTS to;
    memset(&to, 0, sizeof(to));
    to.ReadIntervalTimeout = MAXDWORD;   /* 有数据立即返回，无数据最多等 100ms */
    to.ReadTotalTimeoutMultiplier = 0;
    to.ReadTotalTimeoutConstant = 100;
    to.WriteTotalTimeoutMultiplier = 0;
    to.WriteTotalTimeoutConstant = 1000;
    SetCommTimeouts(h, &to);
    SetupComm(h, 8192, 8192);
    PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR);
    return h;
#endif
}

static void do_connect(void) {
    wchar_t port[32];
    if (!get_selected_port(port, 32)) {
        set_status(C_RED, L"Select a serial port first (click Refresh to rescan)");
        return;
    }
    wchar_t btxt[32];
    GetWindowTextW(g.cbBaud, btxt, 32);
    wchar_t *endp = NULL;
    long baud = wcstol(btxt, &endp, 10);
    if (baud < 50 || baud > 12000000 || (endp && *endp != L'\0')) {
        wchar_t msg[200];
        wsprintfW(msg, L"Invalid baud rate: \"%ls\" (enter an integer between 50 and 12000000)", btxt);
        set_status(C_RED, msg);
        return;
    }

    wchar_t path[48] = L"\\\\.\\";
    wcscat(path, port);
    wchar_t err[400] = L"";
    HANDLE h = open_serial_device(path, (DWORD)baud, err, 400);
#ifndef PROBE_DEMO
    if (h == INVALID_HANDLE_VALUE) {
        set_status(C_RED, err);
        return;
    }
#else
    (void)h;
#endif

    if (g.placeholder_shown) {
        rich_clear();
        g.placeholder_shown = FALSE;
    }

    wcscpy(g.port, port);
    g.baud = (DWORD)baud;
    g.hComm = h;
    g.hStop = CreateEventW(NULL, TRUE, FALSE, NULL);
    EnterCriticalSection(&g.cs);
    g.rx_len = 0;
    g.rx_posted = FALSE;
    LeaveCriticalSection(&g.cs);
    g.connected = TRUE;
    g.hThread = CreateThread(NULL, 0, rx_thread, NULL, 0, NULL);
    if (!g.hThread || !g.hStop) {
        if (g.hThread) { CloseHandle(g.hThread); g.hThread = NULL; }
        if (g.hStop) { CloseHandle(g.hStop); g.hStop = NULL; }
        if (g.hComm) { CloseHandle(g.hComm); g.hComm = NULL; }
        g.connected = FALSE;
        update_controls();
        set_status(C_RED, L"Failed to start receiver thread");
        return;
    }
    update_controls();
    focus_log(); /* 端口/波特率被禁用后把焦点移走，避免留下蓝色选中高亮 */
    show_conn_status();
}

static void finish_connection(BOOL lost, DWORD err) {
    if (!g.connected) return;
    if (g.hStop) SetEvent(g.hStop);
    if (g.hThread) {
        WaitForSingleObject(g.hThread, 1500);
        CloseHandle(g.hThread);
        g.hThread = NULL;
    }
    if (g.hStop) { CloseHandle(g.hStop); g.hStop = NULL; }
    if (g.hComm && g.hComm != INVALID_HANDLE_VALUE) {
        CloseHandle(g.hComm);
        g.hComm = NULL;
    }
    drain_rx(); /* 把断开前最后收到的数据刷到界面 */

    g.connected = FALSE;
    update_controls();
    focus_log();
    refresh_ports(FALSE);

    if (lost) {
        wchar_t eb[160], msg[320];
        win_error_text(err, eb, 160);
        wsprintfW(msg, L"Device disconnected: %ls", eb);
        set_status(C_RED, msg);
        append_timestamp();
        re_append_n(L"[Device disconnected]\r\n", 23, C_LOG_TS);
    } else {
        show_conn_status();
    }
}

static void do_disconnect(void) {
    if (g.connected) finish_connection(FALSE, 0);
}

/* ───────────────────────── 发送数据（Text / HEX） ───────────────────────── */

static int hex_nibble(wchar_t c) {
    if (c >= L'0' && c <= L'9') return c - L'0';
    if (c >= L'a' && c <= L'f') return c - L'a' + 10;
    if (c >= L'A' && c <= L'F') return c - L'A' + 10;
    return -1;
}

/* 解析 HEX 输入：字节之间可用空格/逗号/分号分隔，允许 0x 前缀，如 "AA 01 FF"、
 * "AABB"、"0xAA,0xBB"。返回字节数；-1 表示非法输入（*errpos 为字符位置，-1 表示
 * 十六进制位数为奇数）；-2 表示超出 maxout。 */
static int parse_hex_input(const wchar_t *s, BYTE *out, int maxout, int *errpos) {
    int nib = -1, count = 0;
    for (int i = 0; s[i]; i++) {
        wchar_t c = s[i];
        if (c == L' ' || c == L'\t' || c == L',' || c == L';') {
            if (nib >= 0) { *errpos = i; return -1; }
            continue;
        }
        if (c == L'0' && (s[i + 1] == L'x' || s[i + 1] == L'X')) {
            if (nib >= 0) { *errpos = i; return -1; }
            i++;
            continue;
        }
        int v = hex_nibble(c);
        if (v < 0) { *errpos = i; return -1; }
        if (nib < 0) {
            nib = v;
        } else {
            if (count >= maxout) { *errpos = i; return -2; }
            out[count++] = (BYTE)((nib << 4) | v);
            nib = -1;
        }
    }
    if (nib >= 0) { *errpos = -1; return -1; }
    return count;
}

/* 把刚发送的数据回显到日志（蓝色 [TX] 行）。插入前会结束接收流当前未完成的行，
 * 并把 HEX 分组列计数归零，保证 RX 与 TX 行不混在一起。 */
static void append_tx_echo(const BYTE *bytes, int n, const wchar_t *wtext, int wlen) {
    if (!g.at_line_start) re_append_n(L"\r\n", 2, C_LOG_TEXT);
    g.at_line_start = TRUE;
    g.hex_col = 0;
    if (g.show_ts) append_timestamp();
    re_append_n(L"[TX] ", 5, C_LOG_TX);
    if (g.send_hex) {
        static const wchar_t HEXD[] = L"0123456789ABCDEF";
        wchar_t *hw = (wchar_t *)malloc(((size_t)n * 3 + 1) * sizeof(wchar_t));
        if (hw) {
            int p = 0;
            for (int i = 0; i < n; i++) {
                hw[p++] = HEXD[bytes[i] >> 4];
                hw[p++] = HEXD[bytes[i] & 15];
                if (i + 1 < n) hw[p++] = L' ';
            }
            re_append_n(hw, p, C_LOG_TX);
            free(hw);
        }
    } else {
        re_append_n(wtext, wlen, C_LOG_TX);
    }
    re_append_n(L"\r\n", 2, C_LOG_TEXT);
    g.at_line_start = TRUE;
    g.hex_col = 0;
}

static void do_send(void) {
    if (!g.connected) return;
    wchar_t wbuf[TX_MAX_CHARS + 1];
    int wlen = GetWindowTextW(g.editTx, wbuf, TX_MAX_CHARS + 1);
    if (wlen <= 0) {
        temporary_status(L"Nothing to send: type a message first");
        MessageBeep(MB_OK);
        return;
    }
    if (wlen > TX_MAX_CHARS) wlen = TX_MAX_CHARS;

    BYTE out[TX_MAX_BYTES + 2];
    int outlen = 0;
    if (g.send_hex) {
        int errpos = 0;
        int r = parse_hex_input(wbuf, out, TX_MAX_BYTES, &errpos);
        if (r == -2) {
            wchar_t msg[128];
            wsprintfW(msg, L"HEX input too long (max %d bytes)", TX_MAX_BYTES);
            set_status(C_RED, msg);
            MessageBeep(MB_OK);
            return;
        }
        if (r < 0) {
            wchar_t msg[160];
            if (errpos >= 0)
                wsprintfW(msg, L"Invalid HEX input near character %d (use bytes like AA 01 FF)", errpos + 1);
            else
                wcscpy(msg, L"Invalid HEX input: odd number of hex digits (use bytes like AA 01 FF)");
            set_status(C_RED, msg);
            MessageBeep(MB_OK);
            return;
        }
        if (r == 0) {
            temporary_status(L"Nothing to send: type some HEX bytes first");
            MessageBeep(MB_OK);
            return;
        }
        outlen = r;
    } else {
        int need = WideCharToMultiByte(CP_UTF8, 0, wbuf, wlen, (char *)out, TX_MAX_BYTES, NULL, NULL);
        if (need <= 0) {
            set_status(C_RED, L"Cannot encode text as UTF-8");
            return;
        }
        outlen = need;
        if (g.send_crlf) {
            if (outlen + 2 > TX_MAX_BYTES) {
                wchar_t msg[128];
                wsprintfW(msg, L"Message too long (max %d bytes)", TX_MAX_BYTES);
                set_status(C_RED, msg);
                return;
            }
            out[outlen++] = '\r';
            out[outlen++] = '\n';
        }
    }

    DWORD written = 0;
#ifdef PROBE_DEMO
    (void)out;
    written = (DWORD)outlen; /* 演示模式：不写真实串口，直接回显统计 */
#else
    if (!WriteFile(g.hComm, out, (DWORD)outlen, &written, NULL)) {
        DWORD e = GetLastError();
        wchar_t eb[160], msg[320];
        win_error_text(e, eb, 160);
        wsprintfW(msg, L"Send failed: %ls", eb);
        set_status(C_RED, msg);
        return;
    }
#endif
    if (written != (DWORD)outlen) {
        wchar_t msg[160];
        wsprintfW(msg, L"Send incomplete: %lu of %d bytes written",
                 (unsigned long)written, outlen);
        set_status(C_RED, msg);
    }
    g.tx_total += written;
    append_tx_echo(out, (int)written, wbuf, wlen);
    /* 发送成功：清掉之前残留的错误/临时状态提示 */
    if (g.status_override) {
        KillTimer(g.hwnd, TIMER_STATUS);
        g.status_override = FALSE;
    }
    show_conn_status();
    /* 全选输入框文本：继续输入即替换，直接按 Enter 可重发同一条消息 */
    SendMessageW(g.editTx, EM_SETSEL, 0, -1);
    InvalidateRect(g.hwnd, &g.rcBottom, FALSE);
}

/* ───────────────────────── 保存日志 ───────────────────────── */

typedef struct {
    HANDLE hFile;
    BOOL err;
} SaveCtx;

static DWORD CALLBACK save_stream_cb(DWORD_PTR cookie, LPBYTE pbBuff, LONG cb, LONG *pcb) {
    SaveCtx *c = (SaveCtx *)cookie;
    *pcb = cb;
    int nw = (int)(cb / 2);
    if (nw <= 0) return 0;
    int need = WideCharToMultiByte(CP_UTF8, 0, (const wchar_t *)pbBuff, nw, NULL, 0, NULL, NULL);
    if (need <= 0) { c->err = TRUE; return 1; }
    char *tmp = (char *)malloc((size_t)need);
    if (!tmp) { c->err = TRUE; return 1; }
    WideCharToMultiByte(CP_UTF8, 0, (const wchar_t *)pbBuff, nw, tmp, need, NULL, NULL);
    DWORD wr = 0;
    if (!WriteFile(c->hFile, tmp, (DWORD)need, &wr, NULL) || wr != (DWORD)need) c->err = TRUE;
    free(tmp);
    return c->err ? 1 : 0;
}

static void do_save(void) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t path[MAX_PATH];
    wsprintfW(path, L"serial_%04u%02u%02u_%02u%02u%02u.txt",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    OPENFILENAMEW ofn;
    memset(&ofn, 0, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g.hwnd;
    ofn.lpstrFilter = L"Text Files (*.txt)\0*.txt\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = path;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = L"txt";
    ofn.lpstrTitle = L"Save Serial Log";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_EXPLORER;
    if (!GetSaveFileNameW(&ofn)) return;

    HANDLE hf = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) {
        set_status(C_RED, L"Save failed: cannot create file");
        return;
    }
    BYTE bom[3] = { 0xEF, 0xBB, 0xBF };
    DWORD wr = 0;
    WriteFile(hf, bom, 3, &wr, NULL);
    SaveCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.hFile = hf;
    EDITSTREAM es;
    memset(&es, 0, sizeof(es));
    es.dwCookie = (DWORD_PTR)&ctx;
    es.pfnCallback = save_stream_cb;
    SendMessageW(g.hLog, EM_STREAMOUT, SF_TEXT | SF_UNICODE, (LPARAM)&es);
    CloseHandle(hf);
    if (es.dwError || ctx.err) {
        set_status(C_RED, L"Save failed: write error");
    } else {
        wchar_t msg[512];
        wsprintfW(msg, L"Log saved: %ls", path);
        temporary_status(msg);
    }
}

/* ───────────────────────── 自绘按钮 ───────────────────────── */

static void btn_fire(HWND hwnd) {
    HWND parent = GetParent(hwnd);
    int id = GetDlgCtrlID(hwnd);
    SendMessageW(parent, WM_COMMAND, MAKEWPARAM(id, BN_CLICKED), (LPARAM)hwnd);
}

static void paint_button(HWND hwnd, BtnData *d) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);
    int w = rc.right, h = rc.bottom;
    if (w <= 0 || h <= 0) { EndPaint(hwnd, &ps); return; }

    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
    HGDIOBJ oldb = SelectObject(mem, bmp);
    FillRect(mem, &rc, g.brCard);

    BOOL en = IsWindowEnabled(hwnd);
    if (d) {
        COLORREF fill, txt, border = C_BORDER;
        int borderpx = 0;
        if (d->kind == BTN_PRIMARY) {
            fill = !en ? RGB(203, 213, 225) : d->pressed ? C_ACCENT_P : d->hover ? C_ACCENT_H : C_ACCENT;
            txt  = en ? RGB(255, 255, 255) : RGB(248, 250, 252);
        } else if (d->kind == BTN_DANGER) {
            fill = !en ? RGB(203, 213, 225) : d->pressed ? C_DANGER_P : d->hover ? C_DANGER_H : C_DANGER;
            txt  = en ? RGB(255, 255, 255) : RGB(248, 250, 252);
        } else {
            fill = !en ? C_CARD : d->pressed ? RGB(226, 232, 240) : d->hover ? RGB(241, 245, 249) : C_CARD;
            txt  = en ? RGB(51, 65, 85) : RGB(148, 163, 184);
            borderpx = 1;
        }
        int rad = sc(8);
        HBRUSH fb = CreateSolidBrush(fill);
        HPEN pen = CreatePen(PS_SOLID, borderpx ? borderpx : 1, borderpx ? border : fill);
        HGDIOBJ ob = SelectObject(mem, fb);
        HGDIOBJ op = SelectObject(mem, pen);
        RoundRect(mem, 0, 0, w, h, rad * 2, rad * 2);
        SelectObject(mem, ob);
        SelectObject(mem, op);
        DeleteObject(fb);
        DeleteObject(pen);

        HFONT f = (d->kind == BTN_SECOND) ? g.fontUI : g.fontBold;
        HGDIOBJ of = SelectObject(mem, f);
        SetBkMode(mem, TRANSPARENT);
        SetTextColor(mem, txt);
        DrawTextW(mem, d->text, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(mem, of);
        if (GetFocus() == hwnd && !d->pressed) {
            RECT fr = { sc(3), sc(3), w - sc(3), h - sc(3) };
            DrawFocusRect(mem, &fr);
        }
    }

    BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldb);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(hwnd, &ps);
}

static LRESULT CALLBACK btn_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    BtnData *d = (BtnData *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
    case WM_NCCREATE: {
        BtnData *nd = (BtnData *)calloc(1, sizeof(BtnData));
        if (nd) {
            const CREATESTRUCTW *cs = (const CREATESTRUCTW *)lp;
            if (cs && cs->lpszName) {
                wcsncpy(nd->text, cs->lpszName, 63);
                nd->text[63] = L'\0';
            }
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)nd);
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    case WM_NCDESTROY:
        if (d) {
            free(d);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_GETDLGCODE:
        return DLGC_BUTTON | DLGC_WANTCHARS;
    case WM_ERASEBKGND:
        return 1;
    case WM_SETTEXT:
        if (d && lp) {
            wcsncpy(d->text, (const wchar_t *)lp, 63);
            d->text[63] = L'\0';
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return TRUE;
    case WM_GETTEXT:
        if (!lp) return 0;
        if (d && wp > 0) {
            size_t n = wcslen(d->text);
            if (n >= wp) n = wp - 1;
            memcpy((wchar_t *)lp, d->text, n * sizeof(wchar_t));
            ((wchar_t *)lp)[n] = L'\0';
            return (LRESULT)n;
        }
        return 0;
    case WM_GETTEXTLENGTH:
        return d ? (LRESULT)wcslen(d->text) : 0;
    case WM_ENABLE:
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_MOUSEMOVE:
        if (d && !d->tracking) {
            TRACKMOUSEEVENT tme;
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd;
            tme.dwHoverTime = 0;
            TrackMouseEvent(&tme);
            d->tracking = TRUE;
        }
        if (d && !d->hover) {
            d->hover = TRUE;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    case WM_MOUSELEAVE:
        if (d) {
            d->hover = FALSE;
            d->tracking = FALSE;
            if (d->pressed) {
                d->pressed = FALSE;
                ReleaseCapture();
            }
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN:
        if (d && IsWindowEnabled(hwnd)) {
            d->pressed = TRUE;
            SetCapture(hwnd);
            SetFocus(hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    case WM_LBUTTONUP:
        if (d && d->pressed) {
            POINT pt;
            pt.x = GET_X_LPARAM(lp);
            pt.y = GET_Y_LPARAM(lp);
            RECT rc;
            GetClientRect(hwnd, &rc);
            d->pressed = FALSE;
            ReleaseCapture();
            InvalidateRect(hwnd, NULL, FALSE);
            if (PtInRect(&rc, pt)) btn_fire(hwnd);
        }
        return 0;
    case WM_CAPTURECHANGED:
        if (d) {
            d->pressed = FALSE;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    case WM_KEYDOWN:
        if (d && IsWindowEnabled(hwnd) && (wp == VK_SPACE || wp == VK_RETURN)) {
            if (!d->pressed) {
                d->pressed = TRUE;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        break;
    case WM_KEYUP:
        if (d && d->pressed && (wp == VK_SPACE || wp == VK_RETURN)) {
            d->pressed = FALSE;
            InvalidateRect(hwnd, NULL, FALSE);
            btn_fire(hwnd);
            return 0;
        }
        break;
    case BM_CLICK:
        if (IsWindowEnabled(hwnd)) btn_fire(hwnd);
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            SetCursor(LoadCursorW(NULL, IsWindowEnabled(hwnd) ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_PAINT:
        paint_button(hwnd, d);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static HWND make_button(HWND parent, int id, const wchar_t *text, int kind, HINSTANCE hi) {
    HWND h = CreateWindowExW(0, L"ProbeButton", text,
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                             0, 0, 10, 10, parent, (HMENU)(INT_PTR)id, hi, NULL);
    BtnData *d = (BtnData *)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (d) d->kind = kind;
    return h;
}

/* ───────────────────────── 布局与绘制 ───────────────────────── */

static void do_layout(void) {
    RECT rc;
    GetClientRect(g.hwnd, &rc);
    int W = rc.right, H = rc.bottom;
    if (W <= 0 || H <= 0) return;
    int P = sc(20);

    /* 工具栏卡片 */
    g.rcTool.left = P;
    g.rcTool.top = sc(66);
    g.rcTool.right = W - P;
    g.rcTool.bottom = sc(66) + sc(110);

    int x = g.rcTool.left + sc(18);
    int y1 = g.rcTool.top + sc(16);
    int ch = sc(34);
    int comboH = ch + sc(280);

    g.rcLblPort.left = x;
    g.rcLblPort.top = y1;
    g.rcLblPort.right = x + sc(34);
    g.rcLblPort.bottom = y1 + ch;
    x += sc(34) + sc(6);
    if (g.cbPort) MoveWindow(g.cbPort, x, y1, sc(360), comboH, TRUE);
    x += sc(360) + sc(14);

    g.rcLblBaud.left = x;
    g.rcLblBaud.top = y1;
    g.rcLblBaud.right = x + sc(50);
    g.rcLblBaud.bottom = y1 + ch;
    x += sc(50) + sc(6);
    if (g.cbBaud) MoveWindow(g.cbBaud, x, y1, sc(120), comboH, TRUE);
    x += sc(120) + sc(14);

    if (g.btnOpen) MoveWindow(g.btnOpen, x, y1, sc(110), ch, TRUE);
    x += sc(110) + sc(8);
    if (g.btnRefresh) MoveWindow(g.btnRefresh, x, y1, sc(72), ch, TRUE);

    /* 第二行：复选框 + 清空 / 保存日志 */
    int y2 = g.rcTool.top + sc(62);
    int bh = sc(32);
    int cx = g.rcTool.left + sc(16);
    if (g.chkAuto) MoveWindow(g.chkAuto, cx, y2, sc(104), bh, TRUE);
    cx += sc(104) + sc(4);
    if (g.chkTs) MoveWindow(g.chkTs, cx, y2, sc(104), bh, TRUE);
    cx += sc(104) + sc(4);
    if (g.chkHex) MoveWindow(g.chkHex, cx, y2, sc(70), bh, TRUE);
    if (g.btnSave) MoveWindow(g.btnSave, g.rcTool.right - sc(18) - sc(104), y2, sc(104), bh, TRUE);
    if (g.btnClear) MoveWindow(g.btnClear, g.rcTool.right - sc(18) - sc(104) - sc(8) - sc(76), y2, sc(76), bh, TRUE);

    /* 日志卡片 */
    g.rcLogCard.left = P;
    g.rcLogCard.top = g.rcTool.bottom + sc(16);
    g.rcLogCard.right = W - P;
    g.rcLogCard.bottom = g.rcSendCard.top - sc(12);
    if (g.rcLogCard.bottom < g.rcLogCard.top + sc(80))
        g.rcLogCard.bottom = g.rcLogCard.top + sc(80);
    g.rcLog.left = g.rcLogCard.left + 1;
    g.rcLog.top = g.rcLogCard.top + 1;
    g.rcLog.right = g.rcLogCard.right - 1;
    g.rcLog.bottom = g.rcLogCard.bottom - 1;
    if (g.hLog)
        MoveWindow(g.hLog, g.rcLog.left, g.rcLog.top,
                   g.rcLog.right - g.rcLog.left, g.rcLog.bottom - g.rcLog.top, TRUE);

    /* 底栏与发送卡片（底栏上方 10px 处、高 58 的卡片） */
    g.rcBottom.left = 0;
    g.rcBottom.top = H - sc(40);
    g.rcBottom.right = W;
    g.rcBottom.bottom = H;

    g.rcSendCard.left = P;
    g.rcSendCard.right = W - P;
    g.rcSendCard.bottom = g.rcBottom.top - sc(10);
    g.rcSendCard.top = g.rcSendCard.bottom - sc(58);

    int sy = g.rcSendCard.top + sc(12);
    int sh = sc(34);
    int sx = g.rcSendCard.right - sc(16) - sc(84);
    if (g.btnSend) MoveWindow(g.btnSend, sx, sy, sc(84), sh, TRUE);
    int crx = sx - sc(8) - sc(64);
    if (g.chkCrlf) MoveWindow(g.chkCrlf, crx, sy, sc(64), sh, TRUE);
    int fmx = crx - sc(8) - sc(92);
    if (g.cbFormat) MoveWindow(g.cbFormat, fmx, sy, sc(92), sh + sc(200), TRUE);

    g.rcInput.left = g.rcSendCard.left + sc(16);
    g.rcInput.top = g.rcSendCard.top + sc(12);
    g.rcInput.right = fmx - sc(10);
    g.rcInput.bottom = g.rcSendCard.top + sc(12) + sh;
    if (g.editTx)
        MoveWindow(g.editTx, g.rcInput.left + sc(2), g.rcInput.top + sc(2),
                   (g.rcInput.right - g.rcInput.left) - sc(4),
                   (g.rcInput.bottom - g.rcInput.top) - sc(4), TRUE);
}

static void draw_card(HDC dc, const RECT *r) {
    int rad = sc(12);
    HBRUSH b = CreateSolidBrush(C_CARD);
    HPEN p = CreatePen(PS_SOLID, 1, C_BORDER);
    HGDIOBJ ob = SelectObject(dc, b);
    HGDIOBJ op = SelectObject(dc, p);
    RoundRect(dc, r->left, r->top, r->right, r->bottom, rad * 2, rad * 2);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(b);
    DeleteObject(p);
}

static void draw_pill(HDC dc, int x, int y, int w, int h,
                      COLORREF bg, COLORREF fg, COLORREF dot, const wchar_t *text) {
    HBRUSH b = CreateSolidBrush(bg);
    HPEN p = CreatePen(PS_SOLID, 1, bg);
    HGDIOBJ ob = SelectObject(dc, b);
    HGDIOBJ op = SelectObject(dc, p);
    RoundRect(dc, x, y, x + w, y + h, h, h);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(b);
    DeleteObject(p);

    HBRUSH db = CreateSolidBrush(dot);
    HPEN dp = CreatePen(PS_SOLID, 1, dot);
    ob = SelectObject(dc, db);
    op = SelectObject(dc, dp);
    int d = sc(8), cy = y + h / 2;
    Ellipse(dc, x + sc(12), cy - d / 2, x + sc(12) + d, cy - d / 2 + d);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(db);
    DeleteObject(dp);

    RECT tr;
    tr.left = x + sc(12) + d + sc(8);
    tr.top = y;
    tr.right = x + w - sc(12);
    tr.bottom = y + h;
    HGDIOBJ of = SelectObject(dc, g.fontUI);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, fg);
    DrawTextW(dc, text, -1, &tr, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    SelectObject(dc, of);
}

static void paint_main(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);
    int W = rc.right, H = rc.bottom;
    if (W <= 0 || H <= 0) { EndPaint(hwnd, &ps); return; }

    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, W, H);
    HGDIOBJ oldb = SelectObject(mem, bmp);
    FillRect(mem, &rc, g.brBg);

    /* 标题区 */
    RECT r = { sc(20), sc(12), W - sc(20), sc(40) };
    HGDIOBJ of = SelectObject(mem, g.fontTitle);
    SetBkMode(mem, TRANSPARENT);
    SetTextColor(mem, C_TEXT);
    DrawTextW(mem, L"SerialProbe Serial Monitor", -1, &r, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    r.left = sc(21);
    r.top = sc(42);
    r.bottom = sc(60);
    SelectObject(mem, g.fontSub);
    SetTextColor(mem, C_MUTED);
    DrawTextW(mem, L"Real-time serial data · Native & lightweight · Zero dependencies", -1, &r, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);

    /* 右上角连接状态胶囊 */
    wchar_t pill[160];
    COLORREF pbg, pfg, dotc;
    if (g.connected) {
        wsprintfW(pill, L"Connected · %ls · %lu", g.port, (unsigned long)g.baud);
        pbg = RGB(209, 250, 229);
        pfg = RGB(6, 95, 70);
        dotc = RGB(16, 185, 129);
    } else {
        wcscpy(pill, L"Disconnected");
        pbg = RGB(226, 232, 240);
        pfg = RGB(71, 85, 105);
        dotc = RGB(148, 163, 184);
    }
    SelectObject(mem, g.fontUI);
    SIZE sz;
    GetTextExtentPoint32W(mem, pill, (int)wcslen(pill), &sz);
    int ph = sc(30);
    int pw = sc(12) + sc(8) + sc(8) + sz.cx + sc(16);
    int px = W - sc(20) - pw;
    int py = sc(19);
    draw_pill(mem, px, py, pw, ph, pbg, pfg, dotc, pill);

    /* 工具栏卡片与标签 */
    draw_card(mem, &g.rcTool);
    SelectObject(mem, g.fontUI);
    SetBkMode(mem, TRANSPARENT);
    SetTextColor(mem, C_MUTED);
    DrawTextW(mem, L"Port", -1, &g.rcLblPort, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    DrawTextW(mem, L"Baud", -1, &g.rcLblBaud, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);

    /* 日志卡片外框（RichEdit 覆盖其内部） */
    draw_card(mem, &g.rcLogCard);

    /* 发送卡片与输入框外框（聚焦时强调色描边） */
    draw_card(mem, &g.rcSendCard);
    {
        HBRUSH fb = CreateSolidBrush(C_CARD);
        HPEN pen = CreatePen(PS_SOLID, 1, g.edit_focus ? C_ACCENT : C_BORDER);
        HGDIOBJ ob = SelectObject(mem, fb);
        HGDIOBJ op = SelectObject(mem, pen);
        RoundRect(mem, g.rcInput.left, g.rcInput.top, g.rcInput.right, g.rcInput.bottom,
                  sc(16), sc(16));
        SelectObject(mem, ob);
        SelectObject(mem, op);
        DeleteObject(fb);
        DeleteObject(pen);
    }

    /* 底栏：状态信息 + RX/TX 统计 */
    SelectObject(mem, g.fontUI);
    SetTextColor(mem, g.status_color);
    RECT rl;
    rl.left = sc(22);
    rl.top = H - sc(34);
    rl.right = W - sc(310);
    rl.bottom = H - sc(10);
    DrawTextW(mem, g.status, -1, &rl, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);

    wchar_t nbr[32], nbt[32], rb[120];
    fmt_bytes(g.rx_total, nbr, 32);
    fmt_bytes(g.tx_total, nbt, 32);
    wsprintfW(rb, L"RX: %ls bytes · TX: %ls bytes", nbr, nbt);
    SetTextColor(mem, C_MUTED);
    RECT rr;
    rr.left = W - sc(310);
    rr.top = H - sc(34);
    rr.right = W - sc(22);
    rr.bottom = H - sc(10);
    DrawTextW(mem, rb, -1, &rr, DT_RIGHT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);

    BitBlt(hdc, 0, 0, W, H, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldb);
    DeleteObject(bmp);
    DeleteDC(mem);
    SelectObject(hdc, of);
    EndPaint(hwnd, &ps);
}

/* ───────────────────────── 日志右键菜单 ───────────────────────── */

static void show_log_menu(HWND hwnd) {
    POINT pt;
    GetCursorPos(&pt);
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, 1, L"Copy\tCtrl+C");
    AppendMenuW(m, MF_STRING, 2, L"Select All\tCtrl+A");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, 3, L"Clear");
    CHARRANGE cr;
    SendMessageW(g.hLog, EM_EXGETSEL, 0, (LPARAM)&cr);
    if (cr.cpMax <= cr.cpMin)
        EnableMenuItem(m, 1, MF_BYCOMMAND | MF_GRAYED);
    int cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, NULL);
    DestroyMenu(m);
    if (cmd == 1) {
        SendMessageW(g.hLog, WM_COPY, 0, 0);
    } else if (cmd == 2) {
        SendMessageW(g.hLog, EM_SETSEL, 0, -1);
        SetFocus(g.hLog);
    } else if (cmd == 3) {
        rich_clear();
        if (!g.connected) show_placeholder();
        InvalidateRect(g.hwnd, NULL, FALSE);
    }
}

/* ───────────────────────── 启动 Splash ───────────────────────── */

#define SPLASH_TIMER    1
#define SPLASH_IN_MS    200
#define SPLASH_HOLD_MS  900
#define SPLASH_OUT_MS   180

static HWND g_hSplash;
static ULONGLONG g_splashStart;

static void draw_logo(HDC dc, int x, int y, int size) {
    int rad = size * 24 / 100;
    HBRUSH b = CreateSolidBrush(C_ACCENT);
    HPEN p = CreatePen(PS_SOLID, 1, C_ACCENT);
    HGDIOBJ ob = SelectObject(dc, b);
    HGDIOBJ op = SelectObject(dc, p);
    RoundRect(dc, x, y, x + size, y + size, rad * 2, rad * 2);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(b);
    DeleteObject(p);

    static const int pts[8][2] = {
        { 20, 62 }, { 32, 62 }, { 32, 38 }, { 50, 38 },
        { 50, 62 }, { 68, 62 }, { 68, 40 }, { 80, 40 }
    };
    POINT wp[8];
    for (int i = 0; i < 8; i++) {
        wp[i].x = x + size * pts[i][0] / 100;
        wp[i].y = y + size * pts[i][1] / 100;
    }
    int sw = size * 9 / 100;
    if (sw < 1) sw = 1;
    HPEN wpn = CreatePen(PS_SOLID, sw, RGB(255, 255, 255));
    HGDIOBJ wop = SelectObject(dc, wpn);
    Polyline(dc, wp, 8);
    SelectObject(dc, wop);
    DeleteObject(wpn);
}

static void splash_finish(HWND hwnd) {
    if (hwnd) {
        KillTimer(hwnd, SPLASH_TIMER);
        if (g_hSplash == hwnd) g_hSplash = NULL;
        DestroyWindow(hwnd);
    }
    if (g.hwnd && !IsWindowVisible(g.hwnd)) {
        ShowWindow(g.hwnd, SW_SHOW);
        SetForegroundWindow(g.hwnd);
        UpdateWindow(g.hwnd);
        focus_log(); /* 初始焦点放在日志区，避免输入框出现蓝色选中高亮 */
    }
}

static void paint_splash(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);
    int W = rc.right, H = rc.bottom;
    if (W <= 0 || H <= 0) { EndPaint(hwnd, &ps); return; }

    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, W, H);
    HGDIOBJ oldb = SelectObject(mem, bmp);
    FillRect(mem, &rc, g.brCard);

    /* 圆角边框 */
    HPEN bp = CreatePen(PS_SOLID, 1, C_BORDER);
    HGDIOBJ op = SelectObject(mem, bp);
    HGDIOBJ ob = SelectObject(mem, GetStockObject(NULL_BRUSH));
    RoundRect(mem, 0, 0, W - 1, H - 1, sc(18), sc(18));
    SelectObject(mem, op);
    SelectObject(mem, ob);
    DeleteObject(bp);

    int P = sc(40);
    int logo = sc(64);
    draw_logo(mem, P, sc(46), logo);

    SetBkMode(mem, TRANSPARENT);
    SelectObject(mem, g.fontSplash);
    SetTextColor(mem, C_TEXT);
    RECT rt;
    rt.left = P + logo + sc(20);
    rt.top = sc(42);
    rt.right = W - P;
    rt.bottom = sc(42) + sc(34);
    DrawTextW(mem, L"SerialProbe", -1, &rt, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);

    SelectObject(mem, g.fontUI);
    SetTextColor(mem, C_MUTED);
    RECT rt2;
    rt2.left = P + logo + sc(21);
    rt2.top = sc(80);
    rt2.right = W - P;
    rt2.bottom = sc(80) + sc(24);
    DrawTextW(mem, L"Serial Monitor · Real-time serial data · Native & lightweight", -1, &rt2,
              DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);

    /* 进度条 */
    int bx = P, bw = W - 2 * P, bh = sc(5), by = H - sc(42);
    HBRUSH tb = CreateSolidBrush(RGB(226, 232, 240));
    HPEN tp = CreatePen(PS_SOLID, 1, RGB(226, 232, 240));
    ob = SelectObject(mem, tb);
    op = SelectObject(mem, tp);
    RoundRect(mem, bx, by, bx + bw, by + bh, bh, bh);
    SelectObject(mem, ob);
    SelectObject(mem, op);
    DeleteObject(tb);
    DeleteObject(tp);

    ULONGLONG elapsed = GetTickCount64() - g_splashStart;
    double frac = (double)elapsed / (double)(SPLASH_IN_MS + SPLASH_HOLD_MS);
    if (frac < 0) frac = 0;
    if (frac > 1) frac = 1;
    int fw = (int)(bw * frac);
    if (fw < bh) fw = bh;
    HBRUSH fb = CreateSolidBrush(C_ACCENT);
    HPEN fp = CreatePen(PS_SOLID, 1, C_ACCENT);
    ob = SelectObject(mem, fb);
    op = SelectObject(mem, fp);
    RoundRect(mem, bx, by, bx + fw, by + bh, bh, bh);
    SelectObject(mem, ob);
    SelectObject(mem, op);
    DeleteObject(fb);
    DeleteObject(fp);

    /* 文案：正在启动… / 版本 */
    SelectObject(mem, g.fontSub);
    SetTextColor(mem, C_MUTED);
    RECT rs;
    rs.left = P;
    rs.top = by - sc(28);
    rs.right = W - P;
    rs.bottom = by - sc(6);
    DrawTextW(mem, L"Starting…", -1, &rs, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    wchar_t verw[16], ver[40];
    u8_to_w(APP_VERSION, verw, 16);
    wsprintfW(ver, L"v%ls", verw);
    RECT rv = rs;
    rv.right = W - P - sc(2);
    DrawTextW(mem, ver, -1, &rv, DT_RIGHT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);

    BitBlt(hdc, 0, 0, W, H, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldb);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(hwnd, &ps);
}

static LRESULT CALLBACK splash_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    (void)lp;
    switch (msg) {
    case WM_TIMER:
        if (wp == SPLASH_TIMER) {
            ULONGLONG elapsed = GetTickCount64() - g_splashStart;
            ULONGLONG total = (ULONGLONG)(SPLASH_IN_MS + SPLASH_HOLD_MS + SPLASH_OUT_MS);
            int alpha;
            if (elapsed < SPLASH_IN_MS) {
                alpha = (int)(255 * elapsed / SPLASH_IN_MS);
            } else if (elapsed < (ULONGLONG)(SPLASH_IN_MS + SPLASH_HOLD_MS)) {
                alpha = 255;
            } else if (elapsed < total) {
                alpha = 255 - (int)(255 * (elapsed - SPLASH_IN_MS - SPLASH_HOLD_MS) / SPLASH_OUT_MS);
            } else {
                splash_finish(hwnd);
                return 0;
            }
            if (alpha < 0) alpha = 0;
            if (alpha > 255) alpha = 255;
            SetLayeredWindowAttributes(hwnd, 0, (BYTE)alpha, LWA_ALPHA);
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    case WM_PAINT:
        paint_splash(hwnd);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_LBUTTONDOWN:
    case WM_KEYDOWN:
        splash_finish(hwnd); /* 点击 / 按键可立即进入主界面 */
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void create_splash(HINSTANCE hi) {
    int w = sc(520), h = sc(264);
    RECT wa;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int x = wa.left + ((wa.right - wa.left) - w) / 2;
    int y = wa.top + ((wa.bottom - wa.top) - h) / 2 - sc(30);
    g_hSplash = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
                                L"SerialProbeSplash", L"", WS_POPUP,
                                x, y, w, h, NULL, NULL, hi, NULL);
    if (!g_hSplash) return;
    DWORD corner = 2;
    DwmSetWindowAttribute(g_hSplash, 33, &corner, sizeof(corner));
    g_splashStart = GetTickCount64();
    SetLayeredWindowAttributes(g_hSplash, 0, 0, LWA_ALPHA);
    ShowWindow(g_hSplash, SW_SHOWNOACTIVATE);
    UpdateWindow(g_hSplash);
    SetForegroundWindow(g_hSplash);
    SetTimer(g_hSplash, SPLASH_TIMER, 20, NULL);
}

/* ───────────────────────── 主窗口 ───────────────────────── */

static LRESULT CALLBACK main_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_SIZE:
        do_layout();
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        paint_main(hwnd);
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO *mmi = (MINMAXINFO *)lp;
        mmi->ptMinTrackSize.x = sc(900);
        mmi->ptMinTrackSize.y = sc(560);
        return 0;
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN: {
        HDC dc = (HDC)wp;
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, C_TEXT);
        SetBkColor(dc, C_CARD);
        return (LRESULT)g.brCard;
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX: {
        HDC dc = (HDC)wp;
        SetTextColor(dc, C_TEXT);
        SetBkColor(dc, C_CARD);
        return (LRESULT)g.brCard;
    }
    case WM_COMMAND: {
        int id = LOWORD(wp);
        int code = HIWORD(wp);
        switch (id) {
        case IDC_BTN_OPEN:
            if (code == BN_CLICKED) {
                if (g.connected) do_disconnect();
                else do_connect();
            }
            return 0;
        case IDC_BTN_REFRESH:
            if (code == BN_CLICKED) {
                refresh_ports(TRUE);
                show_conn_status();
            }
            return 0;
        case IDC_BTN_CLEAR:
            if (code == BN_CLICKED) {
                rich_clear();
                if (!g.connected) show_placeholder();
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        case IDC_BTN_SAVE:
            if (code == BN_CLICKED) do_save();
            return 0;
        case IDC_CHK_AUTO:
            if (code == BN_CLICKED) {
                g.auto_scroll = (SendMessageW(g.chkAuto, BM_GETCHECK, 0, 0) == BST_CHECKED);
                if (g.auto_scroll) {
                    LRESULT len = log_len();
                    SendMessageW(g.hLog, EM_SETSEL, (WPARAM)len, (LPARAM)len);
                    SendMessageW(g.hLog, EM_SCROLLCARET, 0, 0);
                }
            }
            return 0;
        case IDC_CHK_TS:
            if (code == BN_CLICKED)
                g.show_ts = (SendMessageW(g.chkTs, BM_GETCHECK, 0, 0) == BST_CHECKED);
            return 0;
        case IDC_CHK_HEX:
            if (code == BN_CLICKED) {
                BOOL nh = (SendMessageW(g.chkHex, BM_GETCHECK, 0, 0) == BST_CHECKED);
                if (nh != g.show_hex) {
                    g.show_hex = nh;
                    g.hex_col = 0;
                    g.at_line_start = TRUE;
                    g.utf8_pending_len = 0;
                    re_append_n(L"\r\n", 2, C_LOG_TEXT);
                }
            }
            return 0;
        case IDC_COMBO_PORT:
            if (code == CBN_DROPDOWN && !g.connected && !g.dropdown_guard) {
                /* 展开下拉框前自动刷新一次端口列表 */
                g.dropdown_guard = TRUE;
                refresh_ports(TRUE);
                PostMessageW(hwnd, WM_APP_SHOWDROP, 0, 0);
            }
            return 0;
        case IDC_BTN_SEND:
            if (code == BN_CLICKED) do_send();
            return 0;
        case IDC_COMBO_FMT:
            if (code == CBN_SELCHANGE) {
                g.send_hex = (SendMessageW(g.cbFormat, CB_GETCURSEL, 0, 0) == 1);
                EnableWindow(g.chkCrlf, !g.send_hex);
                SendMessageW(g.editTx, EM_SETCUEBANNER, TRUE,
                             (LPARAM)(g.send_hex ? L"HEX bytes, e.g. AA 01 FF"
                                                 : L"Type a message and press Enter to send"));
                InvalidateRect(hwnd, &g.rcSendCard, FALSE);
                SetFocus(g.editTx);
            }
            return 0;
        case IDC_CHK_CRLF:
            if (code == BN_CLICKED)
                g.send_crlf = (SendMessageW(g.chkCrlf, BM_GETCHECK, 0, 0) == BST_CHECKED);
            return 0;
        case IDC_EDIT_TX:
            if (code == EN_SETFOCUS) {
                g.edit_focus = TRUE;
                InvalidateRect(hwnd, &g.rcInput, FALSE);
            } else if (code == EN_KILLFOCUS) {
                g.edit_focus = FALSE;
                InvalidateRect(hwnd, &g.rcInput, FALSE);
            }
            return 0;
        }
        break;
    }
    case WM_APP_SHOWDROP:
        SendMessageW(g.cbPort, CB_SHOWDROPDOWN, TRUE, 0);
        g.dropdown_guard = FALSE;
        return 0;
    case WM_APP_RX:
        drain_rx();
        return 0;
    case WM_APP_LOST:
        if (g.connected) finish_connection(TRUE, (DWORD)wp);
        return 0;
    case WM_TIMER:
        if (wp == TIMER_STATUS) {
            KillTimer(hwnd, TIMER_STATUS);
            g.status_override = FALSE;
            show_conn_status();
        }
        return 0;
    case WM_CONTEXTMENU:
        if ((HWND)wp == g.hLog) {
            show_log_menu(hwnd);
            return 0;
        }
        break;
    case WM_CLOSE:
        do_disconnect();
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* ───────────────────────── 初始化与入口 ───────────────────────── */

static HFONT make_font(int pt10, BOOL bold) {
    LOGFONTW lf;
    memset(&lf, 0, sizeof(lf));
    lf.lfHeight = -MulDiv(pt10, g.dpi, 720);
    lf.lfWeight = bold ? FW_SEMIBOLD : FW_NORMAL;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = CLEARTYPE_QUALITY;
    wcscpy(lf.lfFaceName, L"Microsoft YaHei UI");
    return CreateFontIndirectW(&lf);
}

static void create_controls(HINSTANCE hi) {
    g.cbPort = CreateWindowExW(0, L"COMBOBOX", L"",
                               WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST,
                               0, 0, 10, 10, g.hwnd, (HMENU)(INT_PTR)IDC_COMBO_PORT, hi, NULL);
    g.cbBaud = CreateWindowExW(0, L"COMBOBOX", L"115200",
                               WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWN | CBS_AUTOHSCROLL,
                               0, 0, 10, 10, g.hwnd, (HMENU)(INT_PTR)IDC_COMBO_BAUD, hi, NULL);
    SendMessageW(g.cbPort, WM_SETFONT, (WPARAM)g.fontUI, FALSE);
    SendMessageW(g.cbBaud, WM_SETFONT, (WPARAM)g.fontUI, FALSE);
    SendMessageW(g.cbPort, CB_SETITEMHEIGHT, (WPARAM)-1, sc(32));
    SendMessageW(g.cbPort, CB_SETITEMHEIGHT, 0, sc(28));
    SendMessageW(g.cbBaud, CB_SETITEMHEIGHT, (WPARAM)-1, sc(32));
    SendMessageW(g.cbBaud, CB_SETITEMHEIGHT, 0, sc(28));
    SendMessageW(g.cbPort, CB_SETMINVISIBLE, 10, 0);
    SendMessageW(g.cbBaud, CB_SETMINVISIBLE, 10, 0);
    SendMessageW(g.cbBaud, CB_LIMITTEXT, 10, 0);

    static const int bauds[] = {
        300, 600, 1200, 2400, 4800, 9600, 14400, 19200, 38400, 57600,
        115200, 230400, 460800, 921600, 1000000, 1500000, 2000000
    };
    for (size_t i = 0; i < sizeof(bauds) / sizeof(bauds[0]); i++) {
        wchar_t b[16];
        wsprintfW(b, L"%d", bauds[i]);
        SendMessageW(g.cbBaud, CB_ADDSTRING, 0, (LPARAM)b);
    }
    SetWindowTextW(g.cbBaud, L"115200");
    SendMessageW(g.cbBaud, CB_SETEDITSEL, 0, MAKELPARAM(6, 6)); /* 光标放到末尾，避免整段蓝色高亮 */

    g.btnOpen = make_button(g.hwnd, IDC_BTN_OPEN, L"Open Port", BTN_PRIMARY, hi);
    g.btnRefresh = make_button(g.hwnd, IDC_BTN_REFRESH, L"Refresh", BTN_SECOND, hi);
    g.btnClear = make_button(g.hwnd, IDC_BTN_CLEAR, L"Clear", BTN_SECOND, hi);
    g.btnSave = make_button(g.hwnd, IDC_BTN_SAVE, L"Save Log", BTN_SECOND, hi);

    g.chkAuto = CreateWindowExW(0, L"BUTTON", L"Auto-scroll",
                                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                                0, 0, 10, 10, g.hwnd, (HMENU)(INT_PTR)IDC_CHK_AUTO, hi, NULL);
    g.chkTs = CreateWindowExW(0, L"BUTTON", L"Timestamps",
                              WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                              0, 0, 10, 10, g.hwnd, (HMENU)(INT_PTR)IDC_CHK_TS, hi, NULL);
    g.chkHex = CreateWindowExW(0, L"BUTTON", L"HEX",
                               WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                               0, 0, 10, 10, g.hwnd, (HMENU)(INT_PTR)IDC_CHK_HEX, hi, NULL);
    SendMessageW(g.chkAuto, WM_SETFONT, (WPARAM)g.fontUI, FALSE);
    SendMessageW(g.chkTs, WM_SETFONT, (WPARAM)g.fontUI, FALSE);
    SendMessageW(g.chkHex, WM_SETFONT, (WPARAM)g.fontUI, FALSE);
    SendMessageW(g.chkAuto, BM_SETCHECK, BST_CHECKED, 0);
    g.auto_scroll = TRUE;

    g.hLog = CreateWindowExW(0, L"RICHEDIT50W", L"",
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL |
                             ES_MULTILINE | ES_READONLY | ES_NOHIDESEL,
                             0, 0, 10, 10, g.hwnd, (HMENU)(INT_PTR)IDC_LOG, hi, NULL);
    SendMessageW(g.hLog, EM_EXLIMITTEXT, 0, 1400000);
    SendMessageW(g.hLog, EM_SETBKGNDCOLOR, 0, (LPARAM)C_CARD);
    SendMessageW(g.hLog, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                 MAKELONG(sc(14), sc(14)));
    CHARFORMAT2W cf;
    memset(&cf, 0, sizeof(cf));
    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_FACE | CFM_SIZE | CFM_COLOR | CFM_CHARSET | CFM_WEIGHT;
    cf.dwEffects = 0;
    cf.yHeight = 210; /* 10.5pt，twips */
    cf.wWeight = FW_NORMAL;
    cf.crTextColor = C_LOG_TEXT;
    cf.bCharSet = DEFAULT_CHARSET;
    wcscpy(cf.szFaceName, L"Consolas");
    SendMessageW(g.hLog, EM_SETCHARFORMAT, SCF_ALL, (LPARAM)&cf);
    SendMessageW(g.hLog, EM_SETCHARFORMAT, SCF_DEFAULT, (LPARAM)&cf);

    /* 发送栏：输入框 + 格式（Text / HEX）+ CRLF + Send */
    g.editTx = CreateWindowExW(0, L"EDIT", L"",
                               WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | ES_LEFT,
                               0, 0, 10, 10, g.hwnd, (HMENU)(INT_PTR)IDC_EDIT_TX, hi, NULL);
    SendMessageW(g.editTx, WM_SETFONT, (WPARAM)g.fontUI, FALSE);
    SendMessageW(g.editTx, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                 MAKELONG(sc(8), sc(8)));
    SendMessageW(g.editTx, EM_LIMITTEXT, TX_MAX_CHARS, 0);
    SendMessageW(g.editTx, EM_SETCUEBANNER, TRUE,
                 (LPARAM)L"Type a message and press Enter to send");

    g.cbFormat = CreateWindowExW(0, L"COMBOBOX", L"",
                                 WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST,
                                 0, 0, 10, 10, g.hwnd, (HMENU)(INT_PTR)IDC_COMBO_FMT, hi, NULL);
    SendMessageW(g.cbFormat, WM_SETFONT, (WPARAM)g.fontUI, FALSE);
    SendMessageW(g.cbFormat, CB_SETITEMHEIGHT, (WPARAM)-1, sc(32));
    SendMessageW(g.cbFormat, CB_SETITEMHEIGHT, 0, sc(28));
    SendMessageW(g.cbFormat, CB_ADDSTRING, 0, (LPARAM)L"Text");
    SendMessageW(g.cbFormat, CB_ADDSTRING, 0, (LPARAM)L"HEX");
    SendMessageW(g.cbFormat, CB_SETCURSEL, 0, 0);
    g.send_hex = FALSE;

    g.chkCrlf = CreateWindowExW(0, L"BUTTON", L"CRLF",
                                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                                0, 0, 10, 10, g.hwnd, (HMENU)(INT_PTR)IDC_CHK_CRLF, hi, NULL);
    SendMessageW(g.chkCrlf, WM_SETFONT, (WPARAM)g.fontUI, FALSE);
    SendMessageW(g.chkCrlf, BM_SETCHECK, BST_CHECKED, 0);
    g.send_crlf = TRUE;

    g.btnSend = make_button(g.hwnd, IDC_BTN_SEND, L"Send", BTN_PRIMARY, hi);
}

static void cleanup_resources(void) {
    if (g.brBg) DeleteObject(g.brBg);
    if (g.brCard) DeleteObject(g.brCard);
    if (g.fontUI) DeleteObject(g.fontUI);
    if (g.fontBold) DeleteObject(g.fontBold);
    if (g.fontTitle) DeleteObject(g.fontTitle);
    if (g.fontSub) DeleteObject(g.fontSub);
    if (g.fontSplash) DeleteObject(g.fontSplash);
    if (g.rx) { free(g.rx); g.rx = NULL; }
    if (g.hRichLib) { FreeLibrary(g.hRichLib); g.hRichLib = NULL; }
    DeleteCriticalSection(&g.cs);
}

int gui_main(void) {
    SetProcessDPIAware();
    memset(&g, 0, sizeof(g));
    g.at_line_start = TRUE;

    HINSTANCE hi = GetModuleHandleW(NULL);
    HDC sdc = GetDC(NULL);
    g.dpi = GetDeviceCaps(sdc, LOGPIXELSX);
    ReleaseDC(NULL, sdc);
    if (g.dpi <= 0) g.dpi = 96;

    INITCOMMONCONTROLSEX icc;
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES;
    InitCommonControlsEx(&icc);

    HMODULE hRich = LoadLibraryW(L"Msftedit.dll");
    if (!hRich) {
        MessageBoxW(NULL, L"Failed to load Msftedit.dll. The log view cannot be created.",
                    L"SerialProbe", MB_ICONERROR);
        return 1;
    }
    g.hRichLib = hRich;
    InitializeCriticalSection(&g.cs);

    g.fontUI = make_font(95, FALSE);
    g.fontBold = make_font(95, TRUE);
    g.fontTitle = make_font(150, TRUE);
    g.fontSub = make_font(90, FALSE);
    g.fontSplash = make_font(170, TRUE);
    g.brBg = CreateSolidBrush(C_BG);
    g.brCard = CreateSolidBrush(C_CARD);

    /* 应用图标（内嵌多尺寸 .ico 资源） */
    HICON hIconLarge = (HICON)LoadImageW(hi, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON,
                                         sc(48), sc(48), LR_DEFAULTCOLOR);
    HICON hIconSmall = (HICON)LoadImageW(hi, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON,
                                         GetSystemMetrics(SM_CXSMICON),
                                         GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);
    if (!hIconLarge) hIconLarge = LoadIconW(NULL, IDI_APPLICATION);
    if (!hIconSmall) hIconSmall = LoadIconW(NULL, IDI_APPLICATION);

    WNDCLASSEXW bc;
    memset(&bc, 0, sizeof(bc));
    bc.cbSize = sizeof(bc);
    bc.style = CS_HREDRAW | CS_VREDRAW;
    bc.lpfnWndProc = btn_proc;
    bc.hInstance = hi;
    bc.hCursor = LoadCursorW(NULL, IDC_HAND);
    bc.lpszClassName = L"ProbeButton";
    RegisterClassExW(&bc);

    WNDCLASSEXW scx;
    memset(&scx, 0, sizeof(scx));
    scx.cbSize = sizeof(scx);
    scx.lpfnWndProc = splash_proc;
    scx.hInstance = hi;
    scx.hCursor = LoadCursorW(NULL, IDC_ARROW);
    scx.hIcon = hIconSmall;
    scx.lpszClassName = L"SerialProbeSplash";
    RegisterClassExW(&scx);

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = main_proc;
    wc.hInstance = hi;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hIcon = hIconLarge;
    wc.hIconSm = hIconSmall;
    wc.lpszClassName = L"SerialProbeMain";
    RegisterClassExW(&wc);

    RECT wa;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int ww = sc(1220), wh = sc(800);
    if (ww > wa.right - wa.left - sc(40)) ww = wa.right - wa.left - sc(40);
    if (wh > wa.bottom - wa.top - sc(40)) wh = wa.bottom - wa.top - sc(40);
    int wx = wa.left + ((wa.right - wa.left) - ww) / 2;
    int wy = wa.top + ((wa.bottom - wa.top) - wh) / 2;

    HWND hwnd = CreateWindowExW(0, L"SerialProbeMain", L"SerialProbe — Serial Monitor",
                                WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                                wx, wy, ww, wh, NULL, NULL, hi, NULL);
    if (!hwnd) {
        MessageBoxW(NULL, L"Failed to create the main window.", L"SerialProbe", MB_ICONERROR);
        cleanup_resources();
        return 1;
    }
    g.hwnd = hwnd;

    /* Win11：标题栏配色与内容协调、窗口圆角（旧系统调用失败无副作用） */
    COLORREF cap = C_BG;
    DwmSetWindowAttribute(hwnd, 35, &cap, sizeof(cap));       /* DWMWA_CAPTION_COLOR */
    COLORREF tcol = C_TEXT;
    DwmSetWindowAttribute(hwnd, 36, &tcol, sizeof(tcol));      /* DWMWA_TEXT_COLOR */
    DWORD corner = 2;                                           /* DWMWCP_ROUND */
    DwmSetWindowAttribute(hwnd, 33, &corner, sizeof(corner));  /* DWMWA_WINDOW_CORNER_PREFERENCE */

    create_controls(hi);
    update_controls();
    refresh_ports(FALSE);
    show_conn_status();
    show_placeholder();
    do_layout();

    /* 先显示启动 Splash，结束后再显示主窗口（主窗口已在后台准备完毕） */
    create_splash(hi);
    if (!g_hSplash) {
        ShowWindow(hwnd, SW_SHOW);
        UpdateWindow(hwnd);
        focus_log();
    }

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_F5) {
            if (!g.connected) {
                refresh_ports(TRUE);
                show_conn_status();
            }
            continue;
        }
        if (msg.message == WM_KEYDOWN && msg.hwnd == g.hLog &&
            msg.wParam == 'A' && (GetKeyState(VK_CONTROL) & 0x8000)) {
            SendMessageW(g.hLog, EM_SETSEL, 0, -1);
            continue;
        }
        if (msg.message == WM_KEYDOWN && msg.hwnd == g.editTx && msg.wParam == VK_RETURN) {
            do_send();
            continue;
        }
        if (IsDialogMessageW(g.hwnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    cleanup_resources();
    return (int)msg.wParam;
}

/* ───────────────────────── 入口分派：GUI / CLI ───────────────────────── */

/* 本程序为 GUI 子系统：带命令行参数运行时，若已有重定向句柄（管道/文件）就直接写；
 * 否则附加到父控制台并显式设置标准输出/错误句柄。 */
static void ensure_console(void) {
    HANDLE ho = GetStdHandle(STD_OUTPUT_HANDLE);
    HANDLE he = GetStdHandle(STD_ERROR_HANDLE);
    BOOL ok_o = ho && ho != INVALID_HANDLE_VALUE;
    BOOL ok_e = he && he != INVALID_HANDLE_VALUE;
    if (!ok_o || !ok_e) {
        if (AttachConsole(ATTACH_PARENT_PROCESS)) {
            HANDLE hc = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, NULL,
                                    OPEN_EXISTING, 0, NULL);
            if (hc != INVALID_HANDLE_VALUE) {
                SetStdHandle(STD_OUTPUT_HANDLE, hc);
                SetStdHandle(STD_ERROR_HANDLE, hc);
            }
        }
    }
}

int main(int argc, char **argv) {
    if (argc <= 1) return gui_main();
    if (strcmp(argv[1], "-g") == 0 || strcmp(argv[1], "--gui") == 0) return gui_main();
    ensure_console();
    return cli_main(argc, argv);
}

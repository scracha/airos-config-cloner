#include "common.h"
#include <windowsx.h>
#include <commdlg.h>   /* GetOpenFileNameA */
#include <process.h>   /* _beginthreadex */

/* Control IDs */
#define IDC_SRC_IP          101
#define IDC_DST_IP          102
#define IDC_SRC_USER        103
#define IDC_SRC_PASS        104
#define IDC_SRC_PORT        105
#define IDC_DST_USER        106
#define IDC_DST_PASS        107
#define IDC_DST_PORT        108
#define IDC_BTN_CLONE       110
#define IDC_BTN_SAVE_CREDS  111
#define IDC_BTN_CLEAR_LOG   112
#define IDC_BTN_LOAD_CFG    113
#define IDC_BTN_CLEAR_CFG   114
#define IDC_LOG_EDIT        120
#define IDC_STATUS_BAR      130
#define IDC_AC2_HOST        140
#define IDC_AC2_USER        141
#define IDC_AC2_PASS        142
#define IDC_AC2_PORT        143
#define IDC_PROGRESS        150
#define IDC_LBL_CFG_FILE    160

/* Custom messages for thread -> GUI communication */
#define WM_CLONE_LOG    (WM_USER + 1)
#define WM_CLONE_DONE   (WM_USER + 2)

/* Global handles */
static HWND g_hwnd = NULL;
static HWND g_edit_src_ip, g_edit_dst_ip;
static HWND g_edit_src_user, g_edit_src_pass, g_edit_src_port;
static HWND g_edit_dst_user, g_edit_dst_pass, g_edit_dst_port;
static HWND g_edit_log, g_btn_clone, g_progress;
static HWND g_edit_ac2_host, g_edit_ac2_user, g_edit_ac2_pass, g_edit_ac2_port;
static HWND g_lbl_cfg_file = NULL;
static HWND g_tooltip = NULL;
static HFONT g_font = NULL;
static bool g_clone_running = false;
static HANDLE g_clone_thread = NULL;

/* Loaded config file content (used instead of SSH to source) */
static char *g_loaded_config = NULL;
static char g_loaded_config_path[MAX_PATH] = {0};

/* Forward declarations */
static void gui_log_append(const char *text);

/* Thread parameters */
typedef struct {
    CloneParams params;
    bool use_ac2;           /* true = use AirControl2 fallback */
    bool use_file;          /* true = use loaded config file as source */
    char *file_config;      /* copy of loaded config (owned by thread) */
} CloneThreadParams;

/**
 * Open file dialog and load an AirOS system.cfg into memory.
 */
static void load_config_from_file(void)
{
    OPENFILENAMEA ofn = {0};
    char filename[MAX_PATH] = {0};

    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = "Config Files (*.cfg)\0*.cfg\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = filename;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrTitle = "Load Source Config File (system.cfg)";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;

    if (!GetOpenFileNameA(&ofn))
        return;  /* user cancelled */

    /* Read the file */
    HANDLE hFile = CreateFileA(filename, GENERIC_READ, FILE_SHARE_READ, NULL,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) {
        MessageBoxA(g_hwnd, "Could not open file.", "Error", MB_OK | MB_ICONERROR);
        return;
    }

    DWORD fileSize = GetFileSize(hFile, NULL);
    if (fileSize == 0 || fileSize > MAX_CONFIG_SIZE) {
        CloseHandle(hFile);
        MessageBoxA(g_hwnd, "File is empty or too large (max 256KB).", "Error", MB_OK | MB_ICONERROR);
        return;
    }

    /* Free previous loaded config */
    if (g_loaded_config) {
        free(g_loaded_config);
        g_loaded_config = NULL;
    }

    g_loaded_config = (char *)malloc(fileSize + 1);
    if (!g_loaded_config) {
        CloseHandle(hFile);
        MessageBoxA(g_hwnd, "Memory allocation failed.", "Error", MB_OK | MB_ICONERROR);
        return;
    }

    DWORD bytesRead;
    if (!ReadFile(hFile, g_loaded_config, fileSize, &bytesRead, NULL)) {
        CloseHandle(hFile);
        free(g_loaded_config);
        g_loaded_config = NULL;
        MessageBoxA(g_hwnd, "Failed to read file.", "Error", MB_OK | MB_ICONERROR);
        return;
    }
    CloseHandle(hFile);
    g_loaded_config[bytesRead] = '\0';

    /* Validate it looks like an AirOS config */
    if (!strstr(g_loaded_config, "=")) {
        free(g_loaded_config);
        g_loaded_config = NULL;
        MessageBoxA(g_hwnd, "File does not appear to be an AirOS config (no key=value pairs found).",
                    "Invalid File", MB_OK | MB_ICONWARNING);
        return;
    }

    /* Store path and update label */
    strcpy_s(g_loaded_config_path, sizeof(g_loaded_config_path), filename);

    /* Show just the filename in the label */
    const char *basename = strrchr(filename, '\\');
    if (!basename) basename = strrchr(filename, '/');
    basename = basename ? basename + 1 : filename;

    char label_text[128];
    snprintf(label_text, sizeof(label_text), "Loaded: %s (%lu bytes)", basename, (unsigned long)bytesRead);
    SetWindowTextA(g_lbl_cfg_file, label_text);

    char log_msg[256];
    snprintf(log_msg, sizeof(log_msg), "Loaded config from file: %s (%lu bytes)", filename, (unsigned long)bytesRead);
    gui_log_append(log_msg);
    gui_log_append("Source IP/credentials will be ignored - config will be pushed from this file.");
}

/**
 * Add a tooltip to a control.
 */
static void add_tooltip(HWND hCtrl, const char *text)
{
    if (!g_tooltip) return;

    TOOLINFOA ti = {0};
    ti.cbSize = sizeof(ti);
    ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    ti.hwnd = GetParent(hCtrl);
    ti.uId = (UINT_PTR)hCtrl;
    ti.lpszText = (LPSTR)text;

    SendMessageA(g_tooltip, TTM_ADDTOOLA, 0, (LPARAM)&ti);
}

/**
 * Append text to the log edit control (thread-safe via PostMessage).
 */
static void gui_log_append(const char *text)
{
    int len = GetWindowTextLengthA(g_edit_log);
    SendMessageA(g_edit_log, EM_SETSEL, (WPARAM)len, (LPARAM)len);
    SendMessageA(g_edit_log, EM_REPLACESEL, FALSE, (LPARAM)text);
    SendMessageA(g_edit_log, EM_REPLACESEL, FALSE, (LPARAM)"\r\n");
    SendMessageA(g_edit_log, EM_SCROLLCARET, 0, 0);
}

/**
 * Log callback called from clone thread - posts message to GUI thread.
 */
static void clone_log_callback(const char *msg, void *userdata)
{
    (void)userdata;
    char *dup = _strdup(msg);
    if (dup) {
        PostMessageA(g_hwnd, WM_CLONE_LOG, 0, (LPARAM)dup);
    }
}

/**
 * Clone worker thread function.
 */
static unsigned __stdcall clone_thread_proc(void *arg)
{
    CloneThreadParams *tp = (CloneThreadParams *)arg;
    CloneResult result;

    if (tp->use_file) {
        result = clone_from_buffer(&tp->params, tp->file_config, clone_log_callback, NULL);
        free(tp->file_config);
    } else if (tp->use_ac2) {
        result = clone_from_ac2(&tp->params, clone_log_callback, NULL);
    } else {
        result = clone_config(&tp->params, clone_log_callback, NULL);
    }

    PostMessageA(g_hwnd, WM_CLONE_DONE, (WPARAM)result, 0);
    free(tp);
    return 0;
}

/**
 * Start the clone operation in a background thread.
 */
static void start_clone(bool use_ac2)
{
    if (g_clone_running) {
        MessageBoxA(g_hwnd, "A clone operation is already in progress.",
                    "Busy", MB_OK | MB_ICONWARNING);
        return;
    }

    CloneThreadParams *tp = (CloneThreadParams *)calloc(1, sizeof(CloneThreadParams));

    /* Read GUI fields */
    GetWindowTextA(g_edit_src_ip, tp->params.src_ip, MAX_IP_LEN);
    GetWindowTextA(g_edit_dst_ip, tp->params.dst_ip, MAX_IP_LEN);

    /* Source credentials */
    GetWindowTextA(g_edit_src_user, tp->params.src_user, MAX_USER_LEN);
    GetWindowTextA(g_edit_src_pass, tp->params.src_pass, MAX_PASS_LEN);
    char port_str[MAX_PORT_LEN];
    GetWindowTextA(g_edit_src_port, port_str, MAX_PORT_LEN);
    tp->params.src_port = atoi(port_str);
    if (tp->params.src_port <= 0) tp->params.src_port = DEFAULT_AIROS_PORT;

    /* Destination credentials */
    GetWindowTextA(g_edit_dst_user, tp->params.dst_user, MAX_USER_LEN);
    GetWindowTextA(g_edit_dst_pass, tp->params.dst_pass, MAX_PASS_LEN);
    GetWindowTextA(g_edit_dst_port, port_str, MAX_PORT_LEN);
    tp->params.dst_port = atoi(port_str);
    if (tp->params.dst_port <= 0) tp->params.dst_port = DEFAULT_AIROS_PORT;

    /* AC2 fields */
    GetWindowTextA(g_edit_ac2_host, tp->params.ac2_host, MAX_IP_LEN);
    GetWindowTextA(g_edit_ac2_user, tp->params.ac2_user, MAX_USER_LEN);
    GetWindowTextA(g_edit_ac2_pass, tp->params.ac2_pass, MAX_PASS_LEN);
    char ac2_port_str[MAX_PORT_LEN];
    GetWindowTextA(g_edit_ac2_port, ac2_port_str, MAX_PORT_LEN);
    tp->params.ac2_port = atoi(ac2_port_str);
    if (tp->params.ac2_port <= 0) tp->params.ac2_port = DEFAULT_AC2_PORT;
    strcpy_s(tp->params.ac2_proto, sizeof(tp->params.ac2_proto), "https");

    /* Validate required fields */
    if (!tp->params.src_ip[0] && !g_loaded_config) {
        MessageBoxA(g_hwnd, "Source IP is required (or load a config file).", "Validation", MB_OK | MB_ICONWARNING);
        free(tp);
        return;
    }
    if (!tp->params.dst_ip[0]) {
        MessageBoxA(g_hwnd, "Destination IP is required.", "Validation", MB_OK | MB_ICONWARNING);
        free(tp);
        return;
    }

    /* Fill blanks from stored credentials */
    StoredCredentials stored;
    bool have_stored = creds_load(&stored);

    if (have_stored) {
        if (!tp->params.src_user[0])
            strcpy_s(tp->params.src_user, sizeof(tp->params.src_user), stored.airos_user);
        if (!tp->params.src_pass[0])
            strcpy_s(tp->params.src_pass, sizeof(tp->params.src_pass), stored.airos_pass);
        if (!tp->params.dst_user[0])
            strcpy_s(tp->params.dst_user, sizeof(tp->params.dst_user), stored.airos_user);
        if (!tp->params.dst_pass[0])
            strcpy_s(tp->params.dst_pass, sizeof(tp->params.dst_pass), stored.airos_pass);
        if (!tp->params.ac2_host[0])
            strcpy_s(tp->params.ac2_host, sizeof(tp->params.ac2_host), stored.ac2_host);
        if (!tp->params.ac2_user[0])
            strcpy_s(tp->params.ac2_user, sizeof(tp->params.ac2_user), stored.ac2_user);
        if (!tp->params.ac2_pass[0])
            strcpy_s(tp->params.ac2_pass, sizeof(tp->params.ac2_pass), stored.ac2_pass);
        if (tp->params.ac2_port == DEFAULT_AC2_PORT && stored.ac2_port > 0)
            tp->params.ac2_port = stored.ac2_port;
    }

    /* Final fallback to defaults */
    if (!tp->params.src_user[0]) strcpy_s(tp->params.src_user, sizeof(tp->params.src_user), DEFAULT_AIROS_USER);
    if (!tp->params.src_pass[0]) strcpy_s(tp->params.src_pass, sizeof(tp->params.src_pass), DEFAULT_AIROS_PASS);
    if (!tp->params.dst_user[0]) strcpy_s(tp->params.dst_user, sizeof(tp->params.dst_user), DEFAULT_AIROS_USER);
    if (!tp->params.dst_pass[0]) strcpy_s(tp->params.dst_pass, sizeof(tp->params.dst_pass), DEFAULT_AIROS_PASS);

    tp->use_ac2 = use_ac2;

    /* Check if we have a loaded config file to use as source */
    tp->use_file = false;
    tp->file_config = NULL;
    if (!use_ac2 && g_loaded_config) {
        tp->use_file = true;
        tp->file_config = _strdup(g_loaded_config);
    }

    /* Update UI */
    g_clone_running = true;
    EnableWindow(g_btn_clone, FALSE);
    SendMessageA(g_progress, PBM_SETMARQUEE, TRUE, 30);

    gui_log_append("=== Starting clone operation ===");

    /* Launch thread */
    g_clone_thread = (HANDLE)_beginthreadex(NULL, 0, clone_thread_proc, tp, 0, NULL);
}

/**
 * Save credentials from the GUI fields.
 */
static void save_credentials(void)
{
    StoredCredentials creds = {0};
    char port_str[MAX_PORT_LEN];

    /* Save source creds as the "default" AirOS creds */
    GetWindowTextA(g_edit_src_user, creds.airos_user, MAX_USER_LEN);
    GetWindowTextA(g_edit_src_pass, creds.airos_pass, MAX_PASS_LEN);
    GetWindowTextA(g_edit_src_port, port_str, MAX_PORT_LEN);
    creds.airos_port = atoi(port_str);
    if (creds.airos_port <= 0) creds.airos_port = DEFAULT_AIROS_PORT;

    GetWindowTextA(g_edit_ac2_host, creds.ac2_host, MAX_IP_LEN);
    GetWindowTextA(g_edit_ac2_user, creds.ac2_user, MAX_USER_LEN);
    GetWindowTextA(g_edit_ac2_pass, creds.ac2_pass, MAX_PASS_LEN);
    char ac2_port_str[MAX_PORT_LEN];
    GetWindowTextA(g_edit_ac2_port, ac2_port_str, MAX_PORT_LEN);
    creds.ac2_port = atoi(ac2_port_str);
    if (creds.ac2_port <= 0) creds.ac2_port = DEFAULT_AC2_PORT;
    strcpy_s(creds.ac2_proto, sizeof(creds.ac2_proto), "https");

    if (creds_save(&creds)) {
        MessageBoxA(g_hwnd, "Credentials saved (encrypted with DPAPI).",
                    "Saved", MB_OK | MB_ICONINFORMATION);
    } else {
        MessageBoxA(g_hwnd, "Failed to save credentials.",
                    "Error", MB_OK | MB_ICONERROR);
    }
}

/**
 * Load stored credentials into GUI fields.
 */
static void load_credentials_to_gui(void)
{
    StoredCredentials creds;
    if (creds_load(&creds)) {
        char port_str[MAX_PORT_LEN];

        SetWindowTextA(g_edit_src_user, creds.airos_user);
        SetWindowTextA(g_edit_src_pass, creds.airos_pass);
        snprintf(port_str, sizeof(port_str), "%d", creds.airos_port ? creds.airos_port : DEFAULT_AIROS_PORT);
        SetWindowTextA(g_edit_src_port, port_str);

        /* Pre-fill destination with same defaults */
        SetWindowTextA(g_edit_dst_user, creds.airos_user);
        SetWindowTextA(g_edit_dst_pass, creds.airos_pass);
        SetWindowTextA(g_edit_dst_port, port_str);

        SetWindowTextA(g_edit_ac2_host, creds.ac2_host);
        SetWindowTextA(g_edit_ac2_user, creds.ac2_user);
        SetWindowTextA(g_edit_ac2_pass, creds.ac2_pass);
        char ac2_port_str[MAX_PORT_LEN];
        snprintf(ac2_port_str, sizeof(ac2_port_str), "%d", creds.ac2_port ? creds.ac2_port : DEFAULT_AC2_PORT);
        SetWindowTextA(g_edit_ac2_port, ac2_port_str);
    }
}

/**
 * Create a label (static text) control.
 */
static HWND create_label(HWND parent, const char *text, int x, int y, int w, int h)
{
    HWND hwnd = CreateWindowExA(0, "STATIC", text,
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        x, y, w, h, parent, NULL, GetModuleHandle(NULL), NULL);
    SendMessageA(hwnd, WM_SETFONT, (WPARAM)g_font, TRUE);
    return hwnd;
}

/**
 * Create an edit control.
 */
static HWND create_edit(HWND parent, int id, int x, int y, int w, int h, DWORD extra_style)
{
    HWND hwnd = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | extra_style,
        x, y, w, h, parent, (HMENU)(INT_PTR)id, GetModuleHandle(NULL), NULL);
    SendMessageA(hwnd, WM_SETFONT, (WPARAM)g_font, TRUE);
    return hwnd;
}

/**
 * Create a button control.
 */
static HWND create_button(HWND parent, const char *text, int id, int x, int y, int w, int h)
{
    HWND hwnd = CreateWindowExA(0, "BUTTON", text,
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        x, y, w, h, parent, (HMENU)(INT_PTR)id, GetModuleHandle(NULL), NULL);
    SendMessageA(hwnd, WM_SETFONT, (WPARAM)g_font, TRUE);
    return hwnd;
}

/**
 * Window procedure.
 */
static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg) {
    case WM_CREATE: {
        int row_h = 24, gap = 6;
        int lbl_w = 90, edit_w = 150;
        int col1_x = 10, col1_edit_x = col1_x + lbl_w + 5;
        int col2_x = 280, col2_edit_x = col2_x + lbl_w + 5;
        int col3_x = 550, col3_edit_x = col3_x + 100 + 5;
        HWND hLabel;

        /* Create tooltip control */
        g_tooltip = CreateWindowExA(WS_EX_TOPMOST, TOOLTIPS_CLASSA, NULL,
            WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
            CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
            hwnd, NULL, GetModuleHandle(NULL), NULL);
        SendMessageA(g_tooltip, TTM_SETMAXTIPWIDTH, 0, 300);

        /* === Column 1: Source === */
        int y = 10;
        create_label(hwnd, "--- Source ---", col1_x, y, 200, row_h);
        y += row_h + gap;

        create_label(hwnd, "IP Address:", col1_x, y + 2, lbl_w, row_h);
        g_edit_src_ip = create_edit(hwnd, IDC_SRC_IP, col1_edit_x, y, edit_w, row_h, 0);
        y += row_h + gap;

        create_label(hwnd, "Username:", col1_x, y + 2, lbl_w, row_h);
        g_edit_src_user = create_edit(hwnd, IDC_SRC_USER, col1_edit_x, y, edit_w, row_h, 0);
        y += row_h + gap;

        create_label(hwnd, "Password:", col1_x, y + 2, lbl_w, row_h);
        g_edit_src_pass = create_edit(hwnd, IDC_SRC_PASS, col1_edit_x, y, edit_w, row_h, ES_PASSWORD);
        y += row_h + gap;

        create_label(hwnd, "SSH Port:", col1_x, y + 2, lbl_w, row_h);
        g_edit_src_port = create_edit(hwnd, IDC_SRC_PORT, col1_edit_x, y, 60, row_h, ES_NUMBER);
        SetWindowTextA(g_edit_src_port, "22");
        y += row_h + gap;

        /* Load config from file button */
        {
            HWND hBtn = create_button(hwnd, "Load Config File...", IDC_BTN_LOAD_CFG, col1_x, y, 140, 26);
            add_tooltip(hBtn,
                "Load an AirOS system.cfg file from disk.\n"
                "When loaded, the source IP/credentials are ignored\n"
                "and this file is pushed directly to the destination.");
            HWND hClr = create_button(hwnd, "Clear", IDC_BTN_CLEAR_CFG, col1_x + 145, y, 50, 26);
            add_tooltip(hClr, "Clear the loaded config file and revert to live SSH source.");
        }
        y += 26 + gap;
        g_lbl_cfg_file = create_label(hwnd, "(no file loaded)", col1_x, y, 250, row_h);
        y += row_h + gap;

        /* === Column 2: Destination === */
        int y2 = 10;
        create_label(hwnd, "--- Destination ---", col2_x, y2, 200, row_h);
        y2 += row_h + gap;

        create_label(hwnd, "IP Address:", col2_x, y2 + 2, lbl_w, row_h);
        g_edit_dst_ip = create_edit(hwnd, IDC_DST_IP, col2_edit_x, y2, edit_w, row_h, 0);
        y2 += row_h + gap;

        create_label(hwnd, "Username:", col2_x, y2 + 2, lbl_w, row_h);
        g_edit_dst_user = create_edit(hwnd, IDC_DST_USER, col2_edit_x, y2, edit_w, row_h, 0);
        y2 += row_h + gap;

        create_label(hwnd, "Password:", col2_x, y2 + 2, lbl_w, row_h);
        g_edit_dst_pass = create_edit(hwnd, IDC_DST_PASS, col2_edit_x, y2, edit_w, row_h, ES_PASSWORD);
        y2 += row_h + gap;

        create_label(hwnd, "SSH Port:", col2_x, y2 + 2, lbl_w, row_h);
        g_edit_dst_port = create_edit(hwnd, IDC_DST_PORT, col2_edit_x, y2, 60, row_h, ES_NUMBER);
        SetWindowTextA(g_edit_dst_port, "22");
        y2 += row_h + gap;

        /* === Column 3: AirControl2 === */
        int y3 = 10;
        hLabel = create_label(hwnd, "--- AirControl2 (Fallback) ---", col3_x, y3, 250, row_h);
        add_tooltip(hLabel,
            "Used when the source radio is not reachable (ping fails).\n"
            "AirControl2 stores the last known config backup for each device.\n"
            "If the source is offline, the cloner can pull its config from here instead.");
        y3 += row_h + gap;

        create_label(hwnd, "AC2 Host:", col3_x, y3 + 2, 100, row_h);
        g_edit_ac2_host = create_edit(hwnd, IDC_AC2_HOST, col3_edit_x, y3, edit_w, row_h, 0);
        add_tooltip(g_edit_ac2_host, "AirControl2 server hostname or IP");
        y3 += row_h + gap;

        create_label(hwnd, "AC2 Username:", col3_x, y3 + 2, 100, row_h);
        g_edit_ac2_user = create_edit(hwnd, IDC_AC2_USER, col3_edit_x, y3, edit_w, row_h, 0);
        y3 += row_h + gap;

        create_label(hwnd, "AC2 Password:", col3_x, y3 + 2, 100, row_h);
        g_edit_ac2_pass = create_edit(hwnd, IDC_AC2_PASS, col3_edit_x, y3, edit_w, row_h, ES_PASSWORD);
        y3 += row_h + gap;

        create_label(hwnd, "AC2 Port:", col3_x, y3 + 2, 100, row_h);
        g_edit_ac2_port = create_edit(hwnd, IDC_AC2_PORT, col3_edit_x, y3, 60, row_h, ES_NUMBER);
        SetWindowTextA(g_edit_ac2_port, "9082");
        y3 += row_h + gap;

        /* === Buttons === */
        int max_y = y;
        if (y2 > max_y) max_y = y2;
        if (y3 > max_y) max_y = y3;
        int btn_y = max_y + 10;

        g_btn_clone = create_button(hwnd, "Clone Config", IDC_BTN_CLONE, 10, btn_y, 120, 30);
        create_button(hwnd, "Save Credentials", IDC_BTN_SAVE_CREDS, 140, btn_y, 130, 30);
        create_button(hwnd, "Clear Log", IDC_BTN_CLEAR_LOG, 280, btn_y, 90, 30);

        /* Progress bar (marquee mode) */
        g_progress = CreateWindowExA(0, PROGRESS_CLASSA, NULL,
            WS_CHILD | WS_VISIBLE | PBS_MARQUEE,
            390, btn_y + 5, 240, 20, hwnd, (HMENU)(INT_PTR)IDC_PROGRESS,
            GetModuleHandle(NULL), NULL);
        SendMessageA(g_progress, PBM_SETMARQUEE, FALSE, 0);

        /* === Log area === */
        int log_y = btn_y + 40;
        g_edit_log = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "",
            WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY,
            10, log_y, 790, 250, hwnd, (HMENU)(INT_PTR)IDC_LOG_EDIT,
            GetModuleHandle(NULL), NULL);
        SendMessageA(g_edit_log, WM_SETFONT, (WPARAM)g_font, TRUE);

        /* Load saved credentials into fields */
        load_credentials_to_gui();

        gui_log_append("AirOS Config Cloner ready.");
        gui_log_append("Enter source and destination details, then click Clone Config.");
        gui_log_append("Leave credentials blank to use stored defaults (ubnt/ubnt if none saved).");
        break;
    }

    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case IDC_BTN_CLONE:
            start_clone(false);
            break;
        case IDC_BTN_SAVE_CREDS:
            save_credentials();
            break;
        case IDC_BTN_CLEAR_LOG:
            SetWindowTextA(g_edit_log, "");
            break;
        case IDC_BTN_LOAD_CFG:
            load_config_from_file();
            break;
        case IDC_BTN_CLEAR_CFG:
            if (g_loaded_config) {
                free(g_loaded_config);
                g_loaded_config = NULL;
                g_loaded_config_path[0] = '\0';
                SetWindowTextA(g_lbl_cfg_file, "(no file loaded)");
                gui_log_append("Cleared loaded config file. Will use live SSH source.");
            }
            break;
        }
        break;

    case WM_CLONE_LOG: {
        char *logmsg = (char *)lParam;
        if (logmsg) {
            gui_log_append(logmsg);
            free(logmsg);
        }
        break;
    }

    case WM_CLONE_DONE: {
        CloneResult result = (CloneResult)wParam;
        g_clone_running = false;
        EnableWindow(g_btn_clone, TRUE);
        SendMessageA(g_progress, PBM_SETMARQUEE, FALSE, 0);

        if (result == CLONE_ERR_PING_SRC) {
            char mbuf[256];
            snprintf(mbuf, sizeof(mbuf),
                "Source radio is not reachable.\n\n"
                "Would you like to try AirControl2 for the latest backup config?");
            int answer = MessageBoxA(hwnd, mbuf, "Source Unreachable",
                                     MB_YESNO | MB_ICONQUESTION);
            if (answer == IDYES) {
                start_clone(true);
            } else {
                gui_log_append("Operation cancelled by user.");
            }
        } else if (result == CLONE_OK) {
            MessageBoxA(hwnd, "Config cloned successfully!\nDestination is rebooting.",
                        "Success", MB_OK | MB_ICONINFORMATION);
        } else {
            char mbuf[512];
            snprintf(mbuf, sizeof(mbuf), "Clone failed: %s", clone_result_str(result));
            MessageBoxA(hwnd, mbuf, "Error", MB_OK | MB_ICONERROR);
        }

        if (g_clone_thread) {
            CloseHandle(g_clone_thread);
            g_clone_thread = NULL;
        }
        break;
    }

    case WM_GETMINMAXINFO: {
        MINMAXINFO *mmi = (MINMAXINFO *)lParam;
        mmi->ptMinTrackSize.x = 820;
        mmi->ptMinTrackSize.y = 520;
        break;
    }

    case WM_DESTROY:
        PostQuitMessage(0);
        break;

    default:
        return DefWindowProcA(hwnd, msg, wParam, lParam);
    }
    return 0;
}

/**
 * Main GUI entry point.
 */
int gui_run(HINSTANCE hInstance)
{
    WNDCLASSEXA wc = {0};
    MSG msg;

    /* Init common controls (for progress bar and tooltips) */
    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);

    /* Create font */
    g_font = CreateFontA(16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, "Segoe UI");

    /* Register window class */
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = "AirOSClonerClass";
    wc.hIcon = LoadIcon(NULL, IDI_APPLICATION);
    wc.hIconSm = LoadIcon(NULL, IDI_APPLICATION);

    if (!RegisterClassExA(&wc)) {
        MessageBoxA(NULL, "Window class registration failed.", "Error", MB_OK | MB_ICONERROR);
        return 1;
    }

    /* Create main window */
    g_hwnd = CreateWindowExA(0, "AirOSClonerClass", "AirOS Config Cloner",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 820, 550,
        NULL, NULL, hInstance, NULL);

    if (!g_hwnd) {
        MessageBoxA(NULL, "Window creation failed.", "Error", MB_OK | MB_ICONERROR);
        return 1;
    }

    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);

    /* Message loop */
    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        if (!IsDialogMessageA(g_hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
    }

    if (g_font) DeleteObject(g_font);
    return (int)msg.wParam;
}

/****************************************************************************/
/*                                                                          */
/*   m! - a small, simple text editor                                       */
/*                                                                          */
/*   Derived from metapad by Alexander Davidson.                            */
/*                                                                          */
/*   This program is free software; you can redistribute it and/or modify   */
/*   it under the terms of the GNU General Public License as published by   */
/*   the Free Software Foundation; version 2 of the License.                */
/*                                                                          */
/****************************************************************************/

#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0400

#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>

#include "resource.h"

#ifndef __MINGW32__
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int);
#include "w32crt.h"
#endif

#ifndef CLEARTYPE_QUALITY
#define CLEARTYPE_QUALITY 5
#endif

#define APP_NAME            "m!"
#define MAX_PATH_LEN        1024
#define MAX_FIND            256
#define ID_EDIT_CHILD       100

#define ZOOM_DEFAULT_INDEX  4
static const int g_zoomLevels[] = {50, 67, 80, 90, 100, 110, 125, 150, 175, 200, 250, 300, 400};
#define NUM_ZOOM_LEVELS     ((int)(sizeof(g_zoomLevels) / sizeof(g_zoomLevels[0])))

enum {
    ENC_ANSI = 0,
    ENC_UTF8,
    ENC_UTF16LE,
    ENC_UTF16BE
};

static HINSTANCE  g_hinst = NULL;
static HWND       g_hwnd = NULL;
static HWND       g_edit = NULL;
static HWND       g_dlgFind = NULL;
static HFONT      g_hfont = NULL;
static WNDPROC    g_origEditProc = NULL;

static char       g_filePath[MAX_PATH_LEN];
static char       g_fileName[MAX_PATH_LEN];
static int        g_encoding = ENC_ANSI;
static BOOL       g_unixEndings = FALSE;
static BOOL       g_dirty = FALSE;
static BOOL       g_loading = FALSE;
static BOOL       g_wordWrap = FALSE;

static int        g_zoomIndex = ZOOM_DEFAULT_INDEX;
static int        g_wheelAccum = 0;

static char       g_findText[MAX_FIND];
static char       g_replaceText[MAX_FIND];
static BOOL       g_searchDown = TRUE;
static BOOL       g_matchCase = FALSE;
static BOOL       g_wholeWord = FALSE;
static FINDREPLACE g_fr;
static UINT       g_findReplaceMsg = 0;

static LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
static LRESULT CALLBACK EditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

/* ------------------------------------------------------------------------- */
/* Small helpers                                                             */
/* ------------------------------------------------------------------------- */

static void ShowLastError(void)
{
    LPSTR lpMsg = NULL;

    FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM,
                   NULL, GetLastError(), MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                   (LPSTR)&lpMsg, 0, NULL);

    MessageBoxA(g_hwnd, lpMsg ? lpMsg : "An unknown error occurred.", APP_NAME,
                MB_OK | MB_ICONERROR);

    if (lpMsg)
        LocalFree(lpMsg);
}

static void SetCurrentPath(LPCSTR path)
{
    int len = lstrlenA(path);
    int i;

    lstrcpynA(g_filePath, path, MAX_PATH_LEN);
    g_fileName[0] = '\0';

    for (i = len - 1; i >= 0; --i) {
        if (path[i] == '\\' || path[i] == '/') {
            lstrcpynA(g_fileName, path + i + 1, MAX_PATH_LEN);
            break;
        }
    }
    if (g_fileName[0] == '\0')
        lstrcpynA(g_fileName, path, MAX_PATH_LEN);
}

static void UpdateTitle(void)
{
    char title[MAX_PATH_LEN + 64];
    LPCSTR name = g_fileName[0] ? g_fileName : "Untitled";

    wsprintfA(title, "%s%s - %s", g_dirty ? "*" : "", name, APP_NAME);
    SetWindowTextA(g_hwnd, title);
}

static char *GetEditText(void)
{
    int len = GetWindowTextLengthA(g_edit);
    char *buf = (char *)GlobalAlloc(GPTR, (DWORD)len + 1);

    if (buf)
        GetWindowTextA(g_edit, buf, len + 1);
    return buf;
}

static BOOL WriteAll(HANDLE hFile, LPCVOID data, DWORD len)
{
    DWORD written = 0;

    if (len == 0)
        return TRUE;
    if (!WriteFile(hFile, data, len, &written, NULL) || written != len) {
        if (GetLastError() == 0)
            SetLastError(ERROR_WRITE_FAULT);
        return FALSE;
    }
    return TRUE;
}

/* ------------------------------------------------------------------------- */
/* Font and zoom                                                             */
/* ------------------------------------------------------------------------- */

static void ApplyEditorFont(void)
{
    LOGFONT lf;
    HFONT hNew;
    HDC hdc;
    int dpiY;
    UINT tab = 16;

    hdc = GetDC(NULL);
    dpiY = GetDeviceCaps(hdc, LOGPIXELSY);
    ReleaseDC(NULL, hdc);

    ZeroMemory(&lf, sizeof(lf));
    lf.lfHeight = -MulDiv(12, dpiY, 72);
    lf.lfHeight = MulDiv(lf.lfHeight, g_zoomLevels[g_zoomIndex], 100);
    if (lf.lfHeight == 0)
        lf.lfHeight = -1;
    lf.lfWeight = FW_NORMAL;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = CLEARTYPE_QUALITY;
    lf.lfPitchAndFamily = VARIABLE_PITCH | FF_SWISS;
    lstrcpynA(lf.lfFaceName, "Comic Sans MS", LF_FACESIZE);

    hNew = CreateFontIndirectA(&lf);
    if (!hNew)
        return;

    if (g_hfont)
        DeleteObject(g_hfont);
    g_hfont = hNew;

    SendMessageA(g_edit, WM_SETFONT, (WPARAM)g_hfont, TRUE);
    SendMessageA(g_edit, EM_SETTABSTOPS, 1, (LPARAM)&tab);
}

static void ZoomStep(int delta)
{
    int newIndex = g_zoomIndex + delta;

    if (newIndex < 0)
        newIndex = 0;
    if (newIndex >= NUM_ZOOM_LEVELS)
        newIndex = NUM_ZOOM_LEVELS - 1;
    if (newIndex == g_zoomIndex)
        return;

    g_zoomIndex = newIndex;
    ApplyEditorFont();
    InvalidateRect(g_edit, NULL, TRUE);
}

static void ResetZoom(void)
{
    if (g_zoomIndex == ZOOM_DEFAULT_INDEX)
        return;
    g_zoomIndex = ZOOM_DEFAULT_INDEX;
    ApplyEditorFont();
    InvalidateRect(g_edit, NULL, TRUE);
}

static void HandleZoomWheel(WPARAM wParam)
{
    short delta = (short)HIWORD(wParam);

    if (delta == 0)
        return;
    if ((g_wheelAccum > 0 && delta < 0) || (g_wheelAccum < 0 && delta > 0))
        g_wheelAccum = 0;
    g_wheelAccum += delta;

    while (g_wheelAccum >= WHEEL_DELTA) {
        g_wheelAccum -= WHEEL_DELTA;
        SendMessageA(g_hwnd, WM_COMMAND, MAKEWPARAM(ID_VIEW_ZOOM_IN, 0), 0);
    }
    while (g_wheelAccum <= -WHEEL_DELTA) {
        g_wheelAccum += WHEEL_DELTA;
        SendMessageA(g_hwnd, WM_COMMAND, MAKEWPARAM(ID_VIEW_ZOOM_OUT, 0), 0);
    }
}

/* ------------------------------------------------------------------------- */
/* File loading and saving                                                   */
/* ------------------------------------------------------------------------- */

static BOOL LoadFile(LPCSTR path)
{
    HANDLE hFile;
    DWORD size, read = 0;
    DWORD offset = 0;
    DWORD textLen = 0;
    BYTE *raw = NULL;
    char *text = NULL;
    char *out = NULL;
    BOOL textOwned = FALSE;
    int enc = ENC_ANSI;
    DWORD i, j;
    DWORD loneCR = 0, loneLF = 0, crlf = 0;
    BOOL unixEndings = FALSE;
    DWORD outLen = 0;
    BOOL hasNul = FALSE;

    hFile = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                        NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) {
        ShowLastError();
        return FALSE;
    }

    size = GetFileSize(hFile, NULL);
    if (size == INVALID_FILE_SIZE) {
        CloseHandle(hFile);
        ShowLastError();
        return FALSE;
    }

    raw = (BYTE *)GlobalAlloc(GPTR, size + 4);
    if (!raw) {
        CloseHandle(hFile);
        MessageBoxA(g_hwnd, "Not enough memory to open this file.", APP_NAME, MB_OK | MB_ICONERROR);
        return FALSE;
    }

    if (size > 0 && (!ReadFile(hFile, raw, size, &read, NULL) || read != size)) {
        ShowLastError();
        CloseHandle(hFile);
        GlobalFree(raw);
        return FALSE;
    }
    CloseHandle(hFile);

    if (size >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) {
        enc = ENC_UTF8;
        offset = 3;
    }
    else if (size >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) {
        enc = ENC_UTF16LE;
        offset = 2;
    }
    else if (size >= 2 && raw[0] == 0xFE && raw[1] == 0xFF) {
        enc = ENC_UTF16BE;
        offset = 2;
    }

    textLen = size - offset;
    raw[size] = 0;
    raw[size + 1] = 0;

    if (enc == ENC_UTF16LE || enc == ENC_UTF16BE) {
        int wlen = (int)(textLen / 2);
        int n;

        if (enc == ENC_UTF16BE) {
            for (i = 0; i < (DWORD)wlen; ++i) {
                BYTE tmp = raw[offset + i * 2];
                raw[offset + i * 2] = raw[offset + i * 2 + 1];
                raw[offset + i * 2 + 1] = tmp;
            }
        }

        text = (char *)GlobalAlloc(GPTR, 2);
        if (!text) {
            GlobalFree(raw);
            MessageBoxA(g_hwnd, "Not enough memory to open this file.", APP_NAME, MB_OK | MB_ICONERROR);
            return FALSE;
        }
        textOwned = TRUE;

        if (wlen > 0) {
            n = WideCharToMultiByte(CP_ACP, 0, (LPCWSTR)(raw + offset), wlen, NULL, 0, NULL, NULL);
            GlobalFree(text);
            text = (char *)GlobalAlloc(GPTR, (DWORD)n + 2);
            if (!text) {
                GlobalFree(raw);
                MessageBoxA(g_hwnd, "Not enough memory to open this file.", APP_NAME, MB_OK | MB_ICONERROR);
                return FALSE;
            }
            WideCharToMultiByte(CP_ACP, 0, (LPCWSTR)(raw + offset), wlen, text, n, NULL, NULL);
            textLen = (DWORD)n;
        }
        else {
            textLen = 0;
        }
        GlobalFree(raw);
        raw = NULL;
    }
    else {
        text = (char *)(raw + offset);
        text[textLen] = '\0';
        textOwned = FALSE;

        for (i = 0; i < textLen; ++i) {
            if (text[i] == '\0') {
                hasNul = TRUE;
                break;
            }
        }
        if (hasNul) {
            if (MessageBoxA(g_hwnd,
                            "This file does not appear to be a text file.\n"
                            "Load it anyway and replace null characters with spaces?",
                            APP_NAME, MB_YESNO | MB_ICONQUESTION) != IDYES) {
                GlobalFree(raw);
                return FALSE;
            }
            for (i = 0; i < textLen; ++i) {
                if (text[i] == '\0')
                    text[i] = ' ';
            }
        }
    }

    for (i = 0; i < textLen; ++i) {
        if (text[i] == '\r') {
            if (i + 1 < textLen && text[i + 1] == '\n') {
                ++crlf;
                ++i;
            }
            else {
                ++loneCR;
            }
        }
        else if (text[i] == '\n') {
            ++loneLF;
        }
    }

    unixEndings = (loneLF > (crlf + loneCR));
    outLen = textLen + loneCR + loneLF;

    if (loneCR == 0 && loneLF == 0) {
        out = text;
    }
    else {
        out = (char *)GlobalAlloc(GPTR, outLen + 1);
        if (!out) {
            if (raw)
                GlobalFree(raw);
            else if (textOwned)
                GlobalFree(text);
            MessageBoxA(g_hwnd, "Not enough memory to open this file.", APP_NAME, MB_OK | MB_ICONERROR);
            return FALSE;
        }
        j = 0;
        for (i = 0; i < textLen; ++i) {
            if (text[i] == '\r') {
                out[j++] = '\r';
                out[j++] = '\n';
                if (i + 1 < textLen && text[i + 1] == '\n')
                    ++i;
            }
            else if (text[i] == '\n') {
                out[j++] = '\r';
                out[j++] = '\n';
            }
            else {
                out[j++] = text[i];
            }
        }
        out[j] = '\0';
    }

    g_loading = TRUE;
    SetWindowTextA(g_edit, out);
    g_loading = FALSE;

    if (out != text) {
        if (raw)
            GlobalFree(raw);
        else if (textOwned)
            GlobalFree(text);
        GlobalFree(out);
    }
    else {
        if (raw)
            GlobalFree(raw);
        else if (textOwned)
            GlobalFree(text);
    }

    g_encoding = enc;
    g_unixEndings = unixEndings;
    SetCurrentPath(path);
    g_dirty = FALSE;

    SendMessageA(g_edit, EM_EMPTYUNDOBUFFER, 0, 0);
    SendMessageA(g_edit, EM_SETMODIFY, FALSE, 0);
    SendMessageA(g_edit, EM_SETSEL, 0, 0);
    SendMessageA(g_edit, EM_SCROLLCARET, 0, 0);
    UpdateTitle();
    return TRUE;
}

static BOOL SaveFile(LPCSTR path)
{
    int len = GetWindowTextLengthA(g_edit);
    char *text;
    HANDLE hFile;
    BOOL ok = TRUE;

    text = (char *)GlobalAlloc(GPTR, (DWORD)len + 2);
    if (!text)
        return FALSE;
    GetWindowTextA(g_edit, text, len + 1);

    if (g_unixEndings) {
        int i = 0, j = 0;

        while (text[i] != '\0') {
            if (text[i] == '\r' && text[i + 1] == '\n') {
                ++i;
                continue;
            }
            text[j++] = text[i++];
        }
        text[j] = '\0';
        len = j;
    }

    hFile = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) {
        GlobalFree(text);
        ShowLastError();
        return FALSE;
    }

    if (g_encoding == ENC_UTF16LE || g_encoding == ENC_UTF16BE) {
        int wlen = MultiByteToWideChar(CP_ACP, 0, text, len, NULL, 0);
        WCHAR *wbuf = (WCHAR *)GlobalAlloc(GPTR, ((DWORD)wlen + 1) * sizeof(WCHAR));
        static const BYTE bomLE[2] = {0xFF, 0xFE};
        static const BYTE bomBE[2] = {0xFE, 0xFF};

        if (!wbuf) {
            CloseHandle(hFile);
            GlobalFree(text);
            return FALSE;
        }
        if (wlen > 0)
            MultiByteToWideChar(CP_ACP, 0, text, len, wbuf, wlen);

        if (g_encoding == ENC_UTF16BE) {
            int i;
            for (i = 0; i < wlen; ++i)
                wbuf[i] = (WCHAR)((wbuf[i] >> 8) | (wbuf[i] << 8));
            ok = WriteAll(hFile, bomBE, 2);
        }
        else {
            ok = WriteAll(hFile, bomLE, 2);
        }
        if (ok)
            ok = WriteAll(hFile, wbuf, (DWORD)wlen * 2);
        GlobalFree(wbuf);
    }
    else {
        if (g_encoding == ENC_UTF8) {
            static const BYTE bom8[3] = {0xEF, 0xBB, 0xBF};
            ok = WriteAll(hFile, bom8, 3);
        }
        if (ok)
            ok = WriteAll(hFile, text, (DWORD)len);
    }

    CloseHandle(hFile);
    GlobalFree(text);

    if (!ok)
        ShowLastError();
    return ok;
}

static BOOL SaveFileAs(void);

static BOOL SaveCurrentFile(void)
{
    DWORD attr;

    if (g_filePath[0] == '\0')
        return SaveFileAs();

    attr = GetFileAttributesA(g_filePath);
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_READONLY)) {
        if (MessageBoxA(g_hwnd, "This file is read-only. Save to a different file?",
                        APP_NAME, MB_YESNO | MB_ICONQUESTION) == IDYES)
            return SaveFileAs();
        return FALSE;
    }

    if (!SaveFile(g_filePath))
        return FALSE;

    g_dirty = FALSE;
    UpdateTitle();
    return TRUE;
}

static BOOL SaveFileAs(void)
{
    char path[MAX_PATH_LEN];
    OPENFILENAMEA ofn;

    path[0] = '\0';
    if (g_fileName[0])
        lstrcpynA(path, g_fileName, MAX_PATH_LEN);

    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = "Text Documents (*.txt)\0*.txt\0All Files (*.*)\0*.*\0";
    ofn.nFilterIndex = 1;
    ofn.lpstrFile = path;
    ofn.nMaxFile = sizeof(path);
    ofn.lpstrDefExt = "txt";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;

    if (!GetSaveFileNameA(&ofn))
        return FALSE;

    if (!SaveFile(path))
        return FALSE;

    SetCurrentPath(path);
    g_dirty = FALSE;
    UpdateTitle();
    return TRUE;
}

static BOOL SaveIfDirty(void)
{
    char msg[MAX_PATH_LEN + 64];
    int result;

    if (!g_dirty)
        return TRUE;

    wsprintfA(msg, "Save changes to %s?", g_fileName[0] ? g_fileName : "Untitled");
    result = MessageBoxA(g_hwnd, msg, APP_NAME, MB_YESNOCANCEL | MB_ICONWARNING);
    if (result == IDCANCEL)
        return FALSE;
    if (result == IDYES)
        return SaveCurrentFile();
    return TRUE;
}

static void NewFile(void)
{
    g_loading = TRUE;
    SetWindowTextA(g_edit, "");
    g_loading = FALSE;

    g_filePath[0] = '\0';
    g_fileName[0] = '\0';
    g_encoding = ENC_ANSI;
    g_unixEndings = FALSE;
    g_dirty = FALSE;

    SendMessageA(g_edit, EM_EMPTYUNDOBUFFER, 0, 0);
    SendMessageA(g_edit, EM_SETMODIFY, FALSE, 0);
    UpdateTitle();
    SetFocus(g_edit);
}

static void OpenFileDialog(void)
{
    char path[MAX_PATH_LEN];
    OPENFILENAMEA ofn;

    if (!SaveIfDirty())
        return;

    path[0] = '\0';
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = "Text Documents (*.txt)\0*.txt\0All Files (*.*)\0*.*\0";
    ofn.nFilterIndex = 1;
    ofn.lpstrFile = path;
    ofn.nMaxFile = sizeof(path);
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;

    if (GetOpenFileNameA(&ofn))
        LoadFile(path);
}

/* ------------------------------------------------------------------------- */
/* Find and replace                                                          */
/* ------------------------------------------------------------------------- */

static unsigned char LowerChar(unsigned char c)
{
    if (c >= 'A' && c <= 'Z')
        return (unsigned char)(c + ('a' - 'A'));
    return c;
}

static BOOL IsWordChar(char c)
{
    unsigned char u = (unsigned char)c;
    return IsCharAlphaNumericA(c) || u == '_';
}

static BOOL MatchAt(LPCSTR text, int textLen, int pos, LPCSTR needle, int needleLen,
                    BOOL matchCase, BOOL wholeWord)
{
    int k;

    if (pos < 0 || needleLen <= 0 || pos + needleLen > textLen)
        return FALSE;

    for (k = 0; k < needleLen; ++k) {
        unsigned char a = (unsigned char)text[pos + k];
        unsigned char b = (unsigned char)needle[k];
        if (!matchCase) {
            a = LowerChar(a);
            b = LowerChar(b);
        }
        if (a != b)
            return FALSE;
    }

    if (wholeWord) {
        if (pos > 0 && IsWordChar(text[pos - 1]))
            return FALSE;
        if (pos + needleLen < textLen && IsWordChar(text[pos + needleLen]))
            return FALSE;
    }
    return TRUE;
}

static int FindInText(LPCSTR text, int textLen, LPCSTR needle, int needleLen,
                      int start, BOOL forward, BOOL matchCase, BOOL wholeWord, BOOL wrap)
{
    int i;

    if (needleLen <= 0 || textLen < needleLen)
        return -1;

    if (forward) {
        if (start < 0)
            start = 0;
        for (i = start; i <= textLen - needleLen; ++i) {
            if (MatchAt(text, textLen, i, needle, needleLen, matchCase, wholeWord))
                return i;
        }
        if (wrap) {
            for (i = 0; i < start && i <= textLen - needleLen; ++i) {
                if (MatchAt(text, textLen, i, needle, needleLen, matchCase, wholeWord))
                    return i;
            }
        }
    }
    else {
        if (start > textLen - needleLen)
            start = textLen - needleLen;
        for (i = start; i >= 0; --i) {
            if (MatchAt(text, textLen, i, needle, needleLen, matchCase, wholeWord))
                return i;
        }
        if (wrap) {
            for (i = textLen - needleLen; i > start; --i) {
                if (MatchAt(text, textLen, i, needle, needleLen, matchCase, wholeWord))
                    return i;
            }
        }
    }
    return -1;
}

static BOOL DoFindNext(BOOL down, BOOL matchCase, BOOL wholeWord, BOOL wrap, BOOL showMessage)
{
    char *text;
    int textLen, needleLen, start, pos;
    DWORD selStart = 0, selEnd = 0;

    if (g_findText[0] == '\0')
        return FALSE;

    text = GetEditText();
    if (!text)
        return FALSE;
    textLen = lstrlenA(text);
    needleLen = lstrlenA(g_findText);

    SendMessageA(g_edit, EM_GETSEL, (WPARAM)&selStart, (LPARAM)&selEnd);

    if (down) {
        start = (selStart != selEnd) ? (int)selEnd : (int)selStart;
    }
    else {
        start = (selStart != selEnd) ? (int)selStart - 1 : (int)selStart - 1;
    }

    pos = FindInText(text, textLen, g_findText, needleLen, start, down, matchCase, wholeWord, wrap);
    GlobalFree(text);

    if (pos >= 0) {
        SendMessageA(g_edit, EM_SETSEL, pos, pos + needleLen);
        SendMessageA(g_edit, EM_SCROLLCARET, 0, 0);
        return TRUE;
    }

    if (showMessage)
        MessageBoxA(g_dlgFind ? g_dlgFind : g_hwnd, "Search string not found.", APP_NAME,
                    MB_OK | MB_ICONINFORMATION);
    return FALSE;
}

static BOOL SelectionMatchesFind(BOOL matchCase)
{
    DWORD selStart = 0, selEnd = 0;
    char *text;
    int len;

    SendMessageA(g_edit, EM_GETSEL, (WPARAM)&selStart, (LPARAM)&selEnd);
    if (selEnd <= selStart)
        return FALSE;

    len = lstrlenA(g_findText);
    if ((int)(selEnd - selStart) != len)
        return FALSE;

    text = GetEditText();
    if (!text)
        return FALSE;

    if (selEnd <= (DWORD)lstrlenA(text)) {
        BOOL match = MatchAt(text, (int)selEnd, (int)selStart, g_findText, len, matchCase, FALSE);
        GlobalFree(text);
        return match;
    }
    GlobalFree(text);
    return FALSE;
}

static void DoReplace(BOOL matchCase, BOOL wholeWord, BOOL down)
{
    if (SelectionMatchesFind(matchCase)) {
        SendMessageA(g_edit, EM_REPLACESEL, TRUE, (LPARAM)g_replaceText);
    }
    DoFindNext(down, matchCase, wholeWord, TRUE, TRUE);
    SetFocus(g_edit);
}

static void DoReplaceAll(BOOL matchCase, BOOL wholeWord)
{
    int count = 0;
    char msg[64];

    SendMessageA(g_edit, EM_SETSEL, 0, 0);
    while (DoFindNext(TRUE, matchCase, wholeWord, FALSE, FALSE)) {
        SendMessageA(g_edit, EM_REPLACESEL, TRUE, (LPARAM)g_replaceText);
        ++count;
        if (count > 1000000)
            break;
    }

    wsprintfA(msg, "Replaced %d item(s).", count);
    MessageBoxA(g_dlgFind ? g_dlgFind : g_hwnd, msg, APP_NAME, MB_OK | MB_ICONINFORMATION);
    SetFocus(g_edit);
}

static void StartFind(BOOL replace)
{
    if (g_dlgFind) {
        SetFocus(g_dlgFind);
        return;
    }

    ZeroMemory(&g_fr, sizeof(g_fr));
    g_fr.lStructSize = sizeof(g_fr);
    g_fr.hwndOwner = g_hwnd;
    g_fr.lpstrFindWhat = g_findText;
    g_fr.wFindWhatLen = sizeof(g_findText);
    g_fr.lpstrReplaceWith = g_replaceText;
    g_fr.wReplaceWithLen = sizeof(g_replaceText);
    g_fr.Flags = g_searchDown ? FR_DOWN : 0;
    if (g_matchCase)
        g_fr.Flags |= FR_MATCHCASE;
    if (g_wholeWord)
        g_fr.Flags |= FR_WHOLEWORD;

    if (replace)
        g_dlgFind = ReplaceTextA(&g_fr);
    else
        g_dlgFind = FindTextA(&g_fr);
}

/* ------------------------------------------------------------------------- */
/* Edit control subclass                                                     */
/* ------------------------------------------------------------------------- */

static void DeletePreviousWord(HWND hwnd)
{
    DWORD selStart = 0, selEnd = 0;
    int caret, line, lineStart, lineLen, pos, i, copied;
    char *buf;

    SendMessageA(hwnd, EM_GETSEL, (WPARAM)&selStart, (LPARAM)&selEnd);
    if (selStart != selEnd) {
        SendMessageA(hwnd, EM_REPLACESEL, TRUE, (LPARAM)"");
        return;
    }

    caret = (int)selEnd;
    if (caret <= 0)
        return;

    line = (int)SendMessageA(hwnd, EM_LINEFROMCHAR, (WPARAM)caret, 0);
    lineStart = (int)SendMessageA(hwnd, EM_LINEINDEX, (WPARAM)line, 0);
    if (lineStart < 0)
        lineStart = 0;

    pos = caret - lineStart;
    if (pos <= 0) {
        int start = (caret >= 2) ? caret - 2 : 0;
        SendMessageA(hwnd, EM_SETSEL, (WPARAM)start, (LPARAM)caret);
        SendMessageA(hwnd, EM_REPLACESEL, TRUE, (LPARAM)"");
        return;
    }

    lineLen = (int)SendMessageA(hwnd, EM_LINELENGTH, (WPARAM)caret, 0);
    if (lineLen <= 0)
        return;

    buf = (char *)GlobalAlloc(GPTR, (DWORD)lineLen + 2);
    if (!buf)
        return;

    *((LPWORD)buf) = (WORD)(lineLen + 1);
    copied = (int)SendMessageA(hwnd, EM_GETLINE, (WPARAM)line, (LPARAM)buf);
    if (copied < 0)
        copied = 0;
    if (copied > lineLen)
        copied = lineLen;
    buf[copied] = '\0';
    if (pos > copied)
        pos = copied;

    i = pos;
    while (i > 0 && (buf[i - 1] == ' ' || buf[i - 1] == '\t'))
        --i;
    while (i > 0 && buf[i - 1] != ' ' && buf[i - 1] != '\t')
        --i;

    GlobalFree((HGLOBAL)buf);

    if (i == pos)
        return;

    SendMessageA(hwnd, EM_SETSEL, (WPARAM)(lineStart + i), (LPARAM)(lineStart + pos));
    SendMessageA(hwnd, EM_REPLACESEL, TRUE, (LPARAM)"");
}

static LRESULT CALLBACK EditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg) {
    case WM_MOUSEWHEEL:
        if (LOWORD(wParam) & MK_CONTROL) {
            HandleZoomWheel(wParam);
            return 0;
        }
        break;

    case WM_KEYDOWN:
        if (GetKeyState(VK_CONTROL) & 0x8000) {
            if (wParam == VK_BACK) {
                DeletePreviousWord(hwnd);
                return 0;
            }
            if (wParam == VK_OEM_PLUS || wParam == VK_ADD) {
                SendMessageA(g_hwnd, WM_COMMAND, MAKEWPARAM(ID_VIEW_ZOOM_IN, 0), 0);
                return 0;
            }
            if (wParam == VK_OEM_MINUS || wParam == VK_SUBTRACT) {
                SendMessageA(g_hwnd, WM_COMMAND, MAKEWPARAM(ID_VIEW_ZOOM_OUT, 0), 0);
                return 0;
            }
            if (wParam == '0' || wParam == VK_NUMPAD0) {
                SendMessageA(g_hwnd, WM_COMMAND, MAKEWPARAM(ID_VIEW_ZOOM_RESET, 0), 0);
                return 0;
            }
        }
        break;

    case WM_CHAR:
        if (wParam == 0x7F)
            return 0;
        if (wParam == '\b' && (GetKeyState(VK_CONTROL) & 0x8000))
            return 0;
        break;

    case WM_RBUTTONUP: {
        HMENU hMenu = LoadMenuA(g_hinst, MAKEINTRESOURCEA(IDR_POPUP));
        if (hMenu) {
            HMENU hSub = GetSubMenu(hMenu, 0);
            POINT pt;
            DWORD selStart = 0, selEnd = 0;
            BOOL hasSel;
            int id;

            SendMessageA(g_edit, EM_GETSEL, (WPARAM)&selStart, (LPARAM)&selEnd);
            hasSel = (selStart != selEnd);

            EnableMenuItem(hSub, ID_EDIT_CUT, MF_BYCOMMAND | (hasSel ? MF_ENABLED : MF_GRAYED));
            EnableMenuItem(hSub, ID_EDIT_COPY, MF_BYCOMMAND | (hasSel ? MF_ENABLED : MF_GRAYED));
            EnableMenuItem(hSub, ID_EDIT_DELETE, MF_BYCOMMAND | (hasSel ? MF_ENABLED : MF_GRAYED));
            EnableMenuItem(hSub, ID_EDIT_PASTE, MF_BYCOMMAND |
                           (IsClipboardFormatAvailable(CF_TEXT) ? MF_ENABLED : MF_GRAYED));
            EnableMenuItem(hSub, ID_EDIT_UNDO, MF_BYCOMMAND |
                           (SendMessageA(g_edit, EM_CANUNDO, 0, 0) ? MF_ENABLED : MF_GRAYED));

            GetCursorPos(&pt);
            id = TrackPopupMenuEx(hSub, TPM_RETURNCMD | TPM_TOPALIGN | TPM_LEFTALIGN | TPM_RIGHTBUTTON,
                                  pt.x, pt.y, g_hwnd, NULL);
            DestroyMenu(hMenu);
            if (id)
                SendMessageA(g_hwnd, WM_COMMAND, MAKEWPARAM(id, 0), 0);
        }
        return 0;
    }
    }

    return CallWindowProcA(g_origEditProc, hwnd, msg, wParam, lParam);
}

/* ------------------------------------------------------------------------- */
/* Main window                                                               */
/* ------------------------------------------------------------------------- */

static void UpdateEditMenu(HMENU hMenu)
{
    DWORD selStart = 0, selEnd = 0;
    BOOL hasSel;

    if (!hMenu)
        return;

    SendMessageA(g_edit, EM_GETSEL, (WPARAM)&selStart, (LPARAM)&selEnd);
    hasSel = (selStart != selEnd);

    EnableMenuItem(hMenu, ID_EDIT_CUT, MF_BYCOMMAND | (hasSel ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(hMenu, ID_EDIT_COPY, MF_BYCOMMAND | (hasSel ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(hMenu, ID_EDIT_DELETE, MF_BYCOMMAND | (hasSel ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(hMenu, ID_EDIT_PASTE, MF_BYCOMMAND |
                   (IsClipboardFormatAvailable(CF_TEXT) ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(hMenu, ID_EDIT_UNDO, MF_BYCOMMAND |
                   (SendMessageA(g_edit, EM_CANUNDO, 0, 0) ? MF_ENABLED : MF_GRAYED));
}

static void ApplyWordWrap(void)
{
    DWORD style = (DWORD)GetWindowLongA(g_edit, GWL_STYLE);

    if (g_wordWrap)
        style &= ~(WS_HSCROLL | ES_AUTOHSCROLL);
    else
        style |= (WS_HSCROLL | ES_AUTOHSCROLL);

    SetWindowLongA(g_edit, GWL_STYLE, style);
    SetWindowPos(g_edit, NULL, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
}

static void ShowAbout(void)
{
    MessageBoxA(g_hwnd,
                "m!\n\n"
                "A simple, lightweight text editor.\n\n"
                "Some code based on metapad by Alexander Davidson.\n"
                "Licensed under the GNU General Public License v2.",
                "About m!", MB_OK | MB_ICONINFORMATION);
}

static LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (msg == g_findReplaceMsg && msg != 0) {
        LPFINDREPLACE lpfr = (LPFINDREPLACE)lParam;

        if (lpfr->Flags & FR_DIALOGTERM) {
            g_dlgFind = NULL;
            return 0;
        }

        lstrcpynA(g_findText, lpfr->lpstrFindWhat, MAX_FIND);
        if (lpfr->lpstrReplaceWith)
            lstrcpynA(g_replaceText, lpfr->lpstrReplaceWith, MAX_FIND);

        g_searchDown = (lpfr->Flags & FR_DOWN) != 0;
        g_matchCase = (lpfr->Flags & FR_MATCHCASE) != 0;
        g_wholeWord = (lpfr->Flags & FR_WHOLEWORD) != 0;

        if (lpfr->Flags & FR_FINDNEXT) {
            DoFindNext(g_searchDown, g_matchCase, g_wholeWord, TRUE, TRUE);
        }
        else if (lpfr->Flags & FR_REPLACE) {
            DoReplace(g_matchCase, g_wholeWord, g_searchDown);
        }
        else if (lpfr->Flags & FR_REPLACEALL) {
            DoReplaceAll(g_matchCase, g_wholeWord);
        }
        return 0;
    }

    switch (msg) {
    case WM_CREATE: {
        DWORD style = WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE |
                      ES_AUTOVSCROLL | ES_NOHIDESEL | WS_HSCROLL | ES_AUTOHSCROLL;

        g_edit = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "",
                                 style, 0, 0, 0, 0, hwnd,
                                 (HMENU)ID_EDIT_CHILD, g_hinst, NULL);
        if (!g_edit)
            return -1;

        SendMessageA(g_edit, EM_SETLIMITTEXT, 0, 0);
        g_origEditProc = (WNDPROC)SetWindowLongA(g_edit, GWL_WNDPROC, (LONG)EditProc);
        ApplyEditorFont();
        return 0;
    }

    case WM_SIZE:
        if (g_edit) {
            RECT rc;
            GetClientRect(hwnd, &rc);
            MoveWindow(g_edit, 0, 0, rc.right, rc.bottom, TRUE);
        }
        return 0;

    case WM_SETFOCUS:
        if (g_edit)
            SetFocus(g_edit);
        return 0;

    case WM_DROPFILES: {
        char path[MAX_PATH_LEN];
        HDROP hDrop = (HDROP)wParam;

        if (SaveIfDirty()) {
            path[0] = '\0';
            DragQueryFileA(hDrop, 0, path, MAX_PATH_LEN);
            if (path[0])
                LoadFile(path);
        }
        DragFinish(hDrop);
        return 0;
    }

    case WM_CLOSE:
        if (SaveIfDirty())
            DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        if (g_hfont) {
            DeleteObject(g_hfont);
            g_hfont = NULL;
        }
        PostQuitMessage(0);
        return 0;

    case WM_INITMENUPOPUP: {
        HMENU hMenu = (HMENU)wParam;
        HMENU hEditMenu = GetSubMenu(GetMenu(hwnd), 1);
        if (hMenu == hEditMenu)
            UpdateEditMenu(hMenu);
        CheckMenuItem(GetMenu(hwnd), ID_VIEW_WORDWRAP,
                      MF_BYCOMMAND | (g_wordWrap ? MF_CHECKED : MF_UNCHECKED));
        return 0;
    }

    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case ID_EDIT_CHILD:
            if (HIWORD(wParam) == EN_CHANGE && !g_loading && !g_dirty) {
                g_dirty = TRUE;
                UpdateTitle();
            }
            else if (HIWORD(wParam) == EN_ERRSPACE || HIWORD(wParam) == EN_MAXTEXT) {
                MessageBoxA(hwnd, "Not enough memory to complete this operation.", APP_NAME,
                            MB_OK | MB_ICONEXCLAMATION);
            }
            return 0;

        case ID_FILE_NEW:
            if (SaveIfDirty())
                NewFile();
            return 0;

        case ID_FILE_OPEN:
            OpenFileDialog();
            return 0;

        case ID_FILE_SAVE:
            SaveCurrentFile();
            return 0;

        case ID_FILE_SAVEAS:
            SaveFileAs();
            return 0;

        case ID_FILE_EXIT:
            PostMessageA(hwnd, WM_CLOSE, 0, 0);
            return 0;

        case ID_EDIT_UNDO:
            SendMessageA(g_edit, EM_UNDO, 0, 0);
            return 0;

        case ID_EDIT_CUT:
            SendMessageA(g_edit, WM_CUT, 0, 0);
            return 0;

        case ID_EDIT_COPY:
            SendMessageA(g_edit, WM_COPY, 0, 0);
            return 0;

        case ID_EDIT_PASTE:
            SendMessageA(g_edit, WM_PASTE, 0, 0);
            return 0;

        case ID_EDIT_DELETE:
            SendMessageA(g_edit, WM_CLEAR, 0, 0);
            return 0;

        case ID_EDIT_SELECTALL:
            SendMessageA(g_edit, EM_SETSEL, 0, -1);
            return 0;

        case ID_EDIT_FIND:
            StartFind(FALSE);
            return 0;

        case ID_EDIT_REPLACE:
            StartFind(TRUE);
            return 0;

        case ID_EDIT_FINDNEXT:
            if (g_findText[0] == '\0')
                StartFind(FALSE);
            else
                DoFindNext(TRUE, g_matchCase, g_wholeWord, TRUE, TRUE);
            return 0;

        case ID_EDIT_FINDPREV:
            if (g_findText[0] == '\0')
                StartFind(FALSE);
            else
                DoFindNext(FALSE, g_matchCase, g_wholeWord, TRUE, TRUE);
            return 0;

        case ID_VIEW_WORDWRAP:
            g_wordWrap = !g_wordWrap;
            ApplyWordWrap();
            CheckMenuItem(GetMenu(hwnd), ID_VIEW_WORDWRAP,
                          MF_BYCOMMAND | (g_wordWrap ? MF_CHECKED : MF_UNCHECKED));
            return 0;

        case ID_VIEW_ZOOM_IN:
            ZoomStep(1);
            return 0;

        case ID_VIEW_ZOOM_OUT:
            ZoomStep(-1);
            return 0;

        case ID_VIEW_ZOOM_RESET:
            ResetZoom();
            return 0;

        case ID_HELP_ABOUT:
            ShowAbout();
            return 0;
        }
        break;
    }

    return DefWindowProcA(hwnd, msg, wParam, lParam);
}

/* ------------------------------------------------------------------------- */
/* Program entry point                                                       */
/* ------------------------------------------------------------------------- */

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow)
{
    WNDCLASSA wc;
    MSG msg;
    HACCEL hAccel;
    int width = 820, height = 620;
    int x, y;

    (void)hPrevInstance;

    g_hinst = hInstance;

    ZeroMemory(&wc, sizeof(wc));
    wc.style = 0;
    wc.lpfnWndProc = MainWndProc;
    wc.cbClsExtra = 0;
    wc.cbWndExtra = 0;
    wc.hInstance = hInstance;
    wc.hIcon = LoadIconA(hInstance, MAKEINTRESOURCEA(IDI_PAD));
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszMenuName = MAKEINTRESOURCEA(IDR_MENU);
    wc.lpszClassName = APP_NAME;

    if (!RegisterClassA(&wc)) {
        MessageBoxA(NULL, "Could not register the m! window class.", APP_NAME,
                    MB_OK | MB_ICONERROR);
        return 0;
    }

    x = (GetSystemMetrics(SM_CXSCREEN) - width) / 2;
    y = (GetSystemMetrics(SM_CYSCREEN) - height) / 2;
    if (x < 0) x = 0;
    if (y < 0) y = 0;

    g_hwnd = CreateWindowExA(WS_EX_ACCEPTFILES, APP_NAME, "Untitled - m!",
                             WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                             x, y, width, height,
                             NULL, NULL, hInstance, NULL);
    if (!g_hwnd) {
        MessageBoxA(NULL, "Could not create the m! window.", APP_NAME,
                    MB_OK | MB_ICONERROR);
        return 0;
    }

    DragAcceptFiles(g_hwnd, TRUE);

    hAccel = LoadAcceleratorsA(hInstance, MAKEINTRESOURCEA(IDR_ACCELERATOR));
    g_findReplaceMsg = RegisterWindowMessageA(FINDMSGSTRING);

    if (lpCmdLine && lpCmdLine[0]) {
        char path[MAX_PATH_LEN];
        LPCSTR p = lpCmdLine;

        while (*p == ' ' || *p == '\t')
            ++p;
        if (*p == '"') {
            int i = 0;
            ++p;
            while (*p && *p != '"' && i < MAX_PATH_LEN - 1)
                path[i++] = *p++;
            path[i] = '\0';
        }
        else {
            lstrcpynA(path, p, MAX_PATH_LEN);
        }
        if (path[0])
            LoadFile(path);
    }

    ShowWindow(g_hwnd, nCmdShow);
    UpdateWindow(g_hwnd);
    SetFocus(g_edit);

    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        if (g_dlgFind && IsDialogMessageA(g_dlgFind, &msg))
            continue;
        if (hAccel && TranslateAcceleratorA(g_hwnd, hAccel, &msg))
            continue;
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }

    return (int)msg.wParam;
}

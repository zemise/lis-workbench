#include "regular_report_module.h"
#include "regular_report_state.h"

#ifdef _WIN32

#include "app_settings_io.h"
#include "barcode_label_printing.h"
#include "lis_history_window.h"
#include "main_app.h"
#include "log.h"
#include "regular_report_barcode_range.h"
#include "regular_report_cancel_audit_dialog.h"
#include "regular_report_machine.h"
#include "regular_report_notification.h"
#include "regular_report_result_editor.h"
#include "regular_report_tracking_window.h"
#include "resource.h"
#include "search_controller.h"
#include "search_splitter.h"
#include "search_text.h"
#include "search_ui_layout.h"
#include "trend_window.h"
#include "win32_control_id.h"

#include <windows.h>
#include <commctrl.h>
#include <gdiplus.h>
#include <iphlpapi.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <exception>
#include <filesystem>
#include <initializer_list>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

// ============================================================================
// Aliases to extracted utility functions (local shorthand in anonymous ns)
// ============================================================================

// These aliases make the panel code readable without the "regular" prefix.
// They're only valid within this translation unit's anonymous namespace.

namespace {

inline int S(HWND h, int v) { return regularS(h, v); }
inline HWND makeStatic(HWND p, const wchar_t* t, int x, int y, int w, int h, DWORD s = SS_LEFT) {
    return regularMakeStatic(p, t, x, y, w, h, s);
}
inline HWND makeEdit(HWND p, const wchar_t* t, int x, int y, int w, int h, DWORD e = ES_AUTOHSCROLL) {
    return regularMakeEdit(p, t, x, y, w, h, e);
}
inline HWND makeDatePicker(HWND p, int x, int y, int w, int h,
                            const wchar_t* f, const SYSTEMTIME* v, int id = 0) {
    return regularMakeDatePicker(p, x, y, w, h, f, v, id);
}

// ============================================================================

// Forward decls for functions defined later in this file
constexpr int REGULAR_IDC_COMPARISON_LIST = 5230;
void layout(HWND hwnd, RegularReportState* st);
void enterCompactMode(RegularReportState* st);
void leaveCompactMode(RegularReportState* st, bool activate = true);
void updateCompactSummary(RegularReportState* st);
void resetComparison(RegularReportState* st);
void loadComparison(RegularReportState* st);
void setCell(HWND list, int row, int col, const wchar_t* text);
void setCell(HWND list, int row, int col, const std::string& text);
void runReportQuery(RegularReportState* st, bool preserveState = false);
void querySelectedResults(RegularReportState* st, int selected);
void finishReportQuery(RegularReportState* st, HWND hwnd,
                       std::unique_ptr<ReportLoadResult> result);
void presentResultRows(RegularReportState* st, bool redraw = true);
bool matchesStoolResultHighlight(const search::ResultRow& row);
void finishResultQuery(RegularReportState* st, HWND hwnd,
                       std::unique_ptr<ResultLoadResult> result);
void sortReportRowsByColumn(RegularReportState* st, int column);
void populateLeftPanelFromReport(RegularReportState* st, int selected);
void selectReportRow(RegularReportState* st, int index);
void selectAdjacentReportRow(RegularReportState* st, int delta);
void regularAuditSelectedReport(RegularReportState* st);
void regularSendSelectedReport(RegularReportState* st);
void regularAddSelectedReportItems(RegularReportState* st);
void regularDeleteSelectedReportItems(RegularReportState* st);
void regularSaveSelectedReportResults(RegularReportState* st);
bool hasSelectedReportRow(const RegularReportState* st);
int currentReportIndex(const RegularReportState* st);
bool inspectDateMatchesCurrentQuery(const RegularReportState* st);
void setInspectDateAndQuery(RegularReportState* st, SYSTEMTIME date, bool preserve = false);

// ============================================================================
// Local helpers
// ============================================================================

int compactRightWidth(HWND hwnd) {
    return regularS(hwnd, REGULAR_COMPACT_TOOLBAR_W + REGULAR_PAD * 2) +
           GetSystemMetrics(SM_CXEDGE) * 2;
}
int compactMinWidth(HWND hwnd) { return regularS(hwnd, 200 + REGULAR_GAP) + compactRightWidth(hwnd); }
bool compactReportColumnVisible(int column) { return column >= 0 && column <= 3; }
bool compactResultColumnVisible(int column) { return column >= 1 && column < 9 && column != 3 && column != 8; }

int compactResultMainColumnsWidth(const RegularReportState* st) {
    int width = 0;
    for (int column : {1, 2, 4}) width += ListView_GetColumnWidth(st->resultList, column);
    return width;
}

int compactDefaultLeftWidth(const RegularReportState* st) {
    return compactResultMainColumnsWidth(st) + regularS(st->hwnd, REGULAR_PAD * 2) +
           GetSystemMetrics(SM_CXEDGE) * 4;
}

HWND reportOwner(const RegularReportState* st) {
    return st ? (st->compactWindow ? st->compactWindow : st->hwnd) : nullptr;
}

HWND makeButton(HWND parent, int id, const wchar_t* text, int x, int y, int w, int h,
                bool enabled = true) {
    return CreateWindowExW(0, L"BUTTON", text,
                           WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS | (enabled ? 0 : WS_DISABLED),
                           x, y, w, h, parent, win32_control_id(id),
                           GetModuleHandleW(nullptr), nullptr);
}

HWND makeCombo(HWND parent, const wchar_t* text, int x, int y, int w, int h) {
    HWND combo = regularAddClipSiblings(search::create_combo(parent, 0, x, y, w, h, false));
    SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text));
    SendMessageW(combo, CB_SETCURSEL, 0, 0);
    return combo;
}

constexpr int REGULAR_TREND_DEFAULT_DAYS = 14;

std::string regularDateText(SYSTEMTIME st) {
    st = regularNormalizeDate(st);
    char buffer[16]{};
    std::snprintf(buffer, sizeof(buffer), "%04u-%02u-%02u", st.wYear, st.wMonth, st.wDay);
    return buffer;
}

SYSTEMTIME regularReportTrendEndDate(const search::ReportRow& row) {
    SYSTEMTIME end{};
    if (regularParseDateTimeText(row.chk_date, end)) return regularNormalizeDate(end);
    return regularTodayDate();
}

// ============================================================================
// Machine picker
// ============================================================================

void acceptAndCloseMachinePicker(HWND hwnd, MachinePickerState* ps);

std::string selectedMachinePickerRoomCode(MachinePickerState* ps) {
    if (!ps || !ps->roomCombo) return "";
    const auto idx = static_cast<int>(SendMessageW(ps->roomCombo, CB_GETCURSEL, 0, 0));
    if (idx <= 0) return "";
    const int roomIndex = idx - 1;
    if (roomIndex < 0 || roomIndex >= static_cast<int>(ps->rooms.size())) return "";
    return ps->rooms[static_cast<size_t>(roomIndex)].room_code;
}

std::string machinePickerSearchText(MachinePickerState* ps) {
    if (!ps || !ps->searchEdit) return "";
    wchar_t buffer[128]{};
    GetWindowTextW(ps->searchEdit, buffer, 128);
    return search::trim(search::wide_to_utf8(buffer));
}

std::string lowerAscii(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return text;
}

bool machineMatchesSearch(const search::MachineOption& row, const std::string& needle) {
    const std::string q = lowerAscii(search::trim(needle));
    if (q.empty()) return true;
    const std::string code = lowerAscii(search::trim(row.mach_code));
    const std::string py = lowerAscii(search::trim(row.py_code));
    return code.find(q) != std::string::npos || py.find(q) != std::string::npos;
}

void selectMachinePickerRoomByCode(MachinePickerState* ps, const std::string& roomCode) {
    if (!ps || !ps->roomCombo) return;
    const std::string target = search::trim(roomCode);
    if (target.empty()) {
        ps->syncingRoom = true;
        SendMessageW(ps->roomCombo, CB_SETCURSEL, 0, 0);
        ps->syncingRoom = false;
        return;
    }
    for (int i = 0; i < static_cast<int>(ps->rooms.size()); ++i) {
        if (search::trim(ps->rooms[static_cast<size_t>(i)].room_code) == target) {
            ps->syncingRoom = true;
            SendMessageW(ps->roomCombo, CB_SETCURSEL, i + 1, 0);
            ps->syncingRoom = false;
            return;
        }
    }
}

void syncMachinePickerRoomFromSelection(MachinePickerState* ps) {
    if (!ps || !ps->machineList) return;
    const int sel = ListView_GetNextItem(ps->machineList, -1, LVNI_SELECTED);
    if (sel < 0 || sel >= static_cast<int>(ps->machines.size())) return;
    selectMachinePickerRoomByCode(ps, ps->machines[static_cast<size_t>(sel)].room_code);
}

void applyMachinePickerFilter(MachinePickerState* ps) {
    if (!ps) return;
    ps->machines.clear();
    const std::string keyword = machinePickerSearchText(ps);
    const std::string roomCode = search::trim(selectedMachinePickerRoomCode(ps));
    const bool restrictByRoom = keyword.empty() && ps->roomChosenByUser && !roomCode.empty();
    for (const auto& row : ps->allMachines) {
        if (restrictByRoom && search::trim(row.room_code) != roomCode)
            continue;
        if (machineMatchesSearch(row, keyword))
            ps->machines.push_back(row);
    }
}

int machinePickerListHeight(HWND hwnd, MachinePickerState* ps) {
    const int vis = std::clamp(static_cast<int>(ps ? ps->machines.size() : 0),
                               REGULAR_MACHINE_PICKER_MIN_ROWS, REGULAR_MACHINE_PICKER_MAX_ROWS);
    const int fh = ps && ps->report ? regularFontLogicalHeight(hwnd, ps->report->ctx.uiFont) : 16;
    const int rh = S(hwnd, std::max(22, fh + 6));
    return S(hwnd, REGULAR_MACHINE_PICKER_HEADER_H) + vis * rh +
           S(hwnd, REGULAR_MACHINE_PICKER_LIST_EXTRA_H);
}

void layoutMachinePicker(HWND hwnd, MachinePickerState* ps) {
    if (!hwnd || !ps || !ps->machineList) return;
    const int ix = S(hwnd, REGULAR_MACHINE_PICKER_INPUT_X);
    const int searchY = S(hwnd, REGULAR_MACHINE_PICKER_SEARCH_Y);
    const int labelW = S(hwnd, REGULAR_MACHINE_PICKER_SEARCH_LABEL_W);
    const int editX = ix + labelW;
    const int editW = S(hwnd, REGULAR_MACHINE_PICKER_LIST_W) - labelW;
    if (ps->searchEdit)
        MoveWindow(ps->searchEdit, editX, searchY, editW, S(hwnd, 24), TRUE);
    if (ps->roomCombo)
        MoveWindow(ps->roomCombo, ix, S(hwnd, REGULAR_MACHINE_PICKER_ROOM_Y),
                   S(hwnd, REGULAR_MACHINE_PICKER_LIST_W),
                   S(hwnd, REGULAR_MACHINE_PICKER_COMBO_DROP_H), TRUE);
    const int ly = S(hwnd, REGULAR_MACHINE_PICKER_LIST_Y);
    const int lw = S(hwnd, REGULAR_MACHINE_PICKER_LIST_W);
    const int lh = machinePickerListHeight(hwnd, ps);
    MoveWindow(ps->machineList, ix, ly, lw, lh, TRUE);
    ListView_SetColumnWidth(ps->machineList, 0, S(hwnd, REGULAR_MACHINE_PICKER_CODE_COL_W));
    ListView_SetColumnWidth(ps->machineList, 1, S(hwnd, REGULAR_MACHINE_PICKER_NAME_COL_W));
    ListView_SetColumnWidth(ps->machineList, 2, S(hwnd, REGULAR_MACHINE_PICKER_GROUP_CODE_COL_W));
    ListView_SetColumnWidth(ps->machineList, 3, S(hwnd, REGULAR_MACHINE_PICKER_GROUP_NAME_COL_W));
    ListView_SetColumnWidth(ps->machineList, 4, S(hwnd, REGULAR_MACHINE_PICKER_SAMPLE_COL_W));
    ListView_SetColumnWidth(ps->machineList, 5, S(hwnd, REGULAR_MACHINE_PICKER_PY_COL_W));

    RECT cr{0, 0, S(hwnd, REGULAR_MACHINE_PICKER_CLIENT_W),
            ly + lh + S(hwnd, REGULAR_MACHINE_PICKER_BOTTOM_PAD)};
    AdjustWindowRectEx(&cr, GetWindowLongW(hwnd, GWL_STYLE), FALSE,
                       GetWindowLongW(hwnd, GWL_EXSTYLE));
    SetWindowPos(hwnd, nullptr, 0, 0, cr.right - cr.left, cr.bottom - cr.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void populateMachinePickerRooms(MachinePickerState* ps) {
    if (!ps || !ps->roomCombo) return;
    regularComboReset(ps->roomCombo);
    regularComboAdd(ps->roomCombo, L"全部");
    for (const auto& row : ps->rooms) {
        regularComboAdd(ps->roomCombo, search::utf8_to_wide(row.room_name));
    }
    SendMessageW(ps->roomCombo, CB_SETCURSEL, 0, 0);
}

void populateMachinePickerMachines(MachinePickerState* ps) {
    if (!ps || !ps->machineList) return;
    applyMachinePickerFilter(ps);
    ps->refreshingMachines = true;
    ListView_DeleteAllItems(ps->machineList);
    const std::string curCode = ps->report ? search::trim(ps->report->selectedMachineCode) : "";
    const std::string keyword = machinePickerSearchText(ps);
    wchar_t curName[256]{};
    if (ps->report && ps->report->machineEdit)
        GetWindowTextW(ps->report->machineEdit, curName, 256);
    int sel = -1;
    for (int i = 0; i < static_cast<int>(ps->machines.size()); ++i) {
        const auto code = search::utf8_to_wide(ps->machines[static_cast<size_t>(i)].mach_code);
        const auto name = search::utf8_to_wide(ps->machines[static_cast<size_t>(i)].mach_name);
        const auto groupCode = search::utf8_to_wide(ps->machines[static_cast<size_t>(i)].group_code);
        const auto groupName = search::utf8_to_wide(ps->machines[static_cast<size_t>(i)].group_name);
        const auto sample = search::utf8_to_wide(ps->machines[static_cast<size_t>(i)].sample_name);
        const auto py = search::utf8_to_wide(ps->machines[static_cast<size_t>(i)].py_code);
        LVITEMW item{};
        item.mask = LVIF_TEXT; item.iItem = i; item.iSubItem = 0;
        item.pszText = const_cast<wchar_t*>(code.c_str());
        ListView_InsertItem(ps->machineList, &item);
        ListView_SetItemText(ps->machineList, i, 1, const_cast<wchar_t*>(name.c_str()));
        ListView_SetItemText(ps->machineList, i, 2, const_cast<wchar_t*>(groupCode.c_str()));
        ListView_SetItemText(ps->machineList, i, 3, const_cast<wchar_t*>(groupName.c_str()));
        ListView_SetItemText(ps->machineList, i, 4, const_cast<wchar_t*>(sample.c_str()));
        ListView_SetItemText(ps->machineList, i, 5, const_cast<wchar_t*>(py.c_str()));
        if (keyword.empty() && sel < 0 && !curCode.empty() &&
            search::trim(ps->machines[static_cast<size_t>(i)].mach_code) == curCode) sel = i;
        else if (keyword.empty() && sel < 0 && curName[0] && lstrcmpW(curName, name.c_str()) == 0) sel = i;
    }
    if (sel < 0 && !ps->machines.empty()) sel = 0;
    if (sel >= 0) {
        ListView_SetItemState(ps->machineList, sel, LVIS_SELECTED | LVIS_FOCUSED,
                              LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(ps->machineList, sel, FALSE);
    }
    ps->refreshingMachines = false;
    if (sel >= 0 && !keyword.empty())
        syncMachinePickerRoomFromSelection(ps);
    layoutMachinePicker(ps->report ? ps->report->machinePickerPopup : nullptr, ps);
}

void reloadMachinePickerRooms(MachinePickerState* ps) {
    if (!ps || !ps->report || !ps->roomCombo) return;
    ps->rooms.clear();
    ps->allMachines.clear();
    const std::string cacheKey =
        search::wide_to_utf8(search::build_connection_string_w(ps->report->ctx.dbSettings));
    if (ps->report->machinePickerCacheConnectionString != cacheKey) {
        ps->report->machinePickerCacheLoaded = false;
        ps->report->cachedMachinePickerRooms.clear();
        ps->report->cachedMachinePickerMachines.clear();
        ps->report->machinePickerCacheConnectionString = cacheKey;
    }
    if (!ps->report->machinePickerCacheLoaded) {
        std::vector<search::RoomOption> rooms;
        std::vector<search::MachineOption> machines;
        std::string error;
        if (!search::load_report_machine_picker_room_options(ps->report->ctx.dbSettings, rooms, error)) {
            populateMachinePickerRooms(ps);
            populateMachinePickerMachines(ps);
            MessageBoxW(ps->report->machinePickerPopup ? ps->report->machinePickerPopup
                                                       : ps->report->leftContent,
                        L"检验科室加载失败。", L"常规报告", MB_ICONERROR);
            return;
        }
        if (!search::load_report_machine_picker_machine_options(ps->report->ctx.dbSettings, "", machines, error)) {
            populateMachinePickerRooms(ps);
            populateMachinePickerMachines(ps);
            MessageBoxW(ps->report->machinePickerPopup ? ps->report->machinePickerPopup
                                                       : ps->report->leftContent,
                        L"检验仪器加载失败。", L"常规报告", MB_ICONERROR);
            return;
        }
        ps->report->cachedMachinePickerRooms = std::move(rooms);
        ps->report->cachedMachinePickerMachines = std::move(machines);
        ps->report->machinePickerCacheConnectionString = cacheKey;
        ps->report->machinePickerCacheLoaded = true;
    }
    ps->rooms = ps->report->cachedMachinePickerRooms;
    ps->allMachines = ps->report->cachedMachinePickerMachines;
    if (ps->rooms.empty() && ps->allMachines.empty()) {
        populateMachinePickerRooms(ps);
        populateMachinePickerMachines(ps);
        return;
    }
    populateMachinePickerRooms(ps);
    populateMachinePickerMachines(ps);
}

void acceptMachinePicker(MachinePickerState* ps) {
    if (!ps || !ps->report || !ps->report->machineEdit || !ps->machineList) return;
    const int sel = ListView_GetNextItem(ps->machineList, -1, LVNI_SELECTED);
    if (sel >= 0 && sel < static_cast<int>(ps->machines.size())) {
        const auto& m = ps->machines[static_cast<size_t>(sel)];
        SetWindowTextW(ps->report->machineEdit, search::utf8_to_wide(m.mach_name).c_str());
        ps->report->selectedMachineCode = m.mach_code;
        ps->report->selectedRoomCode = m.room_code;
        regularUpdateQuickMachineButtonLabels(ps->report);
    }
}

void acceptAndCloseMachinePicker(HWND hwnd, MachinePickerState* ps) {
    RegularReportState* rpt = ps ? ps->report : nullptr;
    acceptMachinePicker(ps);
    DestroyWindow(hwnd);
    runReportQuery(rpt);
}

void selectMachinePickerRow(MachinePickerState* ps, int row) {
    if (!ps || !ps->machineList) return;
    const int count = ListView_GetItemCount(ps->machineList);
    if (count <= 0) return;
    row = std::clamp(row, 0, count - 1);
    ListView_SetItemState(ps->machineList, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetItemState(ps->machineList, row, LVIS_SELECTED | LVIS_FOCUSED,
                          LVIS_SELECTED | LVIS_FOCUSED);
    ListView_EnsureVisible(ps->machineList, row, FALSE);
    syncMachinePickerRoomFromSelection(ps);
    regularRedrawSelectedListRow(ps->machineList);
}

void moveMachinePickerSelection(MachinePickerState* ps, int delta) {
    if (!ps || !ps->machineList || delta == 0) return;
    int row = ListView_GetNextItem(ps->machineList, -1, LVNI_SELECTED);
    if (row < 0) row = 0;
    else row += delta;
    selectMachinePickerRow(ps, row);
}

LRESULT CALLBACK machinePickerSearchProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                         UINT_PTR sid, DWORD_PTR data) {
    auto* ps = reinterpret_cast<MachinePickerState*>(data);
    switch (msg) {
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) {
                HWND popup = GetParent(hwnd);
                if (IsWindow(popup)) {
                    DestroyWindow(popup);
                    return 0;
                }
            }
            if (wp == VK_UP || wp == VK_DOWN) {
                moveMachinePickerSelection(ps, wp == VK_UP ? -1 : 1);
                return 0;
            }
            if (wp == VK_RETURN) {
                HWND popup = GetParent(hwnd);
                if (IsWindow(popup)) {
                    acceptAndCloseMachinePicker(popup, ps);
                    return 0;
                }
            }
            break;
        case WM_NCDESTROY:
            RemoveWindowSubclass(hwnd, machinePickerSearchProc, sid);
            break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

void postCloseMachinePicker(HWND hwnd, MachinePickerState* ps) {
    if (!ps || ps->closePosted) return;
    ps->closePosted = true;
    PostMessageW(hwnd, WM_CLOSE, 0, 0);
}

LRESULT CALLBACK machinePickerProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* ps = reinterpret_cast<MachinePickerState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) { DestroyWindow(hwnd); return 0; }
            break;
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            ps = reinterpret_cast<MachinePickerState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(ps));
            if (!ps || !ps->report) return -1;
            ps->report->machinePickerPopup = hwnd;
            const int ix = S(hwnd, REGULAR_MACHINE_PICKER_INPUT_X);
            makeStatic(hwnd, L"检索内容", ix, S(hwnd, REGULAR_MACHINE_PICKER_SEARCH_LABEL_Y),
                       S(hwnd, REGULAR_MACHINE_PICKER_SEARCH_LABEL_W), S(hwnd, 18));
            ps->searchEdit = makeEdit(hwnd, L"",
                ix + S(hwnd, REGULAR_MACHINE_PICKER_SEARCH_LABEL_W),
                S(hwnd, REGULAR_MACHINE_PICKER_SEARCH_Y),
                S(hwnd, REGULAR_MACHINE_PICKER_LIST_W - REGULAR_MACHINE_PICKER_SEARCH_LABEL_W),
                S(hwnd, 24));
            SetWindowLongPtrW(ps->searchEdit, GWLP_ID, REGULAR_IDC_MACHINE_PICKER_SEARCH);
            SetWindowSubclass(ps->searchEdit, machinePickerSearchProc,
                              REGULAR_MACHINE_PICKER_SEARCH_SUBCLASS,
                              reinterpret_cast<DWORD_PTR>(ps));
            ps->roomCombo = search::create_combo(hwnd, REGULAR_IDC_MACHINE_PICKER_ROOM,
                ix, S(hwnd, REGULAR_MACHINE_PICKER_ROOM_Y),
                S(hwnd, REGULAR_MACHINE_PICKER_LIST_W),
                S(hwnd, REGULAR_MACHINE_PICKER_COMBO_DROP_H), false);
            ps->machineList = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
                ix, S(hwnd, REGULAR_MACHINE_PICKER_LIST_Y),
                S(hwnd, REGULAR_MACHINE_PICKER_LIST_W),
                S(hwnd, REGULAR_MACHINE_PICKER_INITIAL_LIST_H),
                hwnd, win32_control_id(REGULAR_IDC_MACHINE_PICKER_MACH),
                GetModuleHandleW(nullptr), nullptr);
            ListView_SetExtendedListViewStyle(ps->machineList,
                LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
            search::add_list_column(ps->machineList, 0, L"仪器",
                                     S(hwnd, REGULAR_MACHINE_PICKER_CODE_COL_W));
            search::add_list_column(ps->machineList, 1, L"仪器名称",
                                     S(hwnd, REGULAR_MACHINE_PICKER_NAME_COL_W));
            search::add_list_column(ps->machineList, 2, L"项目代码",
                                     S(hwnd, REGULAR_MACHINE_PICKER_GROUP_CODE_COL_W));
            search::add_list_column(ps->machineList, 3, L"项目名称",
                                     S(hwnd, REGULAR_MACHINE_PICKER_GROUP_NAME_COL_W));
            search::add_list_column(ps->machineList, 4, L"样本",
                                     S(hwnd, REGULAR_MACHINE_PICKER_SAMPLE_COL_W));
            search::add_list_column(ps->machineList, 5, L"拼音码",
                                     S(hwnd, REGULAR_MACHINE_PICKER_PY_COL_W));
            regularApplyFont(hwnd, ps->report->ctx.uiFont);
            reloadMachinePickerRooms(ps);
            return 0;
        }
        case WM_COMMAND: {
            if (LOWORD(wp) == REGULAR_IDC_MACHINE_PICKER_ROOM && HIWORD(wp) == CBN_SELCHANGE) {
                if (ps && !ps->syncingRoom) {
                    ps->roomChosenByUser = true;
                    if (ps->searchEdit)
                        SetWindowTextW(ps->searchEdit, L"");
                }
                populateMachinePickerMachines(ps);
                return 0;
            }
            if (LOWORD(wp) == REGULAR_IDC_MACHINE_PICKER_SEARCH && HIWORD(wp) == EN_CHANGE) {
                if (ps && !ps->roomChosenByUser && machinePickerSearchText(ps).empty())
                    selectMachinePickerRoomByCode(ps, "");
                populateMachinePickerMachines(ps);
                return 0;
            }
            break;
        }
        case WM_NOTIFY: {
            auto* nm = reinterpret_cast<NMHDR*>(lp);
            if (nm && nm->idFrom == REGULAR_IDC_MACHINE_PICKER_MACH &&
                nm->code == NM_KILLFOCUS) {
                regularRedrawSelectedListRow(ps ? ps->machineList : nullptr);
                return 0;
            }
            if (nm && nm->idFrom == REGULAR_IDC_MACHINE_PICKER_MACH &&
                nm->code == NM_CUSTOMDRAW) {
                auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(lp);
                if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
                if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                    const int row = static_cast<int>(cd->nmcd.dwItemSpec);
                    if (regularCustomDrawListSelection(cd, ps ? ps->machineList : nullptr, row))
                        return CDRF_NOTIFYSUBITEMDRAW;
                    return CDRF_NOTIFYSUBITEMDRAW;
                }
                if (cd->nmcd.dwDrawStage == (CDDS_ITEMPREPAINT | CDDS_SUBITEM)) {
                    const int row = static_cast<int>(cd->nmcd.dwItemSpec);
                    regularCustomDrawListSelection(cd, ps ? ps->machineList : nullptr, row);
                    return CDRF_DODEFAULT;
                }
            }
            if (nm && nm->idFrom == REGULAR_IDC_MACHINE_PICKER_MACH &&
                (nm->code == NM_RETURN || nm->code == NM_DBLCLK)) {
                acceptAndCloseMachinePicker(hwnd, ps);
                return 0;
            }
            if (nm && nm->idFrom == REGULAR_IDC_MACHINE_PICKER_MACH &&
                nm->code == NM_CLICK) {
                if (ps && ps->searchEdit)
                    SetFocus(ps->searchEdit);
                return 0;
            }
            if (nm && nm->idFrom == REGULAR_IDC_MACHINE_PICKER_MACH &&
                nm->code == LVN_ITEMCHANGED) {
                auto* lv = reinterpret_cast<NMLISTVIEW*>(lp);
                if (lv && ps && !ps->refreshingMachines && (lv->uNewState & LVIS_SELECTED))
                    syncMachinePickerRoomFromSelection(ps);
                return 0;
            }
            break;
        }
        case WM_ACTIVATE:
            if (LOWORD(wp) == WA_INACTIVE) { postCloseMachinePicker(hwnd, ps); return 0; }
            break;
        case WM_CLOSE: DestroyWindow(hwnd); return 0;
        case WM_NCDESTROY:
            if (ps) {
                if (ps->report && ps->report->machinePickerPopup == hwnd)
                    ps->report->machinePickerPopup = nullptr;
                delete ps;
            }
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void registerMachinePickerClass(HINSTANCE instance) {
    static bool reg = false;
    if (reg) return;
    REGISTER_MDI_CHILD_CLASS(instance, machinePickerProc, REGULAR_MACHINE_PICKER_CLASS, reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1));
}

void showMachinePicker(RegularReportState* st, HWND anchor) {
    if (!st || !anchor) return;
    if (IsWindow(st->machinePickerPopup)) {
        SetForegroundWindow(st->machinePickerPopup);
        auto* ps = reinterpret_cast<MachinePickerState*>(
            GetWindowLongPtrW(st->machinePickerPopup, GWLP_USERDATA));
        if (ps && ps->searchEdit)
            SetFocus(ps->searchEdit);
        return;
    }
    registerMachinePickerClass(st->ctx.instance);
    RECT ar{}; GetWindowRect(anchor, &ar);
    const int w = S(anchor, REGULAR_MACHINE_PICKER_CLIENT_W);
    const int h = S(anchor, REGULAR_MACHINE_PICKER_INITIAL_H);
    int x = ar.left, y = ar.bottom + S(anchor, 2);
    HMONITOR mon = MonitorFromRect(&ar, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{}; mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(mon, &mi)) {
        x = std::min(x, static_cast<int>(mi.rcWork.right) - w);
        y = std::min(y, static_cast<int>(mi.rcWork.bottom) - h);
        x = std::max(x, static_cast<int>(mi.rcWork.left));
        y = std::max(y, static_cast<int>(mi.rcWork.top));
    }
    auto* ps = new MachinePickerState; ps->report = st;
    HWND popup = CreateWindowExW(WS_EX_TOOLWINDOW, REGULAR_MACHINE_PICKER_CLASS,
                                 L"选择检验仪器", WS_POPUP | WS_CAPTION,
                                 x, y, w, h,
                                 GetAncestor(st->leftContent, GA_ROOT),
                                 nullptr, st->ctx.instance, ps);
    if (!popup) { delete ps; return; }
    ShowWindow(popup, SW_SHOWNORMAL); UpdateWindow(popup);
    if (ps->searchEdit)
        SetFocus(ps->searchEdit);
}

// ============================================================================
// Left panel — scroll + subclass + creation
// ============================================================================

void updateLeftScrollBar(RegularReportState* st) {
    if (!st || !st->leftPanel || !st->leftContent || !st->leftScrollBar) return;
    RECT rc{}; GetClientRect(st->leftPanel, &rc);
    const int page = std::max(1, static_cast<int>(rc.bottom - rc.top));
    const int contentH = S(st->leftPanel, std::max(REGULAR_LEFT_CONTENT_HEIGHT, st->leftContentHeight));
    const int maxScroll = std::max(0, contentH - page);
    st->leftScrollY = std::clamp(st->leftScrollY, 0, maxScroll);
    const int scrollW = GetSystemMetrics(SM_CXVSCROLL);
    const int contentW = std::max(0, static_cast<int>(rc.right - rc.left) - scrollW);
    MoveWindow(st->leftContent, 0, -st->leftScrollY, contentW, contentH, TRUE);
    SetWindowPos(st->leftScrollBar, HWND_TOP, contentW, 0, scrollW, page, SWP_SHOWWINDOW);
    SCROLLINFO si{};
    si.cbSize = sizeof(si); si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    si.nMin = 0; si.nMax = std::max(0, contentH - 1);
    si.nPage = static_cast<UINT>(page); si.nPos = st->leftScrollY;
    SetScrollInfo(st->leftScrollBar, SB_CTL, &si, TRUE);
    ShowWindow(st->leftScrollBar, contentH > page ? SW_SHOW : SW_HIDE);
}

void scrollLeftPanelTo(RegularReportState* st, int targetY) {
    if (!st || !st->leftPanel || !st->leftContent) return;
    RECT rc{}; GetClientRect(st->leftPanel, &rc);
    const int page = static_cast<int>(rc.bottom - rc.top);
    const int maxScroll = std::max(0, S(st->leftPanel,
        std::max(REGULAR_LEFT_CONTENT_HEIGHT, st->leftContentHeight)) - page);
    st->leftScrollY = std::clamp(targetY, 0, maxScroll);
    updateLeftScrollBar(st);
}

void drawLeftGroupFrames(HWND hwnd, RegularReportState* st, HDC dc) {
    RECT client{}; GetClientRect(hwnd, &client);
    FillRect(dc, &client, st && st->panelBrush ? st->panelBrush
                                                : GetSysColorBrush(COLOR_BTNFACE));
    if (!st) return;
    HBRUSH fb = GetSysColorBrush(COLOR_GRAYTEXT);
    HGDIOBJ oldF = nullptr;
    HFONT tf = st->groupTitleFont ? st->groupTitleFont : st->ctx.uiFont;
    if (tf) oldF = SelectObject(dc, tf);
    SetBkMode(dc, OPAQUE); SetBkColor(dc, RGB(0xEF, 0xEF, 0xEF)); SetTextColor(dc, RGB(0, 0, 0));
    for (const auto& f : st->leftGroupFrames) {
        RECT rc = f.rect;
        FrameRect(dc, &rc, fb);
        RECT tr = rc; tr.left += S(hwnd, 14);
        SIZE ts{};
        GetTextExtentPoint32W(dc, f.title, static_cast<int>(wcslen(f.title)), &ts);
        tr.top = rc.top - std::max(S(hwnd, 8), static_cast<int>(ts.cy) * 2 / 3);
        tr.right = std::min(rc.right - S(hwnd, 8), tr.left + ts.cx + S(hwnd, 24));
        tr.bottom = tr.top + std::max(S(hwnd, 20), static_cast<int>(ts.cy) + S(hwnd, 6));
        ExtTextOutW(dc, tr.left, tr.top, ETO_OPAQUE, &tr, L"", 0, nullptr);
        DrawTextW(dc, f.title, -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    }
    if (oldF) SelectObject(dc, oldF);
}

LRESULT CALLBACK leftPanelProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                               UINT_PTR sid, DWORD_PTR data) {
    auto* st = reinterpret_cast<RegularReportState*>(data);
    switch (msg) {
        case WM_VSCROLL: {
            if (!st) break;
            SCROLLINFO si{}; si.cbSize = sizeof(si); si.fMask = SIF_ALL;
            GetScrollInfo(st->leftScrollBar, SB_CTL, &si);
            int t = st->leftScrollY;
            switch (LOWORD(wp)) {
                case SB_LINEUP: t -= S(hwnd, REGULAR_LEFT_SCROLL_STEP); break;
                case SB_LINEDOWN: t += S(hwnd, REGULAR_LEFT_SCROLL_STEP); break;
                case SB_PAGEUP: t -= static_cast<int>(si.nPage); break;
                case SB_PAGEDOWN: t += static_cast<int>(si.nPage); break;
                case SB_THUMBTRACK: case SB_THUMBPOSITION: t = si.nTrackPos; break;
                case SB_TOP: t = 0; break;
                case SB_BOTTOM: t = si.nMax; break;
                default: return 0;
            }
            scrollLeftPanelTo(st, t); return 0;
        }
        case WM_MOUSEWHEEL:
            if (st) {
                const int d = GET_WHEEL_DELTA_WPARAM(wp);
                scrollLeftPanelTo(st, st->leftScrollY -
                    (d / WHEEL_DELTA) * S(hwnd, REGULAR_LEFT_SCROLL_STEP * 3));
                return 0;
            }
            break;
        case WM_NCDESTROY: RemoveWindowSubclass(hwnd, leftPanelProc, sid); break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

LRESULT CALLBACK leftContentProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                 UINT_PTR sid, DWORD_PTR data) {
    auto* st = reinterpret_cast<RegularReportState*>(data);
    switch (msg) {
        case WM_COMMAND:
            if (st && LOWORD(wp) == REGULAR_IDC_MACHINE_PICKER_BUTTON && HIWORD(wp) == BN_CLICKED) {
                showMachinePicker(st, reinterpret_cast<HWND>(lp)); return 0;
            }
            break;
        case WM_NOTIFY: {
            auto* nm = reinterpret_cast<NMHDR*>(lp);
            if (st && nm && nm->idFrom == REGULAR_IDC_INSPECT_DATE &&
                nm->code == DTN_DATETIMECHANGE && !st->suppressInspectDateQuery &&
                !search::trim(st->selectedMachineCode).empty()) {
                runReportQuery(st, hasSelectedReportRow(st) && inspectDateMatchesCurrentQuery(st));
                return 0;
            }
            break;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps{}; HDC dc = BeginPaint(hwnd, &ps);
            drawLeftGroupFrames(hwnd, st, dc);
            EndPaint(hwnd, &ps); return 0;
        }
        case WM_CTLCOLORSTATIC: {
            HDC dc = reinterpret_cast<HDC>(wp);
            HWND ctl = reinterpret_cast<HWND>(lp);
            if (GetPropW(ctl, L"RegularEmergencyLabel")) {
                SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(0xE6, 0, 0));
                return reinterpret_cast<LRESULT>(st ? st->panelBrush : nullptr);
            }
            if (GetPropW(ctl, L"RegularLeftLabel")) {
                SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(0x00, 0x00, 0xC4));
                return reinterpret_cast<LRESULT>(st ? st->panelBrush : nullptr);
            }
            break;
        }
        case WM_NCDESTROY: RemoveWindowSubclass(hwnd, leftContentProc, sid); break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

// ============================================================================
// Right panel — summary paint + tab switching
// ============================================================================

regular_comparison::CacheKey reportCacheKey(const RegularReportState* st, int index) {
    const auto& report = st->reportRows[static_cast<size_t>(index)];
    return {st->reportConnectionString, report.rep_no, report.reg_no,
            report.room_code, report.mach_code, report.inspect_date};
}

struct ComparisonLoad {
    bool ok = false;
    bool currentOk = false;
    std::string error;
    std::string currentError;
    std::vector<search::ResultRow> currentRows;
    std::vector<search::ReportRow> reports;
    std::vector<regular_comparison::Item> items;
};

void resetComparison(RegularReportState* st) {
    if (!st) return;
    st->comparisonTask.cancel();
    st->resultCache.comparison = regular_comparison::LoadPhase::Empty;
    st->comparisonItems.clear();
    if (st->comparisonList) ListView_DeleteAllItems(st->comparisonList);
    if (st->comparisonStatus)
        SetWindowTextW(st->comparisonStatus, L"请在信息列表中选择报告。");
}

void presentComparison(RegularReportState* st, ComparisonLoad result, bool redraw = true) {
    st->comparisonItems = std::move(result.items);
    HWND list = st->comparisonList;
    SendMessageW(list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(list);
    auto addRow = [&](int row, const wchar_t* title) {
        LVITEMW item{};
        item.mask = LVIF_TEXT; item.iItem = row;
        item.pszText = const_cast<wchar_t*>(title);
        ListView_InsertItem(list, &item);
    };
    addRow(0, L"日期");
    for (size_t col = 0; col < result.reports.size(); ++col)
        setCell(list, 0, static_cast<int>(col + 1),
                regularSlashDate(result.reports[col].inspect_date));
    for (size_t i = 0; i < st->comparisonItems.size(); ++i) {
        const auto& item = st->comparisonItems[i];
        const int row = static_cast<int>(i + 1);
        const auto title = search::utf8_to_wide(item.reference.item_name);
        addRow(row, title.c_str());
        for (size_t col = 0; col < 4; ++col) {
            if (!item.results[col]) continue;
            const auto& value = *item.results[col];
            std::string text = value.result;
            const auto normal = search::trim(value.normal);
            if (normal == "1") text += " ↑";
            else if (normal == "5") text += " ↓";
            setCell(list, row, static_cast<int>(col + 1), text);
        }
        const auto& ref = item.reference;
        std::string range = search::trim(ref.downbound);
        const std::string upper = search::trim(ref.upbound);
        if (!range.empty() && !upper.empty()) range += "~";
        range += upper;
        if (!ref.unit.empty()) range += " " + ref.unit;
        setCell(list, row, 5, range);
    }
    const int last = static_cast<int>(st->comparisonItems.size() + 1);
    addRow(last, L"检验单号");
    for (size_t col = 0; col < result.reports.size(); ++col)
        setCell(list, last, static_cast<int>(col + 1), result.reports[col].rep_no);
    if (redraw) {
        SendMessageW(list, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(list, nullptr, TRUE);
    }
    const std::wstring status = L"当前报告及此前已审核报告，共 " +
        std::to_wstring(result.reports.size()) + L" 份";
    SetWindowTextW(st->comparisonStatus, status.c_str());
}

// Data loading is kept separate from control updates and cache transitions.
ComparisonLoad loadComparisonData(const search::ReportRow& current, const std::string& conn,
                                  bool reuseCurrent, const std::vector<search::ResultRow>& currentRows,
                                  app::WindowTaskContext task) {
    ComparisonLoad result;
    result.currentOk = reuseCurrent;
    result.reports.push_back(current);
    std::vector<search::ReportRow> history;
    bool historyOk = false;
    if (search::trim(current.reg_no).empty())
        result.error = "当前报告缺少病人号，无法比较。";
    else if (search::trim(current.inspect_date).empty())
        result.error = "当前报告缺少检验日期，无法比较。";
    else
        historyOk = search::query_regular_comparison_history(conn, current, history, result.error);
    if (task.cancelled()) return result;
    if (historyOk) result.reports.insert(result.reports.end(), history.begin(), history.end());
    std::vector<std::string> reportNos;
    const size_t offset = reuseCurrent ? 1 : 0;
    for (size_t col = offset; col < result.reports.size(); ++col)
        reportNos.push_back(result.reports[col].rep_no);
    std::vector<std::vector<search::ResultRow>> batches;
    const auto positions = reuseCurrent ? search::ResultDisplayPositions::none
                                        : search::ResultDisplayPositions::regular_report;
    if (!reportNos.empty() &&
        !search::query_results_batch(conn, reportNos, batches, result.currentError, {}, positions)) {
        if (reuseCurrent) result.error = result.currentError;
        return result;
    }
    if (task.cancelled()) return result;
    std::array<std::vector<search::ResultRow>, regular_comparison::kReportCount> details;
    if (reuseCurrent) {
        details[0] = currentRows;
        // The comparison uses the first matching result in code order for duplicate item codes.
        std::stable_sort(details[0].begin(), details[0].end(), [](const auto& left, const auto& right) {
            return left.code_position < right.code_position;
        });
    }
    for (size_t col = 0; col < batches.size(); ++col)
        details[col + offset] = std::move(batches[col]);
    result.currentOk = true;
    if (historyOk) {
        result.items = regular_comparison::merge_items(details);
        result.ok = true;
    }
    if (!reuseCurrent) result.currentRows = std::move(details[0]);
    return result;
}

void loadComparison(RegularReportState* st) {
    using Phase = regular_comparison::LoadPhase;
    if (!st || TabCtrl_GetCurSel(st->rightTab) != 1) return;
    const int index = currentReportIndex(st);
    if (index < 0) return;
    if (st->resultCache.select(reportCacheKey(st, index))) resetComparison(st);
    // Ready includes a successfully loaded empty report. Failed comparisons also
    // stay visible until a report refresh, rather than retrying on every tab click.
    if (st->resultCache.comparison != Phase::Empty) return;
    if (st->resultCache.current == Phase::Loading) {
        SetWindowTextW(st->comparisonStatus, L"等待当前项目结果加载完成...");
        return;
    }
    if (st->resultCache.current == Phase::Failed) {
        st->resultCache.comparison = Phase::Failed;
        SetWindowTextW(st->comparisonStatus, L"当前项目结果加载失败，请刷新后重试。");
        return;
    }
    const bool reuseCurrent = st->resultCache.current == Phase::Ready;
    const auto currentRows = reuseCurrent ? st->resultRows : std::vector<search::ResultRow>{};
    const auto current = st->reportRows[static_cast<size_t>(index)];
    const auto conn = st->reportConnectionString;
    const HWND hwnd = st->hwnd;
    if (!reuseCurrent) {
        st->resultQueryTask.cancel();
        ++st->resultQueryGeneration;
        regularFinishResultEdit(st, RegularResultEditExit::discard);
        st->resultRows.clear();
        ListView_DeleteAllItems(st->resultList);
        st->selectedReportIndex = index;
        st->resultQueryLoading = true;
        st->resultCache.current = Phase::Loading;
    }
    st->resultCache.comparison = Phase::Loading;
    SetWindowTextW(st->comparisonStatus, L"正在查询历史结果...");
    const bool queued = st->comparisonTask.start<ComparisonLoad>(
        [current, conn, reuseCurrent, currentRows](app::WindowTaskContext task) {
            return loadComparisonData(current, conn, reuseCurrent, currentRows, task);
        },
        [hwnd, reuseCurrent](std::optional<ComparisonLoad> result, std::exception_ptr error) {
            auto* state = reinterpret_cast<RegularReportState*>(
                GetPropW(hwnd, REGULAR_REPORT_PROP_STATE));
            if (!state) return;
            using Phase = regular_comparison::LoadPhase;
            state->resultCache.comparison = Phase::Failed;
            if (!reuseCurrent) state->resultQueryLoading = false;
            if (error || !result || !result->currentOk) {
                const auto text = result && !result->currentError.empty()
                    ? L"项目及历史结果查询失败：" + search::utf8_to_wide(result->currentError)
                    : std::wstring(L"历史结果后台任务异常");
                if (!reuseCurrent) state->resultCache.current = Phase::Failed;
                SetWindowTextW(state->comparisonStatus, text.c_str());
                return;
            }
            // Existing middle results stay untouched on tab entry. When changing
            // reports in comparison mode, publish both newly loaded lists together.
            SendMessageW(state->comparisonList, WM_SETREDRAW, FALSE, 0);
            if (!reuseCurrent) {
                state->resultCache.current = Phase::Ready;
                state->resultRows = std::move(result->currentRows);
                presentResultRows(state, false);
            }
            if (result->ok) {
                state->resultCache.comparison = Phase::Ready;
                presentComparison(state, std::move(*result), false);
            } else SetWindowTextW(state->comparisonStatus,
                search::utf8_to_wide(result->error).c_str());
            if (!reuseCurrent) {
                SendMessageW(state->resultList, WM_SETREDRAW, TRUE, 0);
                if (TabCtrl_GetCurSel(state->middleTab) != 0) ShowWindow(state->resultList, SW_HIDE);
            }
            SendMessageW(state->comparisonList, WM_SETREDRAW, TRUE, 0);
            if (TabCtrl_GetCurSel(state->rightTab) != 1) ShowWindow(state->comparisonList, SW_HIDE);
            RedrawWindow(reuseCurrent ? state->rightPanel : state->hwnd, nullptr, nullptr,
                         RDW_INVALIDATE | RDW_ALLCHILDREN);
        });
    if (!queued) {
        st->resultCache.comparison = Phase::Failed;
        if (!reuseCurrent) {
            st->resultQueryLoading = false;
            st->resultCache.current = Phase::Failed;
        }
        SetWindowTextW(st->comparisonStatus, L"无法启动历史结果后台任务");
    }
}

void showRightInfoPage(RegularReportState* st) {
    if (!st || !st->rightTab) return;
    const bool show = st->compactAttached || TabCtrl_GetCurSel(st->rightTab) == 0;
    for (HWND c : st->rightInfoControls)
        if (IsWindow(c)) ShowWindow(c, show ? SW_SHOW : SW_HIDE);
    if (IsWindow(st->reportList)) ShowWindow(st->reportList, show ? SW_SHOW : SW_HIDE);
    if (st->compactAttached) {
        for (HWND control : {st->rightSearchLabel, st->rightSearchEdit, st->rightSearchIndexButton,
                             st->rightSearchUpButton, st->rightSearchDownButton, st->rightSearchMenuButton,
                             st->rightDateTodayButton, st->rightDatePrevButton, st->rightDateNextButton})
            ShowWindow(control, SW_HIDE);
    }
    for (HWND c : {st->comparisonMode, st->comparisonTitle,
                   st->comparisonList, st->comparisonStatus})
        if (IsWindow(c)) ShowWindow(c, show ? SW_HIDE : SW_SHOW);
    // Hiding a page does not invalidate its data or cancel useful in-flight work.
    if (!show) loadComparison(st);
    InvalidateRect(st->rightPanel, nullptr, TRUE);
}

LRESULT CALLBACK rightPanelProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                UINT_PTR sid, DWORD_PTR data) {
    auto* st = reinterpret_cast<RegularReportState*>(data);
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps{}; HDC dc = BeginPaint(hwnd, &ps);
            RECT c{}; GetClientRect(hwnd, &c);
            FillRect(dc, &c, st && st->panelBrush ? st->panelBrush
                                                   : GetSysColorBrush(COLOR_BTNFACE));
            if (st && !st->compactAttached) {
                const auto s1 = regularRightSummaryLine1(st);
                const auto s2 = regularRightSummaryLine2(st);
                const auto hdr = regularRightHeaderLayout(hwnd, st->ctx.uiFont,
                    c.right - c.left, s1, s2);
                HGDIOBJ of = st->ctx.uiFont ? SelectObject(dc, st->ctx.uiFont) : nullptr;
                SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(0, 0, 0xCC));
                RECT l1 = hdr.line1;
                DrawTextW(dc, s1.c_str(), -1, &l1, DT_WORDBREAK | DT_CENTER | DT_VCENTER);
                FillRect(dc, &hdr.line2,
                    st->blackBrush ? st->blackBrush
                                   : reinterpret_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
                SetTextColor(dc, RGB(0xFF, 0xFF, 0));
                RECT l2 = hdr.line2;
                DrawTextW(dc, s2.c_str(), -1, &l2, DT_WORDBREAK | DT_CENTER | DT_VCENTER);
                if (of) SelectObject(dc, of);
            }
            EndPaint(hwnd, &ps); return 0;
        }
        case WM_COMMAND: {
            const int id = LOWORD(wp);
            if (st && id == REGULAR_IDC_COMPACT_REFRESH) {
                SendMessageW(st->bottomPanel, WM_COMMAND, REGULAR_IDC_BOTTOM_REFRESH, 0);
                return 0;
            }
            if (st && id == REGULAR_IDC_REPORT_FIRST_BUTTON) { selectReportRow(st, 0); return 0; }
            if (st && id == REGULAR_IDC_REPORT_LAST_BUTTON) {
                if (st->reportList) {
                    const int last = static_cast<int>(st->reportRows.size()) - 1;
                    ListView_SetItemState(st->reportList, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
                    ListView_SetItemState(st->reportList, last, LVIS_SELECTED | LVIS_FOCUSED,
                                          LVIS_SELECTED | LVIS_FOCUSED);
                    ListView_EnsureVisible(st->reportList, last, FALSE);
                    SetFocus(st->reportList);
                }
                return 0;
            }
            if (st && id == REGULAR_IDC_REPORT_DATE_TODAY_BUTTON) {
                setInspectDateAndQuery(st, regularTodayDate(), true); return 0;
            }
            if (st && id == REGULAR_IDC_REPORT_DATE_PREV_BUTTON) {
                setInspectDateAndQuery(st, regularAddDays(
                    regularDatePickerSystemTime(st->inspectDatePicker), -1)); return 0;
            }
            if (st && id == REGULAR_IDC_REPORT_DATE_NEXT_BUTTON) {
                setInspectDateAndQuery(st, regularAddDays(
                    regularDatePickerSystemTime(st->inspectDatePicker), 1)); return 0;
            }
            if (st && id == REGULAR_IDC_REPORT_AUTO_REFRESH_CHECK && HIWORD(wp) == BN_CLICKED) {
                regularUpdateAutoRefreshTimer(st); return 0;
            }
            if (st && id == REGULAR_IDC_REPORT_AUTO_REFRESH_SECONDS && HIWORD(wp) == EN_CHANGE) {
                regularUpdateAutoRefreshTimer(st); return 0;
            }
            break;
        }
        case WM_NOTIFY: {
            auto* nm = reinterpret_cast<NMHDR*>(lp);
            if (st && nm->idFrom == REGULAR_IDC_RIGHT_TAB && nm->code == TCN_SELCHANGE) {
                showRightInfoPage(st); return 0;
            }
            if (st && nm->idFrom == REGULAR_IDC_COMPARISON_LIST && nm->code == NM_CUSTOMDRAW) {
                auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(lp);
                if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
                if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) return CDRF_NOTIFYSUBITEMDRAW;
                if (cd->nmcd.dwDrawStage == (CDDS_ITEMPREPAINT | CDDS_SUBITEM)) {
                    const int row = static_cast<int>(cd->nmcd.dwItemSpec);
                    cd->clrText = RGB(0, 0, 0);
                    cd->clrTextBk = RGB(255, 255, 255);
                    if (row == 0) {
                        cd->clrTextBk = RGB(0, 120, 215);
                        cd->clrText = RGB(255, 255, 255);
                    } else if (cd->iSubItem == 0) {
                        cd->clrTextBk = RGB(198, 192, 255);
                    } else if (row > 0 && row <= static_cast<int>(st->comparisonItems.size()) &&
                               cd->iSubItem >= 1 && cd->iSubItem <= 4) {
                        const auto& cell = st->comparisonItems[static_cast<size_t>(row - 1)]
                                               .results[static_cast<size_t>(cd->iSubItem - 1)];
                        if (cell) {
                            const COLORREF color = regularResultTextColor(*cell);
                            if (color != CLR_INVALID) cd->clrText = color;
                        }
                    }
                    return CDRF_NEWFONT;
                }
            }
            if (st && nm->idFrom == REGULAR_IDC_REPORT_LIST && nm->code == LVN_KEYDOWN) {
                auto* key = reinterpret_cast<NMLVKEYDOWN*>(lp);
                if (key->wVKey == VK_F3) { regularAuditSelectedReport(st); return 0; }
            }
            if (st && nm->idFrom == REGULAR_IDC_REPORT_LIST && nm->code == LVN_ITEMCHANGED) {
                auto* lv = reinterpret_cast<NMLISTVIEW*>(lp);
                if ((lv->uChanged & LVIF_STATE) && (lv->uNewState & LVIS_SELECTED) &&
                    !(lv->uOldState & LVIS_SELECTED)) {
                    if (!st->suppressReportSelectionQuery) querySelectedResults(st, lv->iItem);
                    return 0;
                }
            }
            if (st && nm->idFrom == REGULAR_IDC_REPORT_LIST && nm->code == LVN_COLUMNCLICK) {
                auto* lv = reinterpret_cast<NMLISTVIEW*>(lp);
                sortReportRowsByColumn(st, lv->iSubItem); return 0;
            }
            if (st && nm->idFrom == REGULAR_IDC_REPORT_LIST && nm->code == NM_RCLICK) {
                regularShowReportContextMenu(st, reinterpret_cast<NMITEMACTIVATE*>(lp));
                return 0;
            }
            if (st && nm->idFrom == REGULAR_IDC_REPORT_LIST && nm->code == NM_KILLFOCUS) {
                regularRedrawSelectedListRow(st->reportList); return 0;
            }
            if (nm->idFrom == REGULAR_IDC_REPORT_LIST && nm->code == NM_CUSTOMDRAW) {
                auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(lp);
                if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
                if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                    const int row = static_cast<int>(cd->nmcd.dwItemSpec);
                    if (regularCustomDrawListSelection(cd, st ? st->reportList : nullptr, row))
                        return CDRF_NOTIFYSUBITEMDRAW;
                    return CDRF_NOTIFYSUBITEMDRAW;
                }
                if (cd->nmcd.dwDrawStage == (CDDS_ITEMPREPAINT | CDDS_SUBITEM)) {
                    const int row = static_cast<int>(cd->nmcd.dwItemSpec);
                    if (!regularCustomDrawListSelection(cd, st ? st->reportList : nullptr, row)) {
                        cd->clrTextBk = cd->iSubItem == REGULAR_RIGHT_REPORT_PRINT_COL
                            ? regularReportPrintCellColor(st, row)
                            : regularReportRowColor(st, row);
                        cd->clrText = st && row >= 0 &&
                            row < static_cast<int>(st->reportRows.size()) &&
                            !st->reportRows[static_cast<size_t>(row)].need_inspect &&
                            regularReportUsesEmergencyTextColor(st->reportRows[static_cast<size_t>(row)])
                            ? RGB(0xE6, 0, 0) : RGB(0, 0, 0);
                    }
                    return CDRF_NEWFONT;
                }
            }
            break;
        }
        case WM_NCDESTROY: RemoveWindowSubclass(hwnd, rightPanelProc, sid); break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

// ============================================================================
// Middle panel — tab switching + picture scroll + result list NM_CUSTOMDRAW
// ============================================================================

void showMiddleResultPage(RegularReportState* st) {
    if (!st || !st->middleTab) return;
    const int page = TabCtrl_GetCurSel(st->middleTab);
    const bool showRes = page == 0, showPic = page == 1;
    regularShowManualReviewPage(st, page == REGULAR_MANUAL_REVIEW_TAB && !st->compactAttached);
    const HWND sendButton = GetDlgItem(st->middlePanel, REGULAR_IDC_SEND_REPORT);
    for (HWND c : st->middleResultControls)
        if (IsWindow(c)) ShowWindow(c, showRes && (!st->compactAttached || c == st->resultList || c == sendButton)
                                          ? SW_SHOW : SW_HIDE);
    for (HWND c : st->middlePictureControls)
        if (IsWindow(c)) ShowWindow(c, showPic ? SW_SHOW : SW_HIDE);
    InvalidateRect(st->middlePanel, nullptr, TRUE);
    if (showPic) {
        regularUpdatePictureViewport(st);
        regularQuerySelectedPicture(st, st->selectedReportIndex);
    }
}

LRESULT CALLBACK middlePanelProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                 UINT_PTR sid, DWORD_PTR data) {
    auto* st = reinterpret_cast<RegularReportState*>(data);
    switch (msg) {
        case WM_COMMAND:
            if (st && regularManualReviewCommand(st, wp)) return 0;
            if (st && LOWORD(wp) == REGULAR_IDC_ADD_ITEMS && HIWORD(wp) == BN_CLICKED) {
                regularAddSelectedReportItems(st);
                return 0;
            }
            if (st && LOWORD(wp) == REGULAR_IDC_DELETE_ITEMS && HIWORD(wp) == BN_CLICKED) {
                regularDeleteSelectedReportItems(st);
                return 0;
            }
            if (st && LOWORD(wp) == REGULAR_IDC_SAVE_RESULTS && HIWORD(wp) == BN_CLICKED) {
                regularSaveSelectedReportResults(st);
                return 0;
            }
            if (st && LOWORD(wp) == REGULAR_IDC_SEND_REPORT && HIWORD(wp) == BN_CLICKED) {
                regularSendSelectedReport(st);
                return 0;
            }
            break;
        case WM_NOTIFY: {
            auto* nm = reinterpret_cast<NMHDR*>(lp);
            if (st && nm->idFrom == REGULAR_IDC_MIDDLE_TAB && nm->code == TCN_SELCHANGE) {
                regularFinishResultEdit(st, RegularResultEditExit::leave, false); showMiddleResultPage(st); return 0;
            }
            if (nm->idFrom == REGULAR_IDC_RESULT_LIST && nm->code == NM_CUSTOMDRAW) {
                auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(lp);
                if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
                if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                    if (regularCustomDrawListSelection(cd, st ? st->resultList : nullptr,
                        static_cast<int>(cd->nmcd.dwItemSpec)))
                        return CDRF_NOTIFYSUBITEMDRAW;
                    return CDRF_NOTIFYSUBITEMDRAW;
                }
                if (cd->nmcd.dwDrawStage == (CDDS_ITEMPREPAINT | CDDS_SUBITEM)) {
                    const int row = static_cast<int>(cd->nmcd.dwItemSpec);
                    const auto idx = static_cast<size_t>(cd->nmcd.dwItemSpec);
                    const auto* result = st && idx < st->resultRows.size() ? &st->resultRows[idx] : nullptr;
                    if (!regularCustomDrawListSelection(cd, st ? st->resultList : nullptr, row)) {
                        const bool isResultColumn = cd->iSubItem == REGULAR_RESULT_VALUE_COL;
                        cd->clrTextBk = isResultColumn ? REGULAR_COLOR_WHITE : REGULAR_COLOR_RESULT_SIDE_BG;
                        if (result) {
                            const auto& highlightedItems = st->highlightItemCodes;
                            if (std::find(highlightedItems.begin(), highlightedItems.end(),
                                          result->item_code) != highlightedItems.end()) {
                                cd->clrTextBk = RGB(0xFF, 0xD9, 0x9A);
                                cd->clrText = RGB(0x70, 0x2F, 0x14);
                            } else {
                                if (!isResultColumn && regularResultRowHasCriticalValue(*result))
                                    cd->clrTextBk = REGULAR_COLOR_CRITICAL_FINAL;
                                const COLORREF color = regularResultTextColor(*result);
                                if (color != CLR_INVALID) cd->clrText = color;
                            }
                        }
                    }
                    if (result && matchesStoolResultHighlight(*result)) cd->clrText = RGB(220, 0, 0);
                    return CDRF_NEWFONT;
                }
            }
            if (st && nm->idFrom == REGULAR_IDC_RESULT_LIST && nm->code == NM_KILLFOCUS) {
                regularRedrawSelectedListRow(st->resultList); return 0;
            }
            break;
        }
        case WM_HSCROLL:
            if (st && reinterpret_cast<HWND>(lp) == st->pictureHScroll) {
                SCROLLINFO si{}; si.cbSize = sizeof(si); si.fMask = SIF_ALL;
                GetScrollInfo(st->pictureHScroll, SB_CTL, &si);
                regularScrollPictureViewport(st,
                    regularScrollTargetFromCode(hwnd, LOWORD(wp), si, st->pictureScrollX),
                    st->pictureScrollY);
                return 0;
            }
            break;
        case WM_VSCROLL:
            if (st && reinterpret_cast<HWND>(lp) == st->pictureVScroll) {
                SCROLLINFO si{}; si.cbSize = sizeof(si); si.fMask = SIF_ALL;
                GetScrollInfo(st->pictureVScroll, SB_CTL, &si);
                regularScrollPictureViewport(st, st->pictureScrollX,
                    regularScrollTargetFromCode(hwnd, LOWORD(wp), si, st->pictureScrollY));
                return 0;
            }
            break;
        case WM_NCDESTROY: RemoveWindowSubclass(hwnd, middlePanelProc, sid); break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

// ============================================================================
// Bottom panel proc
// ============================================================================

LRESULT CALLBACK bottomPanelProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                 UINT_PTR sid, DWORD_PTR data) {
    auto* st = reinterpret_cast<RegularReportState*>(data);
    switch (msg) {
        case WM_COMMAND:
            if (st && LOWORD(wp) == REGULAR_IDC_COMPACT) {
                enterCompactMode(st); return 0;
            }
            if (st && LOWORD(wp) == REGULAR_IDC_BOTTOM_AUDIT) {
                regularAuditSelectedReport(st); return 0;
            }
            if (st && LOWORD(wp) == REGULAR_IDC_BOTTOM_MACHINE_1) {
                regularApplyQuickMachine(st, 0); return 0;
            }
            if (st && LOWORD(wp) == REGULAR_IDC_BOTTOM_MACHINE_2) {
                regularApplyQuickMachine(st, 1); return 0;
            }
            if (st && LOWORD(wp) == REGULAR_IDC_BOTTOM_MACHINE_3) {
                regularApplyQuickMachine(st, 2); return 0;
            }
            if (st && LOWORD(wp) == REGULAR_IDC_BOTTOM_REFRESH) {
                if (search::trim(st->selectedMachineCode).empty())
                    MessageBoxW(reportOwner(st), L"请先选择检验仪器。", L"常规报告", MB_ICONWARNING);
                else
                    runReportQuery(st, true);
                return 0;
            }
            if (st && LOWORD(wp) == REGULAR_IDC_BOTTOM_PRINT_BARCODE) {
                if (st->barcodePrintTask.active()) {
                    MessageBoxW(reportOwner(st), L"已有批量条码正在提交到打印队列。",
                                L"常规报告", MB_ICONINFORMATION);
                    return 0;
                }
                const int index = currentReportIndex(st);
                if (index < 0) {
                    MessageBoxW(reportOwner(st), L"请先选择一条报告记录。", L"常规报告",
                                MB_ICONINFORMATION);
                } else {
                    st->contextReportIndex = index;
                    MessageBoxW(reportOwner(st), regularPrintBarcodeForContext(st).c_str(),
                                L"常规报告", MB_ICONINFORMATION);
                }
                return 0;
            }
            if (st && LOWORD(wp) == REGULAR_IDC_BOTTOM_BATCH_PRINT_BARCODE) {
                regularShowBatchBarcodeDialog(st);
                return 0;
            }
            if (st && LOWORD(wp) == REGULAR_IDC_BOTTOM_PREV_REPORT) {
                selectAdjacentReportRow(st, -1); return 0;
            }
            if (st && LOWORD(wp) == REGULAR_IDC_BOTTOM_NEXT_REPORT) {
                selectAdjacentReportRow(st, 1); return 0;
            }
            if (st && LOWORD(wp) == REGULAR_IDC_BOTTOM_GRAPH) {
                regularOpenPicturePopupForSelection(st); return 0;
            }
            if (st && LOWORD(wp) == REGULAR_IDC_BOTTOM_TRACKING) {
                const int index = currentReportIndex(st);
                if (index < 0) {
                    MessageBoxW(reportOwner(st), L"请先选择一条报告记录。", L"追踪", MB_ICONINFORMATION);
                } else {
                    regularShowTrackingWindow(st->hwnd, st->ctx.uiFont, st->reportConnectionString,
                        st->reportRows[static_cast<size_t>(index)],
                        st->selectedRoomCode, regular_machine::query_code(st->selectedMachineCode));
                }
                return 0;
            }
            if (st && LOWORD(wp) == REGULAR_IDC_BOTTOM_TREND) {
                const int index = currentReportIndex(st);
                if (index < 0) {
                    MessageBoxW(reportOwner(st), L"请先选择一条报告记录。", L"趋势图提示", MB_ICONINFORMATION);
                } else {
                    st->contextReportIndex = index;
                    regularShowTrendForContext(st);
                }
                return 0;
            }
            break;
        case WM_NCDESTROY: RemoveWindowSubclass(hwnd, bottomPanelProc, sid); break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

// ============================================================================
// Tab control helpers
// ============================================================================

bool focusLeftTabControl(RegularReportState* st, HWND cur, bool rev) {
    if (!st || st->leftTabControls.empty()) return false;
    auto it = std::find(st->leftTabControls.begin(), st->leftTabControls.end(), cur);
    if (it == st->leftTabControls.end()) return false;
    const int cnt = static_cast<int>(st->leftTabControls.size());
    int idx = static_cast<int>(std::distance(st->leftTabControls.begin(), it));
    for (int s = 0; s < cnt; ++s) {
        idx = rev ? (idx - 1 + cnt) % cnt : (idx + 1) % cnt;
        HWND t = st->leftTabControls[static_cast<size_t>(idx)];
        if (!IsWindow(t) || !IsWindowVisible(t) || !IsWindowEnabled(t)) continue;
        SetFocus(t); SendMessageW(t, EM_SETSEL, 0, -1); return true;
    }
    return false;
}

LRESULT CALLBACK leftTabControlProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                    UINT_PTR sid, DWORD_PTR data) {
    auto* st = reinterpret_cast<RegularReportState*>(data);
    switch (msg) {
        case WM_GETDLGCODE:
            return DefSubclassProc(hwnd, msg, wp, lp) | DLGC_WANTTAB;
        case WM_KEYDOWN:
            if (wp == VK_TAB &&
                focusLeftTabControl(st, hwnd, (GetKeyState(VK_SHIFT) & 0x8000) != 0))
                return 0;
            break;
        case WM_NCDESTROY: RemoveWindowSubclass(hwnd, leftTabControlProc, sid); break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

void registerLeftTabControls(RegularReportState* st, std::initializer_list<HWND> ctrls) {
    if (!st) return;
    for (HWND h : ctrls) {
        if (!h) continue;
        st->leftTabControls.push_back(h);
        SetWindowSubclass(h, leftTabControlProc, REGULAR_LEFT_TAB_SUBCLASS,
                          reinterpret_cast<DWORD_PTR>(st));
    }
}

// ============================================================================
// Sample input proc
// ============================================================================

LRESULT CALLBACK sampleInputProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                 UINT_PTR sid, DWORD_PTR data) {
    auto* st = reinterpret_cast<RegularReportState*>(data);
    switch (msg) {
        case WM_GETDLGCODE:
            return DefSubclassProc(hwnd, msg, wp, lp) | DLGC_WANTALLKEYS;
        case WM_KEYDOWN:
            if (wp == VK_RETURN) { regularSelectReportRowBySampleInput(st); return 0; }
            break;
        case WM_CHAR:
            if (wp == VK_RETURN) return 0;
            break;
        case WM_NCDESTROY: RemoveWindowSubclass(hwnd, sampleInputProc, sid); break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

// ============================================================================
// List helpers
// ============================================================================

void addColumns(HWND list, const ColumnDef* cols, int cnt, HWND scaleHost) {
    for (int i = 0; i < cnt; ++i)
        search::add_list_column(list, cols[i].index, cols[i].title,
                                 S(scaleHost, cols[i].width));
}

void insertTabs(HWND tab, const wchar_t* const* labels, int cnt) {
    TCITEMW item{}; item.mask = TCIF_TEXT;
    for (int i = 0; i < cnt; ++i) {
        item.pszText = const_cast<wchar_t*>(labels[i]);
        TabCtrl_InsertItem(tab, i, &item);
    }
    TabCtrl_SetCurSel(tab, 0);
}

void setCell(HWND list, int row, int col, const wchar_t* text) {
    ListView_SetItemText(list, row, col, const_cast<wchar_t*>(text));
}

void setCell(HWND list, int row, int col, const std::string& text) {
    setCell(list, row, col, search::utf8_to_wide(text).c_str());
}

struct AddReportItemsDialog {
    struct SelectedItem {
        search::ReportItemSelection key;
        std::string group_name;
        search::ReportItemOption item;
    };

    std::string connection;
    std::string rep_no;
    std::string machine_code;
    std::vector<search::ReportItemGroup> groups;
    std::vector<search::ReportItemOption> options;
    std::vector<SelectedItem> selected;
    int option_group = -1;
};

void insertAddItemRow(HWND list, int row, std::initializer_list<std::string> cells) {
    auto cell = cells.begin();
    std::wstring first = search::utf8_to_wide(*cell++);
    LVITEMW item{};
    item.mask = LVIF_TEXT;
    item.iItem = row;
    item.pszText = first.data();
    const int inserted = ListView_InsertItem(list, &item);
    if (inserted < 0) return;
    for (int column = 1; cell != cells.end(); ++column, ++cell) {
        setCell(list, inserted, column, *cell);
    }
}

void updateAddItemDialog(HWND hwnd, const AddReportItemsDialog& state) {
    const bool has_options = !state.options.empty();
    EnableWindow(GetDlgItem(hwnd, IDC_ADD_ITEM_ONE), has_options);
    EnableWindow(GetDlgItem(hwnd, IDC_ADD_ITEM_ALL), has_options);
    const bool has_selected = !state.selected.empty();
    EnableWindow(GetDlgItem(hwnd, IDC_REMOVE_ITEM_ONE), has_selected);
    EnableWindow(GetDlgItem(hwnd, IDC_REMOVE_ITEM_ALL), has_selected);
    EnableWindow(GetDlgItem(hwnd, IDOK), has_selected && state.option_group >= 0);
    const std::wstring text = L"已选项目 " + std::to_wstring(state.selected.size()) + L" 项";
    SetDlgItemTextW(hwnd, IDC_ADD_ITEM_STATUS, text.c_str());
}

void showAddItemSelection(HWND hwnd, const AddReportItemsDialog& state) {
    const HWND list = GetDlgItem(hwnd, IDC_ADD_ITEM_SELECTED);
    ListView_DeleteAllItems(list);
    for (size_t i = 0; i < state.selected.size(); ++i) {
        const auto& row = state.selected[i];
        insertAddItemRow(list, static_cast<int>(i),
                         {row.group_name, row.item.code, row.item.name, row.item.result, row.item.unit});
    }
    updateAddItemDialog(hwnd, state);
}

void loadAddItemOptions(HWND hwnd, AddReportItemsDialog& state, int group_index) {
    if (group_index < 0 || group_index >= static_cast<int>(state.groups.size()) ||
        state.option_group == group_index) return;
    state.option_group = -1;
    const HWND list = GetDlgItem(hwnd, IDC_ADD_ITEM_OPTIONS);
    ListView_DeleteAllItems(list);
    std::string error;
    if (!search::query_report_item_options(state.connection, state.groups[group_index].code,
                                           state.options, error)) {
        state.options.clear();
        updateAddItemDialog(hwnd, state);
        MessageBoxW(hwnd, L"读取项目明细失败，请重新选择组合项目。", L"添加验单项目", MB_ICONWARNING);
        return;
    }
    state.option_group = group_index;
    for (size_t i = 0; i < state.options.size(); ++i) {
        const auto& item = state.options[i];
        insertAddItemRow(list, static_cast<int>(i), {item.code, item.name, item.result, item.unit});
    }
    updateAddItemDialog(hwnd, state);
}

INT_PTR CALLBACK addReportItemsDialogProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* state = reinterpret_cast<AddReportItemsDialog*>(GetWindowLongPtrW(hwnd, DWLP_USER));
    if (msg == WM_INITDIALOG) {
        state = reinterpret_cast<AddReportItemsDialog*>(lp);
        SetWindowLongPtrW(hwnd, DWLP_USER, reinterpret_cast<LONG_PTR>(state));
        SetWindowTextW(hwnd, L"添加验单项目");
        SetDlgItemTextW(hwnd, IDC_ADD_ITEM_GROUP_LABEL, L"验单项目");
        SetDlgItemTextW(hwnd, IDC_ADD_ITEM_OPTIONS_LABEL, L"项目明细");
        SetDlgItemTextW(hwnd, IDC_ADD_ITEM_SELECTED_LABEL, L"所选项目");
        SetDlgItemTextW(hwnd, IDOK, L"确定(&Q)");
        SetDlgItemTextW(hwnd, IDCANCEL, L"退出(&C)");
        const HWND groups = GetDlgItem(hwnd, IDC_ADD_ITEM_GROUPS);
        const HWND options = GetDlgItem(hwnd, IDC_ADD_ITEM_OPTIONS);
        const HWND selected = GetDlgItem(hwnd, IDC_ADD_ITEM_SELECTED);
        for (HWND list : {groups, options, selected}) {
            ListView_SetExtendedListViewStyle(list,
                LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
        }
        const ColumnDef group_columns[] = {
            {0, L"项目名称", 115}, {1, L"项目代码", 65}, {2, L"专业组", 55},
            {3, L"仪器代码", 65}, {4, L"标本代码", 65},
        };
        const ColumnDef option_columns[] = {
            {0, L"项目代码", 67}, {1, L"项目名称", 114}, {2, L"默认结果", 69}, {3, L"单位", 55},
        };
        const ColumnDef selected_columns[] = {
            {0, L"组合项目", 82}, {1, L"项目代码", 66}, {2, L"项目名称", 88},
            {3, L"默认结果", 66}, {4, L"单位", 54},
        };
        addColumns(groups, group_columns, static_cast<int>(std::size(group_columns)), hwnd);
        addColumns(options, option_columns, static_cast<int>(std::size(option_columns)), hwnd);
        addColumns(selected, selected_columns, static_cast<int>(std::size(selected_columns)), hwnd);
        for (size_t i = 0; i < state->groups.size(); ++i) {
            const auto& group = state->groups[i];
            insertAddItemRow(groups, static_cast<int>(i),
                             {group.name, group.code, group.room_code, group.machine_code, group.sample_code});
        }
        ListView_SetItemState(groups, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        return TRUE;
    }
    if (!state) return FALSE;
    if (msg == WM_NOTIFY) {
        const auto* header = reinterpret_cast<NMHDR*>(lp);
        if (header->idFrom == IDC_ADD_ITEM_GROUPS && header->code == LVN_ITEMCHANGED) {
            const auto* change = reinterpret_cast<NMLISTVIEW*>(lp);
            if ((change->uNewState & LVIS_SELECTED) && !(change->uOldState & LVIS_SELECTED)) {
                loadAddItemOptions(hwnd, *state, change->iItem);
            }
            return TRUE;
        }
        if (header->code == NM_DBLCLK) {
            const auto* click = reinterpret_cast<NMITEMACTIVATE*>(lp);
            if (click->iItem >= 0 && header->idFrom == IDC_ADD_ITEM_GROUPS) {
                SendMessageW(hwnd, WM_COMMAND, IDC_ADD_ITEM_ALL, 0);
                return TRUE;
            }
            if (click->iItem >= 0 && header->idFrom == IDC_ADD_ITEM_OPTIONS) {
                SendMessageW(hwnd, WM_COMMAND, IDC_ADD_ITEM_ONE, 0);
                return TRUE;
            }
        }
    }
    if (msg == WM_CLOSE || (msg == WM_COMMAND && LOWORD(wp) == IDCANCEL)) {
        EndDialog(hwnd, IDCANCEL);
        return TRUE;
    }
    if (msg != WM_COMMAND) return FALSE;

    switch (LOWORD(wp)) {
        case IDC_ADD_ITEM_ONE:
        case IDC_ADD_ITEM_ALL: {
            if (state->option_group < 0) return TRUE;
            const auto& group = state->groups[state->option_group];
            const HWND list = GetDlgItem(hwnd, IDC_ADD_ITEM_OPTIONS);
            for (size_t i = 0; i < state->options.size(); ++i) {
                if (LOWORD(wp) == IDC_ADD_ITEM_ONE &&
                    !ListView_GetItemState(list, static_cast<int>(i), LVIS_SELECTED)) continue;
                const auto& item = state->options[i];
                const bool exists = std::any_of(state->selected.begin(), state->selected.end(),
                    [&](const AddReportItemsDialog::SelectedItem& row) { return row.key.item_code == item.code; });
                if (!exists)
                    state->selected.push_back({{group.code, item.code, item.result}, group.name, item});
            }
            showAddItemSelection(hwnd, *state);
            return TRUE;
        }
        case IDC_REMOVE_ITEM_ONE: {
            const HWND list = GetDlgItem(hwnd, IDC_ADD_ITEM_SELECTED);
            for (int i = static_cast<int>(state->selected.size()) - 1; i >= 0; --i) {
                if (ListView_GetItemState(list, i, LVIS_SELECTED)) {
                    state->selected.erase(state->selected.begin() + i);
                }
            }
            showAddItemSelection(hwnd, *state);
            return TRUE;
        }
        case IDC_REMOVE_ITEM_ALL:
            state->selected.clear();
            showAddItemSelection(hwnd, *state);
            return TRUE;
        case IDOK: {
            if (state->selected.empty() || state->option_group < 0) return TRUE;
            std::vector<search::ReportItemSelection> items;
            items.reserve(state->selected.size());
            for (const auto& row : state->selected) items.push_back(row.key);
            search::AddReportItemsStatus status{};
            std::string error;
            const HCURSOR cursor = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
            const bool ok = search::add_report_items(state->connection, state->rep_no, state->machine_code,
                state->groups[state->option_group], items, status, error);
            SetCursor(cursor);
            if (!ok) {
                LOG_WARN("regular_report add items failed: " + error);
                const auto message = L"保存新增项目失败。\r\n\r\n" + search::utf8_to_wide(error);
                MessageBoxW(hwnd, message.c_str(), L"添加验单项目", MB_ICONWARNING);
                return TRUE;
            }
            using Status = search::AddReportItemsStatus;
            if (status == Status::saved) {
                EndDialog(hwnd, IDOK);
                return TRUE;
            }
            const wchar_t* message = L"所选项目已在当前验单中。";
            if (status == Status::report_unavailable) {
                message = L"验单状态已变化，请刷新后重试。";
            } else if (status == Status::catalog_changed) {
                message = L"项目配置已变化，请重新打开选择窗口。";
            }
            MessageBoxW(hwnd, message, L"添加验单项目", MB_ICONINFORMATION);
            if (status != Status::no_new_items) EndDialog(hwnd, IDCANCEL);
            return TRUE;
        }
    }
    return FALSE;
}

void regularAddSelectedReportItems(RegularReportState* st) {
    const HWND window = st->hwnd;
    const HWND owner = GetAncestor(window, GA_ROOT);
    const int index = st->reportList ? ListView_GetNextItem(st->reportList, -1, LVNI_SELECTED) : -1;
    if (index < 0 || index >= static_cast<int>(st->reportRows.size())) {
        MessageBoxW(owner, L"请先选择需要添加项目的验单。", L"添加验单项目", MB_ICONINFORMATION);
        return;
    }
    const auto& report = st->reportRows[index];
    if (report.conf != "F" || report.chk_flag == "T") {
        MessageBoxW(owner, report.conf == "S" ? L"结果已经发送，不能添加项目。" :
                    L"结果已经审核，不能添加项目。", L"添加验单项目", MB_ICONINFORMATION);
        return;
    }
    AddReportItemsDialog state;
    state.connection = st->reportConnectionString;
    state.rep_no = report.rep_no;
    state.machine_code = report.mach_code;
    std::string error;
    if (!search::query_report_item_groups(state.connection, state.machine_code, state.groups, error)) {
        LOG_WARN("regular_report item groups failed: " + error);
        MessageBoxW(owner, L"读取组合项目失败，请刷新验单后重试。", L"添加验单项目", MB_ICONWARNING);
        return;
    }
    if (state.groups.empty()) {
        MessageBoxW(owner, L"当前仪器没有可添加的组合项目。", L"添加验单项目", MB_ICONINFORMATION);
        return;
    }
    const auto result = DialogBoxParamW(GetModuleHandleW(nullptr),
        MAKEINTRESOURCEW(IDD_REGULAR_REPORT_ADD_ITEMS), owner, addReportItemsDialogProc,
        reinterpret_cast<LPARAM>(&state));
    if (result == -1) {
        MessageBoxW(owner, L"无法打开项目选择窗口。", L"添加验单项目", MB_ICONERROR);
    } else if (result == IDOK && GetPropW(window, REGULAR_REPORT_PROP_STATE) == st) {
        regularFinishResultEdit(st, RegularResultEditExit::discard, false);
        runReportQuery(st, true);
    }
}

std::string reportWorkstationMac() {
    ULONG size = 0;
    if (GetAdaptersInfo(nullptr, &size) != ERROR_BUFFER_OVERFLOW) return {};
    std::vector<BYTE> buffer(size);
    auto* adapter = reinterpret_cast<IP_ADAPTER_INFO*>(buffer.data());
    if (GetAdaptersInfo(adapter, &size) != ERROR_SUCCESS) return {};
    for (; adapter; adapter = adapter->Next) {
        if (adapter->AddressLength != 6) continue;
        std::string mac;
        const char hex[] = "0123456789ABCDEF";
        for (UINT i = 0; i < adapter->AddressLength; ++i) {
            const BYTE byte = adapter->Address[i];
            if (!mac.empty()) mac += '-';
            mac += hex[byte >> 4];
            mac += hex[byte & 0x0f];
        }
        return mac;
    }
    return {};
}

const wchar_t* reportDeletionStatusMessage(search::ReportItemDeleteStatus status) {
    using Status = search::ReportItemDeleteStatus;
    switch (status) {
        case Status::sent: return L"结果已经发送，不能删除项目。";
        case Status::audited: return L"系统设置不允许删除已审核验单的项目。";
        case Status::past_day: return L"只能删除当天审核的验单项目。";
        case Status::changed: return L"项目范围或设置已变化，请刷新后重新确认。";
        default: return L"验单状态已变化，请刷新后重试。";
    }
}

void regularDeleteSelectedReportItems(RegularReportState* st) {
    if (app::window_task_detail::sessionSuspended()) return;
    using Scope = search::ReportItemDeleteScope;
    using Status = search::ReportItemDeleteStatus;
    const HWND window = st->hwnd;
    const HWND owner = GetAncestor(window, GA_ROOT);
    const int report_index = ListView_GetNextItem(st->reportList, -1, LVNI_SELECTED);
    const int item_index = ListView_GetNextItem(st->resultList, -1, LVNI_SELECTED);
    if (report_index < 0 || report_index >= static_cast<int>(st->reportRows.size()) ||
        item_index < 0 || item_index >= static_cast<int>(st->resultRows.size()) ||
        st->resultCache.current != regular_comparison::LoadPhase::Ready ||
        !st->resultCache.key || *st->resultCache.key != reportCacheKey(st, report_index)) {
        MessageBoxW(owner, L"请先选中验单及要删除的结果项目。", L"删除项目", MB_ICONINFORMATION);
        return;
    }
    const auto& report = st->reportRows[report_index];
    const RegularReportState::ResultDraftKey draft_key{st->reportConnectionString, report.rep_no};
    const auto& item = st->resultRows[item_index];
    const search::ReportItemDeleteTarget target{report.rep_no, item.entry_id, item.item_code, item.group_code};
    const std::wstring item_name = search::utf8_to_wide(item.item_name.empty() ? item.item_code : item.item_name);
    const std::wstring group_name = search::utf8_to_wide(
        item.group_name.empty() ? item.group_code : item.group_name);
    const auto connection = st->reportConnectionString;
    const auto employee = st->ctx.employee_id;
    const auto mac = reportWorkstationMac();
    search::ReportItemDeletePreview preview;
    std::string error;
    if (!search::preview_report_item_deletion(connection, target, mac, preview, error)) {
        LOG_WARN("regular_report preview deletion failed: " + error);
        const auto message = L"读取删除范围失败。\r\n\r\n" + search::utf8_to_wide(error);
        MessageBoxW(owner, message.c_str(), L"删除项目", MB_ICONWARNING);
        return;
    }
    if (preview.status != Status::ready) {
        MessageBoxW(owner, reportDeletionStatusMessage(preview.status), L"删除项目", MB_ICONINFORMATION);
        return;
    }

    constexpr int delete_item = 1001;
    constexpr int delete_group = 1002;
    const auto item_button = L"删除项目（" + std::to_wstring(preview.item_entries.size()) + L" 条）";
    const auto group_button = L"删除组合（" + std::to_wstring(preview.group_entries.size()) + L" 条）";
    const bool allow_group = !preview.group_entries.empty();
    std::wstring content = L"项目【" + item_name + L"】";
    if (allow_group) content += L"\r\n组合【" + group_name + L"】";
    if (preview.item_entries.size() > 1) content += L"\r\n删除项目会删除本验单内全部同码明细。";
    const TASKDIALOG_BUTTON buttons[] = {{delete_item, item_button.c_str()}, {delete_group, group_button.c_str()}};
    TASKDIALOGCONFIG dialog{};
    dialog.cbSize = sizeof(dialog);
    dialog.hwndParent = owner;
    dialog.dwFlags = static_cast<TASKDIALOG_FLAGS>(
        TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW);
    dialog.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    dialog.pszWindowTitle = L"删除项目";
    dialog.pszMainIcon = TD_WARNING_ICON;
    dialog.pszMainInstruction = L"请选择要删除的范围";
    dialog.pszContent = content.c_str();
    dialog.cButtons = allow_group ? 2 : 1;
    dialog.pButtons = buttons;
    dialog.nDefaultButton = IDCANCEL;
    int choice = IDCANCEL;
    if (FAILED(TaskDialogIndirect(&dialog, &choice, nullptr, nullptr))) {
        MessageBoxW(owner, L"无法打开删除确认窗口。", L"删除项目", MB_ICONERROR);
        return;
    }
    if ((choice != delete_item && choice != delete_group) ||
        GetPropW(window, REGULAR_REPORT_PROP_STATE) != st ||
        app::window_task_detail::sessionSuspended() || st->reportConnectionString != connection) return;

    const bool group = choice == delete_group;
    const auto& entries = group ? preview.group_entries : preview.item_entries;
    Status status{};
    if (!search::delete_report_items(connection, target, mac, group ? Scope::group : Scope::item,
                                     entries, status, error)) {
        LOG_WARN("regular_report delete items failed: " + error);
        const auto message = L"删除项目失败。\r\n\r\n" + search::utf8_to_wide(error);
        MessageBoxW(owner, message.c_str(), L"删除项目", MB_ICONERROR);
        return;
    }
    if (status != Status::saved) {
        MessageBoxW(owner, reportDeletionStatusMessage(status), L"删除项目", MB_ICONINFORMATION);
        return;
    }
    LOG_INFO("regular_report deleted rep_no=" + target.rep_no +
             (group ? " group_code=" + target.group_code : " item_code=" + target.item_code) +
             " rows=" + std::to_string(entries.size()) + " employee_id=" + std::to_string(employee));
    if (auto draft = st->resultDrafts.find(draft_key); draft != st->resultDrafts.end()) {
        for (const auto& id : entries) draft->second.erase(id);
        if (draft->second.empty()) st->resultDrafts.erase(draft);
    }
    regularFinishResultEdit(st, RegularResultEditExit::discard, false);
    runReportQuery(st, true);
}

bool isCurrentResultReport(HWND window, const RegularReportState* st,
                           const RegularReportState::ResultDraftKey& key) {
    if (GetPropW(window, REGULAR_REPORT_PROP_STATE) != st ||
        app::window_task_detail::sessionSuspended()) return false;
    const int index = ListView_GetNextItem(st->reportList, -1, LVNI_SELECTED);
    return index >= 0 && index < static_cast<int>(st->reportRows.size()) &&
           st->reportConnectionString == key.first &&
           st->reportRows[index].rep_no == key.second &&
           st->resultCache.current == regular_comparison::LoadPhase::Ready &&
           st->resultCache.key && *st->resultCache.key == reportCacheKey(st, index);
}

bool saveResultChanges(RegularReportState* st, const RegularReportState::ResultDraftKey& key,
                       const std::vector<search::ReportResultChange>& changes,
                       bool wholeReport, search::SaveReportResultsOutcome& outcome) {
    using Status = search::SaveReportResultsStatus;
    const HWND window = st->hwnd;
    const HWND owner = GetAncestor(reportOwner(st), GA_ROOT);
    search::SaveReportResultsOptions options{
        std::to_string(st->ctx.employee_id), search::wide_to_utf8(st->ctx.employee_name), {}, wholeReport};
    std::string error;
    const auto save = [&]() {
        const HCURSOR previous_cursor = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
        const bool ok = search::save_report_results(key.first, key.second, changes, options, outcome, error);
        SetCursor(previous_cursor);
        return ok;
    };
    bool ok = save();
    if (ok && outcome.status == Status::inspection_prompt) {
        const int response = MessageBoxW(owner,
            L"有修改结果超过复检参考范围。是否在保存时标记为需要复检？",
            L"复检提示", MB_YESNOCANCEL | MB_DEFBUTTON3 | MB_ICONWARNING);
        if ((response != IDYES && response != IDNO) ||
            !isCurrentResultReport(window, st, key)) return false;
        options.mark_for_inspection = response == IDYES;
        ok = save();
    }
    if (!ok) {
        LOG_WARN("regular_report save results failed: " + error);
        const auto message = L"保存结果失败，输入已保留。\r\n\r\n" + search::utf8_to_wide(error);
        MessageBoxW(owner, message.c_str(), L"保存检验结果", MB_ICONERROR);
        return false;
    }
    return true;
}

void showResultSaveNotice(HWND owner, const search::SaveReportResultsOutcome& outcome) {
    std::wstring notice;
    if (!outcome.skipped_formula_items.empty()) {
        notice = L"结果已保存。以下计算项目未重算，请核对公式及输入：";
        for (const auto& code : outcome.skipped_formula_items)
            notice += L" " + search::utf8_to_wide(code);
    }
    if (outcome.critical) {
        if (!notice.empty()) notice += L"\r\n";
        notice += L"当前验单存在危急值，请核对危急值结果。";
    }
    if (!notice.empty()) MessageBoxW(owner, notice.c_str(), L"保存检验结果", MB_ICONWARNING);
}

void regularSaveSelectedReportResults(RegularReportState* st) {
    if (app::window_task_detail::sessionSuspended()) return;
    using Status = search::SaveReportResultsStatus;
    const HWND window = st->hwnd;
    const HWND owner = GetAncestor(window, GA_ROOT);
    regularFinishResultEdit(st, RegularResultEditExit::leave, false);
    const int index = ListView_GetNextItem(st->reportList, -1, LVNI_SELECTED);
    if (index < 0 || index >= static_cast<int>(st->reportRows.size()) || st->resultRows.empty() ||
        st->resultCache.current != regular_comparison::LoadPhase::Ready || !st->resultCache.key ||
        *st->resultCache.key != reportCacheKey(st, index)) {
        MessageBoxW(owner, L"请先加载需要保存结果的验单。", L"保存检验结果", MB_ICONINFORMATION);
        return;
    }
    const RegularReportState::ResultDraftKey key{st->reportConnectionString, st->reportRows[index].rep_no};
    std::vector<search::ReportResultChange> changes;
    if (const auto draft = st->resultDrafts.find(key); draft != st->resultDrafts.end()) {
        changes.reserve(draft->second.size());
        for (const auto& entry : draft->second) changes.push_back(entry.second);
    }
    search::SaveReportResultsOutcome outcome;
    if (!saveResultChanges(st, key, changes, true, outcome)) return;
    switch (outcome.status) {
        case Status::saved: {
            st->resultDrafts.erase(key);
            runReportQuery(st, true);
            showResultSaveNotice(owner, outcome);
            return;
        }
        case Status::unchanged:
            return;
        case Status::read_only:
            MessageBoxW(owner, L"验单已审核或发送，不能保存结果修改。", L"保存检验结果", MB_ICONINFORMATION);
            return;
        case Status::conflict:
            if (MessageBoxW(owner,
                    L"数据库中的结果已变化，本次未保存。是否放弃当前验单的本地修改并刷新？",
                    L"保存检验结果", MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING) == IDYES &&
                GetPropW(window, REGULAR_REPORT_PROP_STATE) == st) {
                st->resultDrafts.erase(key);
                runReportQuery(st, true);
            }
            return;
        case Status::unavailable:
            MessageBoxW(owner, L"验单已不可用，本次输入仍保留。", L"保存检验结果", MB_ICONWARNING);
            return;
        case Status::inspection_prompt:
            return;
    }
}

void setCellIfChanged(HWND list, int row, int col, const std::wstring& text) {
    wchar_t cur[2048]{};
    ListView_GetItemText(list, row, col, cur, static_cast<int>(std::size(cur)));
    if (text != cur) setCell(list, row, col, text.c_str());
}

// ============================================================================
// Column seeding
// ============================================================================

void seedLists(RegularReportState* st) {
    const ColumnDef resCols[] = {
        {0, L"", 44}, {1, L"组合项目", 82}, {2, L"英文", 72},
        {3, L"项目名称", 132}, {4, L"结果", 96}, {5, L"偏", 36},
        {6, L"参考区间", 112}, {7, L"单位", 76}, {8, L"说明", 96},
    };
    addColumns(st->resultList, resCols,
               static_cast<int>(sizeof(resCols) / sizeof(resCols[0])), st->resultList);

    constexpr ColumnDef rptCols[] = {
        {REGULAR_RIGHT_REPORT_SAMPLE_COL, L"样本号", 58},
        {REGULAR_RIGHT_REPORT_NAME_COL, L"姓名", 70}, {2, L"性别", 36},
        {3, L"年龄", 66}, {4, L"医嘱内容", 110}, {5, L"科室代码", 78},
        {6, L"床号", 46}, {REGULAR_RIGHT_REPORT_PRINT_COL, L"打印", 64}, {8, L"病人类型", 84},
        {9, L"检验者", 92}, {10, L"项目名称", 120}, {11, L"验单号", 96},
        {12, L"审核", 58}, {13, L"确认", 58}, {14, L"条形码", 96},
        {15, L"检验仪器", 92}, {16, L"标本", 58}, {17, L"备注", 120},
        {18, L"审核", 82}, {19, L"开单日期", 128}, {20, L"签收时间", 128},
        {21, L"检验日期", 128}, {22, L"报告时间", 128}, {23, L"费用", 72},
        {24, L"医生代号", 82}, {25, L"临床诊断", 150}, {26, L"病人号", 96},
        {27, L"上机时间", 128}, {28, L"电话", 110},
    };
    static_assert(std::size(rptCols) == REGULAR_REPORT_COLUMN_COUNT);
    addColumns(st->reportList, rptCols, REGULAR_REPORT_COLUMN_COUNT, st->reportList);
}

// ============================================================================
// Panel creation
// ============================================================================

void createLeftPanel(HWND parent, RegularReportState* st) {
    HWND p = st->leftContent;
    auto add = [&](HWND h) { st->leftControls.push_back(h); return h; };
    auto x = [&](int v) { return S(parent, v); };
    auto y = [&](int v) { return S(parent, v); };
    RECT prc{};
    if (st->leftPanel) GetClientRect(st->leftPanel, &prc);
    const int scrollW = GetSystemMetrics(SM_CXVSCROLL);
    const float sc = std::max(0.1f, search::dpi_scale_factor(parent));
    const int panelPxW = prc.right > prc.left
        ? static_cast<int>(prc.right - prc.left) : S(parent, REGULAR_LEFT_PANEL_MIN_W);
    const int panelLogicalW = static_cast<int>(std::max(0, panelPxW - scrollW) / sc);
    const int gx = 8, innerPad = 6;
    const int lw = regularLeftLabelWidth(parent, st->ctx.uiFont);
    const int gw = std::max(240, panelLogicalW - gx - 8);
    const int gr = gx + gw - innerPad;
    const int ix = std::max(gx + innerPad + lw + 4, gx + innerPad + 54);
    const int lx = std::max(gx + innerPad, ix - lw - 4);
    const int fiw = std::max(120, gr - ix);
    const int rew = 72, rex = gr - rew;
    const int nrew = 48, nrex = gr - nrew;
    const int rlw = regularRightLabelWidth(parent, st->ctx.uiFont);
    const int rlx = rex - rlw - 4, nrlx = nrex - rlw - 4;
    const int lsw = std::max(42, rlx - ix - 8);
    const int nlsw = std::max(42, nrlx - ix - 8);
    const int fh = regularFontLogicalHeight(parent, st->ctx.uiFont);
    const int lh = std::max(24, fh + 4), eh = std::max(22, fh + 8);
    const int bh = std::max(26, fh + 10), cih = std::max(18, fh + 6);
    const int rs = std::max(34, eh + 10);
    const int gtp = std::max(14, fh), gbp = 4;
    const int gg = std::max(6, fh / 3 + 2);

    auto fitW = [&](int px, int req, int minW = 20) {
        return std::max(minW, std::min(req, gr - px));
    };
    auto grp = [&](const wchar_t* t, int px, int py, int w, int h) {
        st->leftGroupFrames.push_back({RECT{x(px), y(py), x(px + w), y(py + h)}, t});
    };
    auto lbl = [&](const wchar_t* t, int px, int py, int w, int h = 24,
                   DWORD s = SS_RIGHT | SS_CENTERIMAGE | SS_ENDELLIPSIS) {
        HWND hw = makeStatic(p, t, x(px), y(py), x(fitW(px, w, 16)), x(std::max(h, lh)), s | SS_CENTERIMAGE);
        SetPropW(hw, L"RegularLeftLabel", reinterpret_cast<HANDLE>(1)); add(hw); return hw;
    };
    auto edt = [&](const wchar_t* t, int px, int py, int w, int h = 24, DWORD e = ES_AUTOHSCROLL) {
        bool ml = (e & ES_MULTILINE) != 0;
        HWND hw = makeEdit(p, t, x(px), y(py), x(fitW(px, w, 24)), x(ml ? std::max(h, eh) : eh), e | ES_CENTER);
        add(hw); return hw;
    };
    auto btn = [&](const wchar_t* t, int px, int py, int w, int h, int id = 0) {
        HWND hw = makeButton(p, id, t, x(px), y(py), x(fitW(px, w, 22)), x(std::max(h, bh)));
        add(hw); return hw;
    };
    auto cbo = [&](const wchar_t* t, int px, int py, int w, int h) {
        HWND hw = makeCombo(p, t, x(px), y(py), x(fitW(px, w, 42)), x(std::max(h, cih * 5)));
        SendMessageW(hw, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), x(cih));
        SendMessageW(hw, CB_SETITEMHEIGHT, 0, x(cih));
        add(hw); return hw;
    };
    auto cbx = [&](int px, int py, int w, int h) {
        HWND hw = CreateWindowExW(0, L"BUTTON", L"",
            WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | BS_CHECKBOX | BS_RIGHTBUTTON,
            x(px), y(py), x(fitW(px, w, 16)), x(std::max(h, eh)),
            p, nullptr, GetModuleHandleW(nullptr), nullptr);
        add(hw); return hw;
    };
    auto dtp = [&](int px, int py, int w, int h, const wchar_t* fmt, const SYSTEMTIME* v, int id = 0) {
        HWND hw = makeDatePicker(p, x(px), y(py), x(fitW(px, w, 80)), x(std::max(h, eh)), fmt, v, id);
        add(hw); return hw;
    };

    const int fgtp = std::max(10, fh * 2 / 3 + 2);
    int gy = fgtp;
    auto rowY = [&](int i) { return gy + gtp + i * rs; };
    auto gh = [&](int rows) { return gtp + std::max(0, rows - 1) * rs + eh + gbp; };

    // 标本信息
    const int sRows = 7, sH = gh(sRows);
    grp(L"标本信息", gx, gy, gw, sH);
    st->selectedMachineCode.clear(); st->selectedRoomCode.clear();
    lbl(L"检验仪器", lx, rowY(0), lw);
    const int pbw = 34, pbx = gr - pbw;
    st->machineEdit = edt(L"", ix, rowY(0) - 2, std::max(80, pbx - ix - 6), eh, ES_CENTER | ES_READONLY);
    st->machinePickerButton = btn(L"...", pbx, rowY(0) - 2, pbw, bh, REGULAR_IDC_MACHINE_PICKER_BUTTON);
    lbl(L"组合项目", lx, rowY(1), lw); st->groupEdit = edt(L"", ix, rowY(1) - 2, fiw, eh, ES_CENTER | ES_READONLY);
    lbl(L"标本", lx, rowY(2), lw); st->sampleEdit = edt(L"", ix, rowY(2) - 2, fiw, eh, ES_CENTER | ES_READONLY);
    lbl(L"检验单号", lx, rowY(3), lw); st->reportNoEdit = edt(L"", ix, rowY(3) - 2, nlsw, eh, ES_CENTER | ES_READONLY);
    lbl(L"样本号", nrlx, rowY(3), rlw); st->operNoEdit = edt(L"", nrex, rowY(3) - 2, nrew, eh, ES_CENTER);
    SetWindowSubclass(st->operNoEdit, sampleInputProc, REGULAR_SAMPLE_INPUT_SUBCLASS, reinterpret_cast<DWORD_PTR>(st));
    lbl(L"病人类型", lx, rowY(4), lw);
    const int ucw = 20, ucg = -12, ucx = nrlx - ucw - ucg;
    const int ptw = std::max(42, ucx - ix - 6);
    st->patientTypeCombo = cbo(L"", ix, rowY(4) - 2, ptw, cih * 5);
    st->urgentCheck = cbx(ucx, rowY(4) - 2, ucw, eh + 2);
    st->urgentLabel = lbl(L"急诊", nrlx, rowY(4), rlw);
    SetPropW(st->urgentLabel, L"RegularEmergencyLabel", reinterpret_cast<HANDLE>(1));
    st->urgentEdit = edt(L"", nrex, rowY(4) - 2, nrew, eh);
    lbl(L"条形码", lx, rowY(5), lw); st->barcodeEdit = edt(L"", ix, rowY(5) - 2, fiw, eh, ES_CENTER);
    lbl(L"病人号", lx, rowY(6), lw); st->regNoEdit = edt(L"", ix, rowY(6) - 2, fiw, eh);

    // 病人信息
    gy += sH + gg;
    const int pRows = 6, pH = gh(pRows);
    grp(L"病人信息", gx, gy, gw, pH);
    lbl(L"姓名", lx, rowY(0), lw); st->patientNameEdit = edt(L"", ix, rowY(0) - 2, lsw + 6, eh);
    lbl(L"性别", nrlx, rowY(0), rlw); st->sexEdit = edt(L"", nrex, rowY(0) - 2, nrew, eh);
    lbl(L"年龄", lx, rowY(1), lw);
    const int auw = 52, aux = std::max(ix + 54, nrlx - auw - 4);
    st->ageEdit = edt(L"", ix, rowY(1) - 2, std::max(48, aux - ix - 4), eh);
    st->ageUnitCombo = cbo(L"岁", aux, rowY(1) - 2, auw, cih * 5);
    regularFillAgeUnitCombo(st->ageUnitCombo);
    lbl(L"床号", nrlx, rowY(1), rlw); st->bedEdit = edt(L"", nrex, rowY(1) - 2, nrew, eh);
    lbl(L"电话", lx, rowY(2), lw); st->phoneEdit = edt(L"", ix, rowY(2) - 2, fiw, eh, ES_CENTER);
    lbl(L"临床科室", lx, rowY(3), lw); st->deptEdit = edt(L"", ix, rowY(3) - 2, fiw, eh);
    lbl(L"临床诊断", lx, rowY(4), lw); st->diagEdit = edt(L"", ix, rowY(4) - 2, fiw, eh, ES_CENTER);
    lbl(L"申请医生", lx, rowY(5), lw); st->reqDoctorEdit = edt(L"", ix, rowY(5) - 2, lsw + 6, eh, ES_CENTER);
    lbl(L"费用", rlx, rowY(5), rlw); st->feeEdit = edt(L"", rex, rowY(5) - 2, rew, eh, ES_CENTER);

    // 验单信息
    gy += pH + gg;
    const int oRows = 8, oH = gh(oRows);
    grp(L"验单信息", gx, gy, gw, oH);
    lbl(L"检验者", lx, rowY(0), lw); st->testerEdit = edt(L"", ix, rowY(0) - 2, lsw + 6, eh, ES_CENTER | ES_READONLY);
    lbl(L"审核", rlx, rowY(0), rlw); st->auditEdit = edt(L"", rex, rowY(0) - 2, rew, eh, ES_CENTER | ES_READONLY);
    lbl(L"备注", lx, rowY(1), lw); st->noteCodeEdit = edt(L"", ix, rowY(1) - 2, 42, eh);
    st->noteEdit = edt(L"", ix + 48, rowY(1) - 2, std::max(80, gr - ix - 48), eh);
    lbl(L"申请日期", lx, rowY(2), lw); st->applyDatePicker = dtp(ix, rowY(2) - 2, fiw, eh, L"yyyy-MM-dd HH:mm", nullptr);
    lbl(L"签收时间", lx, rowY(3), lw); st->receiveDatePicker = dtp(ix, rowY(3) - 2, fiw, eh, L"yyyy-MM-dd HH:mm:ss", nullptr);
    lbl(L"上机时间", lx, rowY(4), lw); st->machineDatePicker = dtp(ix, rowY(4) - 2, fiw, eh, L"yyyy-MM-dd HH:mm", nullptr);
    lbl(L"报告时间", lx, rowY(5), lw); st->reportDatePicker = dtp(ix, rowY(5) - 2, fiw, eh, L"yyyy-MM-dd HH:mm", nullptr);
    lbl(L"检验日期", lx, rowY(6), lw);
    SYSTEMTIME idate = regularTodayDate();
    st->inspectDatePicker = dtp(ix, rowY(6) - 2, fiw, eh, L"yyyy-MM-dd", &idate, REGULAR_IDC_INSPECT_DATE);
    lbl(L"采集日期", lx, rowY(7), lw); st->collectDateEdit = edt(L"", ix, rowY(7) - 2, fiw, eh, ES_CENTER | ES_READONLY);
    regularSetControlsEnabled(false, {st->applyDatePicker, st->receiveDatePicker,
        st->machineDatePicker, st->reportDatePicker, st->collectDateEdit});

    registerLeftTabControls(st, {
        st->machinePickerButton, st->urgentCheck, st->urgentEdit,
        st->operNoEdit, st->barcodeEdit, st->regNoEdit, st->patientNameEdit,
        st->sexEdit, st->ageEdit, st->ageUnitCombo, st->bedEdit,
        st->phoneEdit, st->deptEdit, st->diagEdit, st->reqDoctorEdit,
        st->feeEdit, st->noteCodeEdit, st->noteEdit,
        st->applyDatePicker, st->receiveDatePicker, st->machineDatePicker,
        st->reportDatePicker, st->inspectDatePicker,
    });
}

void createMiddlePanel(HWND parent, RegularReportState* st) {
    HWND p = st->middlePanel;
    auto aR = [&](HWND h) { st->middleResultControls.push_back(h); return h; };
    auto aP = [&](HWND h) { st->middlePictureControls.push_back(h); return h; };

    st->middleTab = CreateWindowExW(0, WC_TABCONTROLW, L"",
        WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
        S(parent, REGULAR_PAD), S(parent, 0), S(parent, 520), S(parent, REGULAR_TAB_H),
        p, win32_control_id(REGULAR_IDC_MIDDLE_TAB), GetModuleHandleW(nullptr), nullptr);
    const wchar_t* mTabs[] = {L"项目结果", L"结果图", L"手工复查"};
    insertTabs(st->middleTab, mTabs, static_cast<int>(sizeof(mTabs) / sizeof(mTabs[0])));

    constexpr int item_button_width = 85;
    aR(makeButton(p, REGULAR_IDC_ADD_ITEMS, L"增加",
                  S(parent, REGULAR_PAD), S(parent, REGULAR_MIDDLE_TOOLBAR_Y),
                  S(parent, item_button_width), S(parent, REGULAR_COMPACT_BUTTON_H)));
    aR(makeButton(p, REGULAR_IDC_DELETE_ITEMS, L"删除项目",
                  S(parent, REGULAR_PAD + item_button_width + REGULAR_GAP), S(parent, REGULAR_MIDDLE_TOOLBAR_Y),
                  S(parent, item_button_width), S(parent, REGULAR_COMPACT_BUTTON_H)));
    aR(makeButton(p, REGULAR_IDC_SAVE_RESULTS, L"保存(F2)",
                  S(parent, REGULAR_PAD + 2 * (item_button_width + REGULAR_GAP)), S(parent, REGULAR_MIDDLE_TOOLBAR_Y),
                  S(parent, item_button_width), S(parent, REGULAR_COMPACT_BUTTON_H)));
    aR(makeButton(p, REGULAR_IDC_SEND_REPORT, L"发送(F9)",
                  S(parent, REGULAR_PAD + 3 * (item_button_width + REGULAR_GAP)), S(parent, REGULAR_MIDDLE_TOOLBAR_Y),
                  S(parent, item_button_width), S(parent, REGULAR_COMPACT_BUTTON_H)));
    st->resultList = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
        WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
        S(parent, REGULAR_PAD), S(parent, REGULAR_MIDDLE_LIST_Y),
        S(parent, 520), S(parent, 350),
        p, win32_control_id(REGULAR_IDC_RESULT_LIST), GetModuleHandleW(nullptr), nullptr);
    ListView_SetExtendedListViewStyle(st->resultList,
        LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
    SetWindowSubclass(st->resultList, regularResultListProc, REGULAR_RESULT_LIST_SUBCLASS,
                      reinterpret_cast<DWORD_PTR>(st));
    aR(st->resultList);

    st->pictureViewport = CreateWindowExW(WS_EX_CLIENTEDGE, L"STATIC", L"",
        WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
        S(parent, REGULAR_PAD), S(parent, REGULAR_MIDDLE_LIST_Y),
        S(parent, 520), S(parent, 350),
        p, nullptr, GetModuleHandleW(nullptr), nullptr);
    SetWindowSubclass(st->pictureViewport, pictureViewportProc, REGULAR_PICTURE_VIEWPORT_SUBCLASS,
                      reinterpret_cast<DWORD_PTR>(st));
    st->pictureView = CreateWindowExW(0, L"STATIC", L"",
        WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
        0, 0, S(parent, REGULAR_PICTURE_FIXED_W), S(parent, REGULAR_PICTURE_FIXED_H),
        st->pictureViewport, nullptr, GetModuleHandleW(nullptr), nullptr);
    SetWindowSubclass(st->pictureView, pictureViewProc, REGULAR_PICTURE_VIEW_SUBCLASS,
                      reinterpret_cast<DWORD_PTR>(st));
    st->pictureHScroll = CreateWindowExW(0, L"SCROLLBAR", L"",
        WS_CHILD | SBS_HORZ,
        S(parent, REGULAR_PAD), S(parent, REGULAR_MIDDLE_LIST_Y + 350),
        S(parent, 520), S(parent, GetSystemMetrics(SM_CYHSCROLL)),
        p, nullptr, GetModuleHandleW(nullptr), nullptr);
    st->pictureVScroll = CreateWindowExW(0, L"SCROLLBAR", L"",
        WS_CHILD | SBS_VERT,
        S(parent, REGULAR_PAD + 520), S(parent, REGULAR_MIDDLE_LIST_Y),
        S(parent, GetSystemMetrics(SM_CXVSCROLL)), S(parent, 350),
        p, nullptr, GetModuleHandleW(nullptr), nullptr);
    aP(st->pictureViewport); aP(st->pictureHScroll); aP(st->pictureVScroll);
    regularCreateManualReviewPage(st);
    regularUpdatePictureViewport(st);
    showMiddleResultPage(st);
}

void createRightPanel(HWND parent, RegularReportState* st) {
    HWND p = st->rightPanel;
    auto aI = [&](HWND h) { st->rightInfoControls.push_back(h); return h; };
    st->rightTab = CreateWindowExW(0, WC_TABCONTROLW, L"",
        WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
        S(parent, REGULAR_PAD), S(parent, REGULAR_RIGHT_TAB_Y),
        S(parent, 576), S(parent, REGULAR_TAB_H),
        p, win32_control_id(REGULAR_IDC_RIGHT_TAB), GetModuleHandleW(nullptr), nullptr);
    const wchar_t* tabs[] = {L"信息列表", L"结果比较"};
    insertTabs(st->rightTab, tabs, static_cast<int>(sizeof(tabs) / sizeof(tabs[0])));

    st->comparisonMode = makeCombo(p, L"病人号", S(parent, REGULAR_PAD),
        S(parent, REGULAR_RIGHT_SEARCH_CONTROL_Y), S(parent, 110), S(parent, 180));
    st->comparisonTitle = makeStatic(p, L"历史结果对比", S(parent, 128),
        S(parent, REGULAR_RIGHT_SEARCH_CONTROL_Y), S(parent, 440), S(parent, 28),
        SS_CENTER | SS_CENTERIMAGE);
    st->comparisonStatus = makeStatic(p, L"请在信息列表中选择报告。", 0, 0, 500, 24);
    st->comparisonList = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
        WS_CHILD | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
        0, 0, 500, 400, p, win32_control_id(REGULAR_IDC_COMPARISON_LIST),
        GetModuleHandleW(nullptr), nullptr);
    ListView_SetExtendedListViewStyle(st->comparisonList,
        LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER | LVS_EX_FULLROWSELECT | LVS_EX_INFOTIP);
    const ColumnDef comparisonCols[] = {
        {0, L"项目名称", 130}, {1, L"结果", 100}, {2, L"结果", 100},
        {3, L"结果", 100}, {4, L"结果", 100}, {5, L"参考", 130}};
    addColumns(st->comparisonList, comparisonCols, 6, parent);
    for (HWND c : {st->comparisonMode, st->comparisonTitle, st->comparisonStatus})
        ShowWindow(c, SW_HIDE);

    st->rightSearchLabel = aI(makeStatic(p, L"按姓名查",
        S(parent, REGULAR_PAD), S(parent, REGULAR_RIGHT_SEARCH_LABEL_Y),
        S(parent, 70), S(parent, 24)));
    st->rightSearchEdit = aI(makeEdit(p, L"",
        S(parent, 82), S(parent, REGULAR_RIGHT_SEARCH_CONTROL_Y),
        S(parent, 84), S(parent, 26)));
    st->rightSearchIndexButton = aI(makeButton(p, 0, L"1",
        S(parent, 174), S(parent, REGULAR_RIGHT_SEARCH_CONTROL_Y),
        S(parent, 38), S(parent, REGULAR_COMPACT_BUTTON_H)));
    st->rightSearchUpButton = aI(makeButton(p, REGULAR_IDC_REPORT_FIRST_BUTTON, L"⇧",
        S(parent, 220), S(parent, REGULAR_RIGHT_SEARCH_CONTROL_Y),
        S(parent, 38), S(parent, REGULAR_COMPACT_BUTTON_H)));
    st->rightSearchDownButton = aI(makeButton(p, REGULAR_IDC_REPORT_LAST_BUTTON, L"⇩",
        S(parent, 266), S(parent, REGULAR_RIGHT_SEARCH_CONTROL_Y),
        S(parent, 38), S(parent, REGULAR_COMPACT_BUTTON_H)));
    st->rightSearchMenuButton = aI(makeButton(p, 0, L"▼",
        S(parent, 548), S(parent, REGULAR_RIGHT_SEARCH_CONTROL_Y),
        S(parent, 36), S(parent, REGULAR_COMPACT_BUTTON_H)));

    st->reportList = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
        WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
        S(parent, REGULAR_PAD), S(parent, REGULAR_RIGHT_LIST_Y),
        S(parent, 576), S(parent, 588),
        p, win32_control_id(REGULAR_IDC_REPORT_LIST), GetModuleHandleW(nullptr), nullptr);
    ListView_SetExtendedListViewStyle(st->reportList,
        LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER | LVS_EX_CHECKBOXES);

    st->rightDateTodayButton = aI(makeButton(p, REGULAR_IDC_REPORT_DATE_TODAY_BUTTON, L"今天",
        S(parent, REGULAR_PAD), S(parent, REGULAR_RIGHT_LIST_Y + 596),
        S(parent, REGULAR_RIGHT_DATE_BUTTON_W), S(parent, REGULAR_RIGHT_DATE_BUTTON_H)));
    st->rightDatePrevButton = aI(makeButton(p, REGULAR_IDC_REPORT_DATE_PREV_BUTTON, L"前一天",
        S(parent, REGULAR_PAD + REGULAR_RIGHT_DATE_BUTTON_W + 8),
        S(parent, REGULAR_RIGHT_LIST_Y + 596),
        S(parent, REGULAR_RIGHT_DATE_BUTTON_W), S(parent, REGULAR_RIGHT_DATE_BUTTON_H)));
    st->rightDateNextButton = aI(makeButton(p, REGULAR_IDC_REPORT_DATE_NEXT_BUTTON, L"后一天",
        S(parent, REGULAR_PAD + (REGULAR_RIGHT_DATE_BUTTON_W + 8) * 2),
        S(parent, REGULAR_RIGHT_LIST_Y + 596),
        S(parent, REGULAR_RIGHT_DATE_BUTTON_W), S(parent, REGULAR_RIGHT_DATE_BUTTON_H)));

    st->rightAutoRefreshCheck = aI(CreateWindowExW(0, L"BUTTON", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS | BS_AUTOCHECKBOX,
        S(parent, REGULAR_PAD + (REGULAR_RIGHT_DATE_BUTTON_W + 8) * 3 + 6),
        S(parent, REGULAR_RIGHT_LIST_Y + 600), S(parent, 18), S(parent, 20),
        p, win32_control_id(REGULAR_IDC_REPORT_AUTO_REFRESH_CHECK),
        GetModuleHandleW(nullptr), nullptr));
    st->rightAutoRefreshLabel = aI(makeStatic(p, L"自动刷新",
        S(parent, REGULAR_PAD + (REGULAR_RIGHT_DATE_BUTTON_W + 8) * 3 + 26),
        S(parent, REGULAR_RIGHT_LIST_Y + 598), S(parent, 66), S(parent, 24),
        SS_LEFT | SS_CENTERIMAGE));
    st->rightAutoRefreshEdit = aI(makeEdit(p, L"10",
        S(parent, REGULAR_PAD + (REGULAR_RIGHT_DATE_BUTTON_W + 8) * 3 + 88),
        S(parent, REGULAR_RIGHT_LIST_Y + 598), S(parent, 38), S(parent, 24),
        ES_CENTER | ES_NUMBER));
    st->rightAutoRefreshUnitLabel = aI(makeStatic(p, L"秒",
        S(parent, REGULAR_PAD + (REGULAR_RIGHT_DATE_BUTTON_W + 8) * 3 + 130),
        S(parent, REGULAR_RIGHT_LIST_Y + 598), S(parent, 24), S(parent, 24),
        SS_LEFT | SS_CENTERIMAGE));
    showRightInfoPage(st);
}

void createBottomPanel(HWND parent, RegularReportState* st) {
    struct ButtonDef {
        int id;
        const wchar_t* text;
        bool enabled = true;
    };

    HWND p = st->bottomPanel;
    const bool canPrint = search::barcode_label_printing_available() && !st->barcodePrintTask.active();
    const ButtonDef row1[] = {
        {REGULAR_IDC_BOTTOM_MACHINE_1, L"1"}, {REGULAR_IDC_BOTTOM_REFRESH, L"⟳ 刷新(F5)"},
        {5403, L"▣ 保存(F1)", false}, {REGULAR_IDC_BOTTOM_AUDIT, L"✓ 审核(F3)"}, {5405, L"预览(V)", false},
        {REGULAR_IDC_BOTTOM_PRINT_BARCODE, L"打印条码", canPrint},
        {5407, L"✕ 删除(D)", false}, {REGULAR_IDC_BOTTOM_PREV_REPORT, L"⇧ 上一个"},
        {REGULAR_IDC_BOTTOM_NEXT_REPORT, L"⇩ 下一个"}, {5410, L"审核打印", false},
    };
    const ButtonDef row2[] = {
        {REGULAR_IDC_BOTTOM_MACHINE_2, L"2"}, {5412, L"批审核", false}, {5413, L"批取消", false},
        {5414, L"批录入", false}, {5415, L"批调整", false},
        {REGULAR_IDC_BOTTOM_BATCH_PRINT_BARCODE, L"批打印条码", canPrint}, {5417, L"批删除", false},
        {5418, L"医嘱", false}, {5419, L"汇总(F6)", false}, {REGULAR_IDC_COMPACT, L"精简置顶"},
    };
    const ButtonDef row3[] = {
        {REGULAR_IDC_BOTTOM_MACHINE_3, L"3"}, {REGULAR_IDC_BOTTOM_TRACKING, L"追踪(Z)"}, {5422, L"计算(F8)", false},
        {5423, L"合并(U)", false}, {REGULAR_IDC_BOTTOM_GRAPH, L"图形(T)"}, {REGULAR_IDC_BOTTOM_TREND, L"趋势图"},
        {5426, L"日统计", false}, {5427, L"设置", false}, {5428, L"审核规则", false}, {5429, L"批修改", false},
    };
    auto cr = [&](const ButtonDef* row, int cnt, int y) {
        int x = S(parent, REGULAR_PAD);
        for (int i = 0; i < cnt; ++i) {
            int w = (i == 0) ? S(parent, 42) : S(parent, 98);
            makeButton(p, row[i].id, row[i].text, x, S(parent, y), w,
                       S(parent, REGULAR_COMPACT_BUTTON_H), row[i].enabled);
            x += w + S(parent, REGULAR_PAD);
        }
    };
    cr(row1, static_cast<int>(sizeof(row1) / sizeof(row1[0])), 4);
    cr(row2, static_cast<int>(sizeof(row2) / sizeof(row2[0])), 36);
    cr(row3, static_cast<int>(sizeof(row3) / sizeof(row3[0])), 68);
    st->compactButton = GetDlgItem(p, REGULAR_IDC_COMPACT);
    regularUpdateQuickMachineButtonLabels(st);
}

// ============================================================================
// createControls + layout
// ============================================================================

void createControls(HWND hwnd, RegularReportState* st) {
    // Recreated controls cannot reuse the previous controls' ready state.
    resetComparison(st);
    st->resultCache.invalidate();
    st->resultQueryTask.cancel();
    ++st->resultQueryGeneration;
    st->resultQueryLoading = false;
    st->leftPanel = CreateWindowExW(WS_EX_CLIENTEDGE, L"STATIC", L"",
        WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
        0, 0, 0, 0, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SetWindowSubclass(st->leftPanel, leftPanelProc, REGULAR_LEFT_PANEL_SUBCLASS,
                      reinterpret_cast<DWORD_PTR>(st));
    st->leftContent = CreateWindowExW(0, L"STATIC", L"",
        WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
        0, 0, 0, 0, st->leftPanel, nullptr, GetModuleHandleW(nullptr), nullptr);
    SetWindowSubclass(st->leftContent, leftContentProc, REGULAR_LEFT_CONTENT_SUBCLASS,
                      reinterpret_cast<DWORD_PTR>(st));
    st->leftScrollBar = CreateWindowExW(0, L"SCROLLBAR", L"",
        WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | SBS_VERT,
        0, 0, 0, 0, st->leftPanel, win32_control_id(REGULAR_IDC_LEFT_SCROLL),
        GetModuleHandleW(nullptr), nullptr);
    st->middlePanel = CreateWindowExW(WS_EX_CLIENTEDGE, L"STATIC", L"",
        WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
        0, 0, 0, 0, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SetWindowSubclass(st->middlePanel, middlePanelProc, REGULAR_MIDDLE_PANEL_SUBCLASS,
                      reinterpret_cast<DWORD_PTR>(st));
    st->rightPanel = CreateWindowExW(WS_EX_CLIENTEDGE, L"STATIC", L"",
        WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
        0, 0, 0, 0, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SetWindowSubclass(st->rightPanel, rightPanelProc, REGULAR_RIGHT_PANEL_SUBCLASS,
                      reinterpret_cast<DWORD_PTR>(st));
    st->bottomPanel = CreateWindowExW(WS_EX_CLIENTEDGE, L"STATIC", L"",
        WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SetWindowSubclass(st->bottomPanel, bottomPanelProc, REGULAR_BOTTOM_PANEL_SUBCLASS,
                      reinterpret_cast<DWORD_PTR>(st));
    st->splitter = search::create_splitter(hwnd, REGULAR_IDC_SPLITTER, 0, 0, 0, 0, st->ctx.instance);
    createLeftPanel(hwnd, st);
    createMiddlePanel(hwnd, st);
    createRightPanel(hwnd, st);
    createBottomPanel(hwnd, st);
    seedLists(st);
    regularApplyFont(hwnd, st->ctx.uiFont);
    regularRefreshLeftGroupTitleFont(st);
    updateLeftScrollBar(st);
}

void layoutCompactReportColumns(RegularReportState* st) {
    if (st->compactSavedColumnWidths.size() != REGULAR_REPORT_COLUMN_COUNT) return;
    // Fill the actual viewport with sample number and name. Sex and age remain to the right.
    RECT client{};
    GetClientRect(st->reportList, &client);
    const int available = std::max(2, int(client.right));
    const int sampleWeight = std::max(1, st->compactSavedColumnWidths[REGULAR_RIGHT_REPORT_SAMPLE_COL]);
    const int nameWeight = std::max(1, st->compactSavedColumnWidths[REGULAR_RIGHT_REPORT_NAME_COL]);
    const int sampleWidth = std::clamp(available * sampleWeight / (sampleWeight + nameWeight), 1, available - 1);
    ListView_SetColumnWidth(st->reportList, REGULAR_RIGHT_REPORT_SAMPLE_COL, sampleWidth);
    ListView_SetColumnWidth(st->reportList, REGULAR_RIGHT_REPORT_NAME_COL, available - sampleWidth);
}

void layoutCompactPage(RegularReportState* st) {
    HWND hwnd = st->compactWindow;
    RECT client{};
    GetClientRect(hwnd, &client);
    const int summaryH = S(hwnd, 36), pad = S(hwnd, REGULAR_PAD);
    const int gap = S(hwnd, REGULAR_GAP), rightW = compactRightWidth(hwnd);
    const int leftW = std::max(S(hwnd, 200), int(client.right) - rightW - gap);
    const int height = std::max(1, int(client.bottom) - summaryH);
    MoveWindow(st->compactSummary, pad, S(hwnd, 8), std::max(1, int(client.right) - pad * 2), S(hwnd, 26), TRUE);
    MoveWindow(st->middlePanel, 0, summaryH, leftW, height, TRUE);
    MoveWindow(st->rightPanel, leftW + gap, summaryH, rightW, height, TRUE);
    ShowWindow(st->splitter, SW_HIDE);

    RECT middle{}, right{};
    GetClientRect(st->middlePanel, &middle);
    GetClientRect(st->rightPanel, &right);
    const int sendWidth = S(hwnd, 85), sendHeight = S(hwnd, REGULAR_COMPACT_BUTTON_H);
    const int resultsTop = pad * 2 + sendHeight;
    HWND sendButton = GetDlgItem(st->middlePanel, REGULAR_IDC_SEND_REPORT);
    MoveWindow(sendButton, pad, pad, sendWidth, sendHeight, TRUE);
    MoveWindow(st->resultList, pad, resultsTop, std::max(1, int(middle.right) - pad * 2),
               std::max(1, int(middle.bottom) - resultsTop - pad), TRUE);
    const int contentW = std::max(1, int(right.right) - pad * 2);
    const int buttonY = int(right.bottom) - pad - S(hwnd, REGULAR_RIGHT_DATE_BUTTON_H + 34);
    MoveWindow(st->reportList, pad, pad, contentW, std::max(1, buttonY - pad - gap), TRUE);
    MoveWindow(st->compactRefreshButton, pad, buttonY, S(hwnd, REGULAR_COMPACT_REFRESH_W),
               S(hwnd, REGULAR_RIGHT_DATE_BUTTON_H), TRUE);
    const int autoX = pad, autoY = buttonY + S(hwnd, 34);
    MoveWindow(st->rightAutoRefreshCheck, autoX, autoY + S(hwnd, 4), S(hwnd, 18), S(hwnd, 20), TRUE);
    MoveWindow(st->rightAutoRefreshLabel, autoX + S(hwnd, 20), autoY + S(hwnd, 2), S(hwnd, 66), S(hwnd, 24), TRUE);
    MoveWindow(st->rightAutoRefreshEdit, autoX + S(hwnd, 82), autoY + S(hwnd, 2), S(hwnd, 38), S(hwnd, 24), TRUE);
    MoveWindow(st->rightAutoRefreshUnitLabel, autoX + S(hwnd, 124), autoY + S(hwnd, 2), S(hwnd, 24), S(hwnd, 24), TRUE);
    layoutCompactReportColumns(st);
    InvalidateRect(st->rightPanel, nullptr, TRUE);
}

void layout(HWND hwnd, RegularReportState* st) {
    if (!st || st->compactRestoring) return;
    if (st->compactAttached) { layoutCompactPage(st); return; }
    RECT rc{}; GetClientRect(hwnd, &rc);
    const int w = rc.right - rc.left, h = rc.bottom - rc.top;
    const int bottomH = S(hwnd, REGULAR_BOTTOM_PANEL_H);
    const int gap = S(hwnd, REGULAR_GAP), splitterW = S(hwnd, REGULAR_SPLITTER_W);
    const int desiredLeftW = std::min(std::max(S(hwnd, REGULAR_LEFT_PANEL_MIN_W), w * 21 / 100),
                                      S(hwnd, REGULAR_LEFT_PANEL_MAX_W));
    const int leftW = std::min(desiredLeftW, std::max(0, w - S(hwnd, 320)));
    const int topH = std::max(1, h - bottomH - gap);
    const int centerX = leftW + gap;
    // Restoring a smaller frame must not push the report panel outside its client area.
    const int paneSpace = std::max(0, w - centerX - splitterW - gap * 2);
    const int minCW = std::min(S(hwnd, 460), paneSpace * 55 / 100);
    const int minRW = std::min(S(hwnd, 360), paneSpace - minCW);
    const int defCW = std::max(S(hwnd, 500), paneSpace * 46 / 100);
    const int minSX = centerX + minCW;
    const int maxSX = centerX + paneSpace - minRW;
    if (!st->splitterUserSet) st->splitterX = centerX + defCW;
    st->splitterX = std::clamp(st->splitterX, minSX, maxSX);
    const int splitX = st->splitterX;

    const int centerW = splitX - centerX;
    const int rightX = splitX + splitterW + gap;
    const int rightW = std::max(0, w - rightX - gap);

    MoveWindow(st->leftPanel, 0, 0, leftW, h, TRUE);
    scrollLeftPanelTo(st, st->leftScrollY);
    MoveWindow(st->bottomPanel, centerX, topH + gap, w - centerX - gap, bottomH, TRUE);
    MoveWindow(st->middlePanel, centerX, 0, centerW, topH, TRUE);
    MoveWindow(st->splitter, splitX, 0, splitterW, topH, TRUE);
    ShowWindow(st->splitter, SW_SHOW);
    MoveWindow(st->rightPanel, rightX, 0, rightW, topH, TRUE);

    const int buttonPad = S(hwnd, REGULAR_PAD);
    const int buttonGap = S(hwnd, REGULAR_GAP);
    const int buttonWidth = std::clamp((centerW - 2 * buttonPad - 3 * buttonGap) / 4,
                                      1, S(hwnd, 85));
    int buttonX = buttonPad;
    for (const int id : {REGULAR_IDC_ADD_ITEMS, REGULAR_IDC_DELETE_ITEMS,
                         REGULAR_IDC_SAVE_RESULTS, REGULAR_IDC_SEND_REPORT}) {
        MoveWindow(GetDlgItem(st->middlePanel, id), buttonX, S(hwnd, REGULAR_MIDDLE_TOOLBAR_Y),
                   buttonWidth, S(hwnd, REGULAR_COMPACT_BUTTON_H), TRUE);
        buttonX += buttonWidth + buttonGap;
    }

    const int resultY = REGULAR_MIDDLE_LIST_Y;
    RECT middleClient{};
    GetClientRect(st->middlePanel, &middleClient);
    regularLayoutManualReviewPage(st, middleClient.right, middleClient.bottom);
    const int resultHeight = std::max(1, int(middleClient.bottom) - S(hwnd, resultY) - buttonPad);
    MoveWindow(st->middleTab, S(hwnd, REGULAR_PAD), S(hwnd, 0),
               centerW - S(hwnd, REGULAR_PAD * 2), S(hwnd, REGULAR_TAB_H), TRUE);
    MoveWindow(st->resultList, S(hwnd, REGULAR_PAD), S(hwnd, resultY),
               centerW - S(hwnd, REGULAR_PAD * 2),
               resultHeight, TRUE);
    const int phX = S(hwnd, REGULAR_PAD), phY = S(hwnd, REGULAR_MIDDLE_LIST_Y);
    const int phW = std::max(1, centerW - S(hwnd, REGULAR_PAD * 2));
    const int phH = std::max(1, topH - S(hwnd, REGULAR_MIDDLE_PICTURE_BOTTOM_MARGIN));
    const int pscW = GetSystemMetrics(SM_CXVSCROLL), pscH = GetSystemMetrics(SM_CYHSCROLL);
    const int pcW = S(hwnd, REGULAR_PICTURE_FIXED_W), pcH = S(hwnd, REGULAR_PICTURE_FIXED_H);
    bool nv = pcH > phH, nh = pcW > (phW - (nv ? pscW : 0));
    nv = pcH > (phH - (nh ? pscH : 0));
    const int pvW = std::max(1, phW - (nv ? pscW : 0));
    const int pvH = std::max(1, phH - (nh ? pscH : 0));
    MoveWindow(st->pictureViewport, phX, phY, pvW, pvH, TRUE);
    MoveWindow(st->pictureHScroll, phX, phY + pvH, pvW, pscH, TRUE);
    MoveWindow(st->pictureVScroll, phX + pvW, phY, pscW, pvH, TRUE);
    const bool showPicture = TabCtrl_GetCurSel(st->middleTab) == 1;
    ShowWindow(st->pictureHScroll, showPicture && nh ? SW_SHOW : SW_HIDE);
    ShowWindow(st->pictureVScroll, showPicture && nv ? SW_SHOW : SW_HIDE);
    regularUpdatePictureViewport(st);

    const int riX = S(hwnd, REGULAR_PAD);
    RECT rightClient{};
    GetClientRect(st->rightPanel, &rightClient);
    const int rightClientW = rightClient.right;
    const int riW = std::max(1, rightClientW - S(hwnd, REGULAR_PAD * 2));
    const auto rhdr = regularRightHeaderLayout(
        hwnd, st->ctx.uiFont, rightClientW, regularRightSummaryLine1(st), regularRightSummaryLine2(st));
    const int rtY = rhdr.bottom + S(hwnd, 6);
    const int rslY = rtY + S(hwnd, REGULAR_RIGHT_SEARCH_LABEL_Y - REGULAR_RIGHT_TAB_Y);
    const int rscY = rtY + S(hwnd, REGULAR_RIGHT_SEARCH_CONTROL_Y - REGULAR_RIGHT_TAB_Y);
    const int rlY = rtY + S(hwnd, REGULAR_RIGHT_LIST_Y - REGULAR_RIGHT_TAB_Y);
    MoveWindow(st->rightTab, riX, rtY, riW, S(hwnd, REGULAR_TAB_H), TRUE);
    MoveWindow(st->rightSearchLabel, S(hwnd, REGULAR_PAD), rslY, S(hwnd, 70), S(hwnd, 24), TRUE);
    MoveWindow(st->rightSearchEdit, S(hwnd, 82), rscY, S(hwnd, 84), S(hwnd, 26), TRUE);
    MoveWindow(st->rightSearchIndexButton, S(hwnd, 174), rscY, S(hwnd, 38),
               S(hwnd, REGULAR_COMPACT_BUTTON_H), TRUE);
    MoveWindow(st->rightSearchUpButton, S(hwnd, 220), rscY, S(hwnd, 38),
               S(hwnd, REGULAR_COMPACT_BUTTON_H), TRUE);
    MoveWindow(st->rightSearchDownButton, S(hwnd, 266), rscY, S(hwnd, 38),
               S(hwnd, REGULAR_COMPACT_BUTTON_H), TRUE);
    MoveWindow(st->rightSearchMenuButton, rightClientW - S(hwnd, REGULAR_PAD + 36), rscY,
               S(hwnd, 36), S(hwnd, REGULAR_COMPACT_BUTTON_H), TRUE);

    MoveWindow(st->comparisonMode, riX, rscY, S(hwnd, 110), S(hwnd, 180), TRUE);
    MoveWindow(st->comparisonTitle, riX + S(hwnd, 120), rscY,
               std::max(S(hwnd, 100), riW - S(hwnd, 120)), S(hwnd, 28), TRUE);
    MoveWindow(st->comparisonList, riX, rlY, riW,
               std::max(S(hwnd, 80), topH - rlY - S(hwnd, 36)), TRUE);
    MoveWindow(st->comparisonStatus, riX, topH - S(hwnd, 28), riW, S(hwnd, 24), TRUE);
    const int comparisonColumnWidth = std::max(S(hwnd, 100),
        (riW - S(hwnd, 260) - GetSystemMetrics(SM_CXVSCROLL) - 4) / 4);
    for (int col = 1; col <= 4; ++col)
        ListView_SetColumnWidth(st->comparisonList, col, comparisonColumnWidth);

    const bool wrapAutoRefresh = rightClientW < S(hwnd, REGULAR_PAD * 2 +
        (REGULAR_RIGHT_DATE_BUTTON_W + 8) * 3 + 6 + 148);
    const int rdbY = topH - S(hwnd, REGULAR_PAD + REGULAR_RIGHT_DATE_BUTTON_H +
        (wrapAutoRefresh ? 34 : 0));
    const int rdbG = S(hwnd, 8), rdbW = S(hwnd, REGULAR_RIGHT_DATE_BUTTON_W);
    const int arX = wrapAutoRefresh ? riX : riX + (rdbW + rdbG) * 3 + S(hwnd, 6);
    const int arY = rdbY + (wrapAutoRefresh ? S(hwnd, 34) : 0);
    MoveWindow(st->reportList, riX, rlY, riW,
               std::max(S(hwnd, 80), rdbY - rlY - S(hwnd, REGULAR_GAP)), TRUE);
    MoveWindow(st->rightDateTodayButton, riX, rdbY, rdbW,
               S(hwnd, REGULAR_RIGHT_DATE_BUTTON_H), TRUE);
    MoveWindow(st->rightDatePrevButton, riX + rdbW + rdbG, rdbY, rdbW,
               S(hwnd, REGULAR_RIGHT_DATE_BUTTON_H), TRUE);
    MoveWindow(st->rightDateNextButton, riX + (rdbW + rdbG) * 2, rdbY, rdbW,
               S(hwnd, REGULAR_RIGHT_DATE_BUTTON_H), TRUE);
    MoveWindow(st->rightAutoRefreshCheck, arX, arY + S(hwnd, 4), S(hwnd, 18),
               S(hwnd, 20), TRUE);
    MoveWindow(st->rightAutoRefreshLabel, arX + S(hwnd, 20), arY + S(hwnd, 2),
               S(hwnd, 66), S(hwnd, 24), TRUE);
    MoveWindow(st->rightAutoRefreshEdit, arX + S(hwnd, 82), arY + S(hwnd, 2),
               S(hwnd, 38), S(hwnd, 24), TRUE);
    MoveWindow(st->rightAutoRefreshUnitLabel, arX + S(hwnd, 124), arY + S(hwnd, 2),
               S(hwnd, 24), S(hwnd, 24), TRUE);
    InvalidateRect(st->rightPanel, nullptr, TRUE);
}

// ============================================================================
// Compact topmost host. The original MDI HWND continues to own data and tasks.
// ============================================================================

void updateCompactSummary(RegularReportState* st) {
    if (!st || !st->compactSummary) return;
    const std::wstring text = regularWindowText(st->machineEdit) + L"    " +
        search::utf8_to_wide(regularDatePickerValue(st->inspectDatePicker));
    SetWindowTextW(st->compactSummary, text.c_str());
}

constexpr UINT_PTR REGULAR_COMPACT_REPORT_SUBCLASS = 6217;

LRESULT CALLBACK compactReportListProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                       UINT_PTR id, DWORD_PTR data) {
    auto* st = reinterpret_cast<RegularReportState*>(data);
    if (msg == WM_NOTIFY && st && st->compactAttached) {
        auto* header = reinterpret_cast<NMHEADERW*>(lp);
        if (header->hdr.hwndFrom == ListView_GetHeader(hwnd) &&
            (header->hdr.code == HDN_ITEMCHANGINGW || header->hdr.code == HDN_ITEMCHANGINGA) &&
            !(hwnd == st->resultList ? compactResultColumnVisible(header->iItem) :
              compactReportColumnVisible(header->iItem)) && header->pitem && (header->pitem->mask & HDI_WIDTH) &&
            header->pitem->cxy != 0) return TRUE;
    }
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(hwnd, compactReportListProc, id);
    return DefSubclassProc(hwnd, msg, wp, lp);
}

void hideOtherProgramWindows(RegularReportState* st) {
    st->compactHiddenWindows.clear();
    st->compactSession = app::window_task_detail::sessionGeneration();
    // Collect first: hiding an owner can also hide its owned windows.
    EnumThreadWindows(GetCurrentThreadId(), [](HWND window, LPARAM parameter) -> BOOL {
        auto* state = reinterpret_cast<RegularReportState*>(parameter);
        if (window != state->compactWindow && IsWindowVisible(window)) {
            WINDOWPLACEMENT placement{};
            placement.length = sizeof(placement);
            if (GetWindowPlacement(window, &placement))
                state->compactHiddenWindows.push_back({window, static_cast<int>(placement.showCmd)});
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(st));
    for (const auto& window : st->compactHiddenWindows) ShowWindow(window.hwnd, SW_HIDE);
}

void refreshRestoredRegularPage(RegularReportState* st) {
    if (st->destroying || st->compactAttached || app::window_task_detail::sessionSuspended() ||
        st->compactSession != app::window_task_detail::sessionGeneration()) return;
    HWND frame = GetAncestor(st->ctx.mdiClient, GA_ROOT);
    RECT client{};
    GetClientRect(frame, &client);
    SendMessageW(frame, WM_SIZE, IsZoomed(frame) ? SIZE_MAXIMIZED : SIZE_RESTORED,
                 MAKELPARAM(client.right, client.bottom));
    if (st->compactSavedMdiMaximized)
        SendMessageW(st->ctx.mdiClient, WM_MDIMAXIMIZE, reinterpret_cast<WPARAM>(st->hwnd), 0);
    layout(st->hwnd, st);
    RedrawWindow(frame, nullptr, nullptr,
                 RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN | RDW_UPDATENOW);
}

void restoreOtherProgramWindows(RegularReportState* st) {
    // Frame teardown invalidates the session before destroying its MDI children.
    // Closing only the report should still bring back the rest of the application.
    if (st->compactSession == app::window_task_detail::sessionGeneration() &&
        IsWindow(st->hwnd) && !app::window_task_detail::sessionSuspended()) {
        for (const auto& window : st->compactHiddenWindows) {
            if (!IsWindow(window.hwnd)) continue;
            const int command = window.showCommand == SW_SHOWMINIMIZED ? SW_SHOWMINNOACTIVE :
                window.showCommand == SW_SHOWMAXIMIZED ? SW_SHOWMAXIMIZED : SW_SHOWNOACTIVATE;
            ShowWindow(window.hwnd, command);
        }
    }
    st->compactHiddenWindows.clear();
    refreshRestoredRegularPage(st);
}

void restoreCompactPanels(RegularReportState* st) {
    if (!st || !st->compactAttached) return;
    st->compactRestoring = true;
    st->compactAttached = false;
    HWND panels[] = {st->middlePanel, st->rightPanel, st->splitter};
    for (int index = 0; index < 3; ++index) {
        HWND panel = panels[index];
        if (!IsWindow(panel)) continue;
        ShowWindow(panel, SW_HIDE);
        SetParent(panel, st->hwnd);
        SetWindowLongPtrW(panel, GWL_EXSTYLE, st->compactPanelExStyles[index]);
        SetWindowPos(panel, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }
    RemoveWindowSubclass(st->reportList, compactReportListProc, REGULAR_COMPACT_REPORT_SUBCLASS);
    RemoveWindowSubclass(st->resultList, compactReportListProc, REGULAR_COMPACT_REPORT_SUBCLASS);
    if (IsWindow(st->compactRefreshButton)) DestroyWindow(st->compactRefreshButton);
    st->compactRefreshButton = nullptr;
    TabCtrl_SetCurSel(st->middleTab, st->savedMiddleTab);
    TabCtrl_SetCurSel(st->rightTab, st->savedRightTab);
    st->compactRestoring = false;
    if (!st->destroying) {
        showMiddleResultPage(st);
        showRightInfoPage(st);
        layout(st->hwnd, st);
    }
    // Restore widths after the list has its full-page viewport again.
    for (int col = 0; col < static_cast<int>(st->compactSavedColumnWidths.size()); ++col)
        ListView_SetColumnWidth(st->reportList, col, st->compactSavedColumnWidths[col]);
    if (!st->compactSavedColumnWidths.empty())
        ListView_Scroll(st->reportList,
            st->compactSavedHorizontalOffset - GetScrollPos(st->reportList, SB_HORZ), 0);
    st->compactSavedColumnWidths.clear();
    for (int col = 0; col < static_cast<int>(st->compactSavedResultColumnWidths.size()); ++col)
        ListView_SetColumnWidth(st->resultList, col, st->compactSavedResultColumnWidths[col]);
    if (!st->compactSavedResultColumnWidths.empty())
        ListView_Scroll(st->resultList,
            st->compactSavedResultHorizontalOffset - GetScrollPos(st->resultList, SB_HORZ), 0);
    st->compactSavedResultColumnWidths.clear();
    for (HWND control : {st->leftPanel, st->bottomPanel, st->middlePanel, st->rightPanel,
                         st->splitter, st->middleTab, st->rightTab, st->compactButton})
        ShowWindow(control, SW_SHOW);
}

void leaveCompactMode(RegularReportState* st, bool activate) {
    if (!st || !st->compactWindow) return;
    regularFinishResultEdit(st, RegularResultEditExit::leave, false);
    HWND floating = st->compactWindow;
    restoreCompactPanels(st);
    // A creation failure can leave this button on the original, still-attached panel.
    if (IsWindow(st->compactRefreshButton)) DestroyWindow(st->compactRefreshButton);
    st->compactRefreshButton = nullptr;
    restoreOtherProgramWindows(st);
    st->compactWindow = nullptr;
    st->compactSummary = nullptr;
    // Prevent destruction callbacks from accessing state during owner teardown.
    SetWindowLongPtrW(floating, GWLP_USERDATA, 0);
    DestroyWindow(floating);
    if (activate && !st->destroying) {
        HWND frame = GetAncestor(st->hwnd, GA_ROOT);
        ShowWindow(frame, IsIconic(frame) ? SW_RESTORE : SW_SHOW);
        SendMessageW(st->ctx.mdiClient, WM_MDIACTIVATE, reinterpret_cast<WPARAM>(st->hwnd), 0);
        refreshRestoredRegularPage(st);
        SetForegroundWindow(frame);
        SetFocus(st->reportList);
    }
}

LRESULT CALLBACK compactWindowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<RegularReportState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        st = static_cast<RegularReportState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
    }
    switch (msg) {
        case WM_GETMINMAXINFO: {
            RECT bounds{0, 0, compactMinWidth(hwnd), S(hwnd, 400)};
            AdjustWindowRectEx(&bounds, WS_OVERLAPPEDWINDOW, FALSE, WS_EX_APPWINDOW);
            auto* limits = reinterpret_cast<MINMAXINFO*>(lp);
            limits->ptMinTrackSize = {bounds.right - bounds.left, bounds.bottom - bounds.top};
            return 0;
        }
        case WM_SIZE:
            if (st && st->compactAttached && wp != SIZE_MINIMIZED) layout(st->hwnd, st);
            return 0;
        case WM_DPICHANGED: {
            const auto* bounds = reinterpret_cast<RECT*>(lp);
            SetWindowPos(hwnd, nullptr, bounds->left, bounds->top,
                         bounds->right - bounds->left, bounds->bottom - bounds->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            if (st && st->compactAttached) layout(st->hwnd, st);
            return 0;
        }
        case WM_COMMAND:
            if (!st || app::window_task_detail::sessionSuspended()) return 0;
            switch (LOWORD(wp)) {
                case REGULAR_IDC_COMPACT_REFRESH:
                    SendMessageW(st->bottomPanel, WM_COMMAND, REGULAR_IDC_BOTTOM_REFRESH, 0);
                    return 0;
            }
            break;
        case WM_CLOSE:
            if (st && !app::window_task_detail::sessionSuspended()) leaveCompactMode(st);
            return 0;
        case WM_DESTROY:
            // Also restore controls if the host is destroyed directly.
            if (st) {
                restoreCompactPanels(st);
                restoreOtherProgramWindows(st);
                st->compactWindow = nullptr;
                st->compactSummary = nullptr;
            }
            return 0;
        case WM_NCDESTROY:
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void enterCompactMode(RegularReportState* st) {
    if (!st || st->destroying || app::window_task_detail::sessionSuspended()) return;
    if (IsWindow(st->compactWindow)) {
        ShowWindow(st->compactWindow, SW_RESTORE);
        SetForegroundWindow(st->compactWindow);
        return;
    }
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = compactWindowProc;
    wc.hInstance = st->ctx.instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(st->ctx.instance, MAKEINTRESOURCEW(IDI_APP));
    wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
    wc.lpszClassName = REGULAR_REPORT_COMPACT_CLASS;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;
    regularFinishResultEdit(st, RegularResultEditExit::leave, false);
    RECT owner{}; GetWindowRect(GetAncestor(st->hwnd, GA_ROOT), &owner);
    MONITORINFO monitor{}; monitor.cbSize = sizeof(monitor);
    if (!GetMonitorInfoW(MonitorFromWindow(st->hwnd, MONITOR_DEFAULTTONEAREST), &monitor))
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &monitor.rcWork, 0);
    RECT bounds{0, 0, compactDefaultLeftWidth(st) + S(st->hwnd, REGULAR_GAP) +
        compactRightWidth(st->hwnd), S(st->hwnd, 560)};
    AdjustWindowRectEx(&bounds, WS_OVERLAPPEDWINDOW, FALSE, WS_EX_APPWINDOW);
    const int width = std::min(int(bounds.right - bounds.left), int(monitor.rcWork.right - monitor.rcWork.left));
    const int height = std::min(int(bounds.bottom - bounds.top), int(monitor.rcWork.bottom - monitor.rcWork.top));
    const int x = std::max(int(monitor.rcWork.left), std::min(int(owner.left + S(st->hwnd, 32)), int(monitor.rcWork.right) - width));
    const int y = std::max(int(monitor.rcWork.top), std::min(int(owner.top + S(st->hwnd, 32)), int(monitor.rcWork.bottom) - height));
    HWND floating = CreateWindowExW(WS_EX_APPWINDOW | WS_EX_TOPMOST | WS_EX_CONTROLPARENT,
        REGULAR_REPORT_COMPACT_CLASS, L"常规报告 · 已置顶",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, x, y, width, height,
        nullptr, nullptr, st->ctx.instance, st);
    if (!floating) {
        MessageBoxW(reportOwner(st), L"无法打开精简置顶窗口，请重试。", L"常规报告", MB_ICONERROR);
        return;
    }
    st->compactWindow = floating;
    st->compactRefreshButton = makeButton(st->rightPanel, REGULAR_IDC_COMPACT_REFRESH, L"刷新(F5)", 0, 0, 0, 0);
    st->compactSummary = makeStatic(floating, L"", 0, 0, 0, 0, SS_LEFT | SS_ENDELLIPSIS);
    if (!st->compactRefreshButton || !st->compactSummary) {
        leaveCompactMode(st, false);
        return;
    }
    st->compactSavedMdiMaximized = IsZoomed(st->hwnd) != FALSE;
    st->savedMiddleTab = TabCtrl_GetCurSel(st->middleTab);
    st->savedRightTab = TabCtrl_GetCurSel(st->rightTab);
    HWND panels[] = {st->middlePanel, st->rightPanel, st->splitter};
    for (int index = 0; index < 3; ++index)
        st->compactPanelExStyles[index] = GetWindowLongPtrW(panels[index], GWL_EXSTYLE);
    st->compactAttached = true;
    bool attached = true;
    for (HWND panel : panels) {
        if (!SetParent(panel, floating)) { attached = false; break; }
        SetWindowLongPtrW(panel, GWL_EXSTYLE, GetWindowLongPtrW(panel, GWL_EXSTYLE) | WS_EX_CONTROLPARENT);
    }
    if (!attached) {
        leaveCompactMode(st);
        return;
    }
    TabCtrl_SetCurSel(st->middleTab, 0);
    TabCtrl_SetCurSel(st->rightTab, 0);
    showMiddleResultPage(st);
    showRightInfoPage(st);
    st->compactSavedResultHorizontalOffset = GetScrollPos(st->resultList, SB_HORZ);
    st->compactSavedResultColumnWidths.clear();
    for (int col = 0; col < Header_GetItemCount(ListView_GetHeader(st->resultList)); ++col) {
        st->compactSavedResultColumnWidths.push_back(ListView_GetColumnWidth(st->resultList, col));
        if (!compactResultColumnVisible(col)) ListView_SetColumnWidth(st->resultList, col, 0);
    }
    SetWindowSubclass(st->resultList, compactReportListProc, REGULAR_COMPACT_REPORT_SUBCLASS,
                      reinterpret_cast<DWORD_PTR>(st));
    ListView_Scroll(st->resultList, -GetScrollPos(st->resultList, SB_HORZ), 0);
    st->compactSavedHorizontalOffset = GetScrollPos(st->reportList, SB_HORZ);
    st->compactSavedColumnWidths.clear();
    for (int col = 0; col < REGULAR_REPORT_COLUMN_COUNT; ++col) {
        st->compactSavedColumnWidths.push_back(ListView_GetColumnWidth(st->reportList, col));
        if (!compactReportColumnVisible(col)) ListView_SetColumnWidth(st->reportList, col, 0);
    }
    SetWindowSubclass(st->reportList, compactReportListProc, REGULAR_COMPACT_REPORT_SUBCLASS,
                      reinterpret_cast<DWORD_PTR>(st));
    // Start at the sample column even if the full page had scrolled horizontally.
    const int horizontalOffset = GetScrollPos(st->reportList, SB_HORZ);
    ListView_Scroll(st->reportList, -horizontalOffset, 0);
    for (HWND control : {st->leftPanel, st->bottomPanel, st->middleTab,
                         st->rightTab, st->compactButton}) ShowWindow(control, SW_HIDE);
    regularApplyFont(floating, st->ctx.uiFont);
    updateCompactSummary(st);
    layout(st->hwnd, st);
    // Account for the actual list borders and vertical scrollbar: the initial viewport
    // ends exactly after group, English name and result, independent of DPI or column sizes.
    RECT resultClient{}, floatingRect{};
    GetClientRect(st->resultList, &resultClient);
    GetWindowRect(floating, &floatingRect);
    const int desiredWidth = floatingRect.right - floatingRect.left +
        compactResultMainColumnsWidth(st) - resultClient.right;
    SetWindowPos(floating, nullptr, 0, 0,
                 std::min(desiredWidth, int(monitor.rcWork.right - monitor.rcWork.left)),
                 floatingRect.bottom - floatingRect.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    hideOtherProgramWindows(st);
    ShowWindow(floating, SW_SHOW);
    SetForegroundWindow(floating);
    SetFocus(st->reportList);
}

// ============================================================================
// Query orchestration
// ============================================================================

search::QueryInput buildReportQueryInput(RegularReportState* st) {
    search::QueryInput input;
    if (!st) return input;
    input.start_date = regularDatePickerValue(st->inspectDatePicker);
    input.end_date = input.start_date;
    input.room_code = st->selectedRoomCode;
    input.mach_code = st->selectedMachineCode;
    input.limit = 0;
    input.include_manual_review = true;
    return input;
}

void runReportQuery(RegularReportState* st, bool preserveState) {
    if (!st || search::trim(st->selectedMachineCode).empty()) return;
    if (search::build_connection_string_w(st->ctx.dbSettings).empty()) {
        MessageBoxW(reportOwner(st), L"请先在\"设置\"中填写数据库连接信息。", L"缺少数据库设置", MB_ICONWARNING);
        return;
    }
    regularFinishResultEdit(st, RegularResultEditExit::leave, false);
    if (!preserveState) {
        resetComparison(st);
        st->resultCache.invalidate();
        st->resultQueryTask.cancel();
        ++st->resultQueryGeneration;
        st->resultQueryLoading = false;
        st->pictureQueryTask.cancel();
        ListView_DeleteAllItems(st->reportList);
        ListView_DeleteAllItems(st->resultList);
        st->reportRows.clear(); st->resultRows.clear();
        regularSyncManualReviewPage(st, -1);
        updateCompactSummary(st);
        InvalidateRect(st->rightPanel, nullptr, TRUE);
        st->pictureQueryLoading = false; st->pictureRepNo.clear();
        ++st->pictureQueryGeneration;
        regularClearPictureView(st, L"");
        st->selectedReportIndex = -1; st->contextReportIndex = -1;
    }
    st->reportQueryLoading = true;
    const int gen = ++st->reportQueryGeneration;
    const auto settings = st->ctx.dbSettings;
    const auto input = buildReportQueryInput(st);
    const std::string qd = input.start_date;
    const HWND hwnd = st->hwnd;

    const bool queued = st->reportQueryTask.start<ReportLoadResult>(
        [settings, input, gen, preserveState, qd] {
            ReportLoadResult result;
            result.generation = gen;
            result.preserveState = preserveState;
            result.queryDate = qd;
            result.ok = search::run_report_query(
                settings, input, result.rows, result.connectionString, result.error);
            return result;
        },
        [hwnd](std::optional<ReportLoadResult> result, std::exception_ptr error) {
            auto* state = reinterpret_cast<RegularReportState*>(
                GetPropW(hwnd, REGULAR_REPORT_PROP_STATE));
            if (!state) return;
            if (error || !result) {
                state->reportQueryLoading = false;
                LOG_ERROR("Regular report query task failed");
                return;
            }
            finishReportQuery(state, hwnd,
                std::make_unique<ReportLoadResult>(std::move(*result)));
        });
    if (!queued) {
        st->reportQueryLoading = false;
        LOG_ERROR("Could not start regular report query task");
    }
}

void runAutoRefreshQuery(RegularReportState* st) {
    if (!st || st->reportQueryLoading || st->resultEdit) return;
    if (search::trim(st->selectedMachineCode).empty()) return;
    if (search::build_connection_string_w(st->ctx.dbSettings).empty()) return;
    runReportQuery(st, true);
}

bool inspectDateMatchesCurrentQuery(const RegularReportState* st) {
    if (!st) return false;
    const std::string d = regularDatePickerValue(st->inspectDatePicker);
    return !d.empty() && d == st->reportQueryDate;
}

void setInspectDateAndQuery(RegularReportState* st, SYSTEMTIME date, bool preserve) {
    if (!st || !st->inspectDatePicker) return;
    date = regularNormalizeDate(date);
    st->suppressInspectDateQuery = true;
    DateTime_SetSystemtime(st->inspectDatePicker, GDT_VALID, &date);
    st->suppressInspectDateQuery = false;
    if (!search::trim(st->selectedMachineCode).empty())
        runReportQuery(st, preserve && hasSelectedReportRow(st));
}

// ============================================================================
// Selection helpers
// ============================================================================

void selectReportRow(RegularReportState* st, int index) {
    if (!st || !st->reportList || index < 0 ||
        index >= static_cast<int>(st->reportRows.size())) return;
    ListView_SetItemState(st->reportList, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetItemState(st->reportList, index, LVIS_SELECTED | LVIS_FOCUSED,
                          LVIS_SELECTED | LVIS_FOCUSED);
    ListView_EnsureVisible(st->reportList, index, FALSE);
    // Auto-refresh restores selection while the user may be typing in another app.
    if (!st->compactAttached || GetForegroundWindow() == st->compactWindow)
        SetFocus(st->reportList);
}

void selectAdjacentReportRow(RegularReportState* st, int delta) {
    if (!st || !st->reportList || st->reportRows.empty()) return;
    int cur = ListView_GetNextItem(st->reportList, -1, LVNI_SELECTED);
    if (cur < 0) cur = st->selectedReportIndex;
    if (cur < 0 || cur >= static_cast<int>(st->reportRows.size()))
        cur = delta > 0 ? -1 : static_cast<int>(st->reportRows.size());
    const int next = std::max(0, std::min(
        static_cast<int>(st->reportRows.size()) - 1, cur + delta));
    if (next != cur) selectReportRow(st, next);
}

// 单条审核：读取参数/权限/最新报告状态，按原程序口径判定后写回。
// 首版只做 CONF='T'，无二次确认（用户确认 B9）；成功后刷新并自动跳下一条（B10）。
void regularAuditSelectedReport(RegularReportState* st) {
    if (!st) return;
    const int index = currentReportIndex(st);
    if (index < 0 || index >= static_cast<int>(st->reportRows.size())) {
        MessageBoxW(reportOwner(st), L"请先选择一条报告记录。", L"审核", MB_ICONINFORMATION);
        return;
    }
    regularFinishResultEdit(st, RegularResultEditExit::leave, false);
    if (st->resultDrafts.count({st->reportConnectionString, st->reportRows[index].rep_no})) {
        MessageBoxW(reportOwner(st), L"当前验单有未保存的结果修改，请按 F2 保存后再审核。",
                    L"审核", MB_ICONINFORMATION);
        return;
    }
    if (st->reportConnectionString.empty()) {
        MessageBoxW(reportOwner(st), L"请先查询报告后再审核。", L"审核", MB_ICONINFORMATION);
        return;
    }
    if (st->ctx.employee_id <= 0) {
        MessageBoxW(reportOwner(st), L"当前登录身份缺少员工编号，无法审核。", L"审核",
                    MB_ICONWARNING);
        return;
    }
    const std::string auditor_id = std::to_string(st->ctx.employee_id);
    const std::string auditor_name = search::wide_to_utf8(st->ctx.employee_name);
    const std::string rep_no = st->reportRows[static_cast<size_t>(index)].rep_no;

    HCURSOR old_cursor = GetCursor();
    SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    bool failed = false;
    std::wstring failure_message;
    std::string error;

    search::AuditConfig config;
    if (!search::query_audit_config(st->reportConnectionString, config, error)) {
        failed = true;
        failure_message = L"读取审核参数失败，请稍后重试。";
    }
    bool is_review = false;
    if (!failed && !search::query_audit_permission(
                       st->reportConnectionString, auditor_id, is_review, error)) {
        failed = true;
        failure_message = L"读取审核权限失败，请稍后重试。";
    }
    search::AuditReportState state;
    if (!failed && !search::query_audit_report_state(
                       st->reportConnectionString, rep_no, state, error)) {
        failed = true;
        failure_message = L"读取报告状态失败，请刷新后重试。";
    }

    search::AuditReviewer reviewer;
    reviewer.employee_id = auditor_id;  // 当前登录人
    reviewer.name = auditor_name;
    if (!failed && !search::query_audit_reviewer(
                       st->reportConnectionString, rep_no, auditor_id, config, reviewer, error)) {
        failed = true;
        failure_message = L"读取审核人失败，请稍后重试。";
    }
    const std::string resolved_auditor =
        reviewer.employee_id.empty() ? auditor_id : reviewer.employee_id;

    search::AuditBlocker blocker = search::AuditBlocker::none;
    search::AuditOutcome outcome;
    if (!failed) {
        LOG_INFO("regular_report audit check rep_no=" + rep_no +
                 " oper_code=" + state.oper_code +
                 " auditor=" + resolved_auditor +
                 " current=" + auditor_id +
                 " mode=" + std::to_string(config.same_person_mode()) +
                 " 4149=" + config.v4149 + " 4110=" + config.v4110);
        blocker = search::evaluate_audit(config, state, is_review, resolved_auditor, auditor_id);
        bool proceed = (blocker == search::AuditBlocker::none) && !failed;

        // 4141 自定义审核规则
        if (proceed && config.custom_rules_enabled()) {
            search::CustomAuditRules rules;
            search::CustomAuditHeader header;
            std::vector<search::CustomAuditEntry> entries;
            if (!search::query_custom_audit_rules(st->reportConnectionString, rep_no, rules,
                                                  header, entries, error)) {
                failed = true;
                failure_message = L"读取审核规则失败，请稍后重试。";
                proceed = false;
            } else if (rules.is_rule) {
                const std::string rule_message =
                    search::evaluate_custom_audit_rules(rules, header, entries);
                if (!rule_message.empty()) {
                    const std::wstring wmsg = search::utf8_to_wide(rule_message);
                    SetCursor(old_cursor);
                    if (config.custom_rules_hard_block()) {
                        MessageBoxW(reportOwner(st), (wmsg + L",不能审核").c_str(),
                                    L"审核提示", MB_ICONWARNING);
                        return;
                    }
                    if (MessageBoxW(reportOwner(st),
                                    (wmsg + L"是否继续审核报告?").c_str(),
                                    L"审核提示", MB_YESNO | MB_ICONWARNING) != IDYES) {
                        return;
                    }
                    SetCursor(LoadCursorW(nullptr, IDC_WAIT));
                }
            }
        }

        // 4405 负数结果确认
        if (proceed && config.negative_result_confirm()) {
            std::vector<search::AuditEntry> entries;
            if (!search::query_audit_entries(st->reportConnectionString, rep_no, entries, error)) {
                failed = true;
                failure_message = L"读取结果明细失败，请稍后重试。";
                proceed = false;
            } else {
                const auto negatives = search::negative_results(entries);
                if (!negatives.empty()) {
                    std::wstring msg = L"确定要审核【" + search::utf8_to_wide(state.oper_no) +
                                       L"】【" + search::utf8_to_wide(state.name) +
                                       L"】的检验单吗？\r\n以下项目存在负数结果：\r\n";
                    for (const auto& negative : negatives) {
                        msg += L"【" + search::utf8_to_wide(negative.first) + L"】：" +
                               search::utf8_to_wide(negative.second) + L"\r\n";
                    }
                    SetCursor(old_cursor);
                    if (MessageBoxW(reportOwner(st), msg.c_str(), L"询问",
                                    MB_YESNO | MB_ICONWARNING) != IDYES) {
                        return;
                    }
                    SetCursor(LoadCursorW(nullptr, IDC_WAIT));
                }
            }
        }

        // 4507 审核二次确认
        if (proceed && !failed && config.audit_confirm()) {
            const std::wstring msg = L"确定要审核【" + search::utf8_to_wide(state.oper_no) +
                                     L"】【" + search::utf8_to_wide(state.name) +
                                     L"】的检验单吗？";
            SetCursor(old_cursor);
            if (MessageBoxW(reportOwner(st), msg.c_str(), L"询问",
                            MB_YESNO | MB_ICONWARNING) != IDYES) {
                return;
            }
            SetCursor(LoadCursorW(nullptr, IDC_WAIT));
        }

        // 4804/4242 危急值检查（阶段一：只读检测 + 提示，不写库、不弹登记框）
        if (proceed && !failed && config.critical_value_check_enabled()) {
            std::vector<search::CriticalResultItem> critical_items;
            std::vector<search::CriticalBoundCandidate> critical_bounds;
            if (!search::query_critical_items(st->reportConnectionString, rep_no, critical_items,
                                              error) ||
                !search::query_critical_bounds(st->reportConnectionString, state.mach_code,
                                               critical_bounds, error)) {
                failed = true;
                failure_message = L"读取危急值配置失败，请稍后重试。";
                proceed = false;
            } else {
                const AgeDisplayParts age_parts = regularSplitAgeDisplayText(state.age);
                const auto hits = search::evaluate_critical_values(
                    critical_items, critical_bounds, state.samp_code, state.sex, age_parts.value,
                    age_parts.unit, state.dept_code, config.string_critical_mode());
                LOG_INFO("regular_report critical check rep_no=" + rep_no + " 4804=" + config.v4804 +
                         " 4242=" + config.v4242 + " 4247=" + config.v4247 +
                         " items=" + std::to_string(critical_items.size()) +
                         " bounds=" + std::to_string(critical_bounds.size()) +
                         " hits=" + std::to_string(hits.size()));
                if (!hits.empty()) {
                    std::wstring critical_message;
                    for (const auto& hit : hits) {
                        critical_message +=
                            L"请注意:[样本号:" + search::utf8_to_wide(state.oper_no) +
                            L" 病人姓名: " + search::utf8_to_wide(state.name) + L" 项目: " +
                            search::utf8_to_wide(hit.item_name) + L" " +
                            search::utf8_to_wide(hit.result) + L"]是危急值结果!危急下限【" +
                            search::utf8_to_wide(hit.lower) + L"】、危急上限【" +
                            search::utf8_to_wide(hit.upper) + L"】\r\n";
                    }
                    MessageBoxW(reportOwner(st), critical_message.c_str(), L"提示",
                                MB_ICONWARNING | MB_OK);
                }
            }
        }

        // 4222 危急值报告必须已发送危机值消息
        if (proceed && !failed && config.crisis_message_required()) {
            bool is_critical = false;
            bool has_message = false;
            if (!search::query_crisis_message_state(st->reportConnectionString, rep_no, is_critical,
                                                    has_message, error)) {
                failed = true;
                failure_message = L"读取危机值消息失败，请稍后重试。";
                proceed = false;
            } else if (is_critical && !has_message) {
                MessageBoxW(reportOwner(st), L"请发送危机值消息", L"提示", MB_ICONWARNING);
                return;
            }
        }

        // 4246 项目阈值规则
        if (proceed && !failed && config.item_audit_rules_enabled()) {
            std::vector<search::AuditEntry> entries;
            std::vector<search::ItemAuditRule> rules;
            if (!search::query_audit_entries(st->reportConnectionString, rep_no, entries, error) ||
                !search::query_item_audit_rules(st->reportConnectionString, state.mach_code, rules,
                                                error)) {
                failed = true;
                failure_message = L"读取项目审核规则失败，请稍后重试。";
                proceed = false;
            } else {
                auto previous = [&](const std::string& item_code) -> search::PreviousAuditResult {
                    search::PreviousAuditResult prev;
                    std::string prev_error;
                    if (!search::query_previous_audit_result(st->reportConnectionString,
                                                             state.reg_no, rep_no, item_code,
                                                             prev, prev_error)) {
                        failed = true;
                        error = prev_error;
                    }
                    return prev;
                };
                const std::string rule_message = search::evaluate_item_audit_rules(
                    state.oper_no, rules, entries, previous);
                if (!failed && !rule_message.empty()) {
                    const std::wstring wmsg = search::utf8_to_wide(rule_message);
                    SetCursor(old_cursor);
                    if (MessageBoxW(reportOwner(st),
                                    (wmsg + L"是继续审核，取消为不审核").c_str(),
                                    L"询问", MB_YESNO | MB_ICONWARNING) != IDYES) {
                        return;
                    }
                    SetCursor(LoadCursorW(nullptr, IDC_WAIT));
                }
                if (failed) {
                    failure_message = L"读取上次结果失败，请稍后重试。";
                    proceed = false;
                }
            }
        }

        // 4527 项目数核对
        if (proceed && !failed && config.item_count_check_enabled() &&
            !search::trim(state.txm_no).empty()) {
            int expected = 0;
            int actual = 0;
            if (!search::query_item_audit_counts(st->reportConnectionString, rep_no, state.txm_no,
                                                 state.mach_code, expected, actual, error)) {
                failed = true;
                failure_message = L"读取项目数失败，请稍后重试。";
                proceed = false;
            } else if (expected != actual) {
                const std::wstring msg =
                    L"医嘱匹配的项目数为[" + std::to_wstring(expected) + L"]个，实际项目数为[" +
                    std::to_wstring(actual) + L"]个！是否继续审核报告?";
                SetCursor(old_cursor);
                if (MessageBoxW(reportOwner(st), msg.c_str(), L"询问",
                                MB_YESNO | MB_ICONWARNING) != IDYES) {
                    return;
                }
                SetCursor(LoadCursorW(nullptr, IDC_WAIT));
            }
        }

        // 4443 同人检查：2=拦截，1=确认
        if (proceed && !failed &&
            search::audit_same_person_effective(state, resolved_auditor, auditor_id)) {
            if (config.same_person_mode() == 2) {
                MessageBoxW(reportOwner(st),
                            search::audit_blocker_message(search::AuditBlocker::same_person_blocked),
                            L"审核提示", MB_ICONWARNING);
                return;
            }
            if (config.same_person_mode() == 1) {
                SetCursor(old_cursor);
                if (MessageBoxW(reportOwner(st), L"检验者与审核者相同，是否继续？", L"审核提示",
                                MB_YESNO | MB_ICONWARNING) != IDYES) {
                    return;
                }
                SetCursor(LoadCursorW(nullptr, IDC_WAIT));
            }
        }

        if (proceed && !failed) {
            const search::AuditPlan plan = search::build_audit_plan(
                config, state, resolved_auditor, auditor_name, auditor_id);
            if (!search::execute_audit(st->reportConnectionString, plan, outcome, error)) {
                failed = true;
                failure_message = L"审核写回失败，请稍后重试。";
            }
        }
    }
    SetCursor(old_cursor);

    if (failed) {
        LOG_WARN("regular_report audit failed rep_no=" + rep_no + " error=" + error);
        MessageBoxW(reportOwner(st), failure_message.c_str(), L"审核", MB_ICONWARNING);
        return;
    }
    if (blocker != search::AuditBlocker::none) {
        MessageBoxW(reportOwner(st), search::audit_blocker_message(blocker), L"审核",
                    MB_ICONWARNING);
        return;
    }
    if (outcome.report_state_changed) {
        runReportQuery(st, true);
        MessageBoxW(reportOwner(st),
                    L"验单状态已变化，可能已审核或已标记为复查。本次未审核。",
                    L"审核", MB_ICONINFORMATION);
        return;
    }

    LOG_INFO("regular_report audit ok rep_no=" + rep_no + " oper_no=" + state.oper_no +
             " auditor=" + resolved_auditor + " conf=T");
    st->pendingAuditAdvance = true;
    st->pendingAuditRepNo = rep_no;
    runReportQuery(st, true);
}

int currentReportIndex(const RegularReportState* st) {
    if (!st) return -1;
    if (st->reportList) {
        const int sel = ListView_GetNextItem(st->reportList, -1, LVNI_SELECTED);
        if (sel >= 0 && sel < static_cast<int>(st->reportRows.size())) return sel;
    }
    if (st->selectedReportIndex >= 0 &&
        st->selectedReportIndex < static_cast<int>(st->reportRows.size()))
        return st->selectedReportIndex;
    return -1;
}

struct ReportSendResult {
    bool confirmed = false;
    search::ReportSendStatus status{};
    bool notificationFailed = false;
    bool nextFailed = false;
    std::string nextReport;
};

void regularSendSelectedReport(RegularReportState* st) {
    if (!st || app::window_task_detail::sessionSuspended() || st->reportSendTask.active()) return;
    const int index = currentReportIndex(st);
    const HWND owner = reportOwner(st);
    if (index < 0 || st->reportConnectionString.empty()) {
        MessageBoxW(owner, L"请选择要发送的报告。", L"发送", MB_ICONINFORMATION);
        return;
    }
    const auto report = st->reportRows[static_cast<size_t>(index)];
    regularFinishResultEdit(st, RegularResultEditExit::leave, false);
    if (st->resultDrafts.count({st->reportConnectionString, report.rep_no})) {
        MessageBoxW(owner, L"当前验单有未保存的结果修改，请先核对。", L"发送", MB_ICONINFORMATION);
        return;
    }
    const wchar_t* eligibility = nullptr;
    if (st->ctx.employee_id <= 0 || st->ctx.login_code.empty())
        eligibility = L"当前登录身份不完整，无法发送。";
    else if (report.conf == "S") eligibility = L"当前验单已经发送。";
    else if (report.conf != "T" || report.chk_flag != "T") eligibility = L"请先审核当前验单。";
    else if (report.need_inspect) eligibility = L"当前验单需要复查，无法发送。";
    if (eligibility) {
        MessageBoxW(owner, eligibility, L"发送", MB_ICONINFORMATION);
        return;
    }

    const auto connection = st->reportConnectionString;
    const auto queryDate = st->reportQueryDate;
    const auto machine = st->selectedMachineCode;
    const auto room = st->selectedRoomCode;
    const auto login = search::wide_to_utf8(st->ctx.login_code);
    const auto employee = st->ctx.employee_id;
    const auto sender = st->ctx.employee_name;
    const HWND hwnd = st->hwnd;
    const std::filesystem::path install(search::trasen_install_directory());
    wchar_t patientType[8]{};
    if (install.is_absolute())
        GetPrivateProfileStringW(L"window", L"Check", L"", patientType, 8, (install / L"jy.ini").c_str());
    const auto defaultType = search::wide_to_utf8(patientType);
    EnableWindow(GetDlgItem(st->middlePanel, REGULAR_IDC_SEND_REPORT), FALSE);
    const bool queued = st->reportSendTask.start<ReportSendResult>(
        [connection, report, employee, login, sender, defaultType](app::WindowTaskContext task) {
            ReportSendResult result;
            std::string error;
            result.confirmed = search::send_regular_report(connection, report, employee, login,
                                                            result.status, error);
            if (!result.confirmed) LOG_WARN("regular_report send: " + error);
            if (!result.confirmed || result.status != search::ReportSendStatus::sent || task.cancelled())
                return result;
            search::ReportNotification notification;
            result.notificationFailed = !search::query_report_notification(connection, report.rep_no,
                                                                               notification, error) ||
                                         !regularNotifyDoctorStations(notification, sender);
            if (result.notificationFailed) LOG_WARN("regular_report doctor station notification failed");
            if (task.cancelled()) return result;
            bool nextUnavailable = false;
            if (!search::advance_after_report_send(connection, report.rep_no, employee, defaultType,
                                                    result.nextReport, nextUnavailable, error)) {
                LOG_WARN("regular_report next sample: " + error);
                result.nextFailed = true;
            } else {
                result.nextFailed = nextUnavailable;
            }
            return result;
        },
        [hwnd, connection, queryDate, machine, room, repNo = report.rep_no](
            std::optional<ReportSendResult> result, std::exception_ptr) {
            auto* state = reinterpret_cast<RegularReportState*>(GetPropW(hwnd, REGULAR_REPORT_PROP_STATE));
            if (!state) return;
            EnableWindow(GetDlgItem(state->middlePanel, REGULAR_IDC_SEND_REPORT), TRUE);
            const bool sameView = state->reportConnectionString == connection &&
                state->reportQueryDate == queryDate && state->selectedMachineCode == machine &&
                state->selectedRoomCode == room && inspectDateMatchesCurrentQuery(state);
            const int selected = currentReportIndex(state);
            using Status = search::ReportSendStatus;
            if (!result || !result->confirmed) {
                if (sameView) runReportQuery(state, true);
                MessageBoxW(reportOwner(state), L"未能确认发送结果，请刷新后核对验单状态。",
                            L"发送", MB_ICONWARNING);
                return;
            }
            if (result->status == Status::sent) {
                if (sameView) {
                    if (selected >= 0 && state->reportRows[static_cast<size_t>(selected)].rep_no == repNo)
                        state->pendingSentNextRepNo = result->nextReport;
                    runReportQuery(state, true);
                }
                if (result->notificationFailed || result->nextFailed) {
                    std::wstring message = L"验单已发送。";
                    if (result->notificationFailed) message += L"医生站即时通知提交失败。";
                    if (result->nextFailed) message += L"未能定位或创建下一样本，请刷新后核对。";
                    MessageBoxW(reportOwner(state), message.c_str(), L"发送", MB_ICONWARNING);
                }
                return;
            }
            const wchar_t* message = L"验单审核状态已变化，请刷新后核对。";
            switch (result->status) {
                case Status::report_changed: if (sameView) runReportQuery(state, true); break;
                case Status::needs_review: message = L"当前验单需要复查，无法发送。"; break;
                case Status::permission_denied: message = L"当前账号没有发送权限。"; break;
                case Status::external_interface: message = L"当前验单涉及外部发送接口，请在原 Trasen 中处理。"; break;
                case Status::shared_barcode: message = L"同一条码关联其他验单，请在原 Trasen 中核对后发送。"; break;
                case Status::sent: break;
            }
            MessageBoxW(reportOwner(state), message, L"发送", MB_ICONINFORMATION);
        });
    if (!queued) {
        EnableWindow(GetDlgItem(st->middlePanel, REGULAR_IDC_SEND_REPORT), TRUE);
        MessageBoxW(owner, L"未能启动发送任务，请稍后重试。", L"发送", MB_ICONWARNING);
    }
}

const wchar_t* cancelAuditMessage(search::CancelAuditStatus status) {
    using Status = search::CancelAuditStatus;
    switch (status) {
        case Status::saved: return L"已取消审核。";
        case Status::report_changed: return L"验单状态已变化，请刷新后核对。";
        case Status::unsupported_config: return L"当前配置涉及暂未接入的撤回流程，请在原 Trasen 中处理。";
        case Status::permission_denied: return L"当前账号没有取消此验单审核的权限。";
        case Status::expired: return L"报告已超过系统设置的取消审核时限。";
        case Status::invalid_reason: return L"取消原因或字典设置已变化，请重新选择。";
        case Status::shared_barcode: return L"同一条码还关联其他已审核或已发送验单，请在原 Trasen 中核对处理。";
        case Status::sent_director_required: return L"当前设置要求主任组权限才能取消已发送的验单。";
    }
    return L"无法取消审核。";
}

void regularCancelAudit(RegularReportState* st, const std::string& connection,
                         const std::string& rep_no, const std::string& expected_state,
                         const std::wstring& label) {
    const HWND window = st->hwnd;
    const auto session = app::window_task_detail::sessionGeneration();
    const auto settings = st->ctx.dbSettings;
    if (st->ctx.employee_id <= 0 || st->ctx.login_code.empty() ||
        search::wide_to_utf8(search::build_connection_string_w(settings)) != connection) {
        MessageBoxW(reportOwner(st), L"无法验证当前验单的登录身份，请刷新后重试。",
                    L"取消审核", MB_ICONWARNING);
        return;
    }
    search::CancelAuditPreview preview;
    std::string error;
    if (!search::query_cancel_audit_preview(connection, rep_no, preview, error)) {
        LOG_WARN("regular_report cancel audit preview failed: " + error);
        MessageBoxW(reportOwner(st), L"读取验单或取消原因失败。", L"取消审核", MB_ICONWARNING);
        return;
    }
    if (preview.report_time.empty() || preview.state != expected_state) {
        runReportQuery(st, true);
        MessageBoxW(reportOwner(st), cancelAuditMessage(search::CancelAuditStatus::report_changed),
                    L"取消审核", MB_ICONINFORMATION);
        return;
    }
    if (preview.reason_required && preview.reasons.empty()) {
        MessageBoxW(reportOwner(st), L"当前设置要求选择取消原因，但原因字典为空。",
                    L"取消审核", MB_ICONWARNING);
        return;
    }
    const auto loginCode = st->ctx.login_code;
    const auto employeeId = st->ctx.employee_id;
    RegularCancelAuditConfirmation confirmation;
    const auto choice = regularShowCancelAuditDialog(reportOwner(st), preview, settings, label,
                                                     loginCode, employeeId, confirmation);
    if (GetPropW(window, REGULAR_REPORT_PROP_STATE) != st ||
        app::window_task_detail::sessionSuspended() ||
        app::window_task_detail::sessionGeneration() != session ||
        st->reportConnectionString != connection) return;
    if (choice == RegularCancelAuditDialogResult::failed) {
        MessageBoxW(reportOwner(st), L"无法打开取消审核窗口。", L"取消审核", MB_ICONWARNING);
        return;
    }
    if (choice != RegularCancelAuditDialogResult::confirmed) return;

    search::CancelAuditStatus status{};
    const bool ok = search::cancel_report_audit(connection, rep_no, preview,
        std::to_string(employeeId), search::wide_to_utf8(loginCode),
        search::wide_to_utf8(confirmation.employee_name), confirmation.reason, status, error);
    if (!ok) LOG_WARN("regular_report cancel audit failed: " + error);
    const HWND owner = reportOwner(st);
    runReportQuery(st, true);
    MessageBoxW(owner, ok ? cancelAuditMessage(status) : L"未能确认取消审核结果，请刷新验单后核对。",
                L"取消审核", ok ? MB_ICONINFORMATION : MB_ICONWARNING);
}

bool hasSelectedReportRow(const RegularReportState* st) {
    return st && st->reportList && ListView_GetNextItem(st->reportList, -1, LVNI_SELECTED) >= 0;
}

// ============================================================================
// Data display — report rows
// ============================================================================

std::array<std::wstring, REGULAR_REPORT_COLUMN_COUNT> reportDisplayValues(
    const search::ReportRow& d) {
    auto w = [](const std::string& s) { return search::utf8_to_wide(s); };
    std::array<std::wstring, REGULAR_REPORT_COLUMN_COUNT> v{};
    v[REGULAR_RIGHT_REPORT_SAMPLE_COL] = w(d.oper_no); v[REGULAR_RIGHT_REPORT_NAME_COL] = w(d.name);
    v[2] = w(d.sex); v[3] = w(d.age);
    v[4] = w(d.order_text); v[5] = w(d.dept_name); v[6] = w(d.bed_code);
    v[REGULAR_RIGHT_REPORT_PRINT_COL] = w(search::display_binary_print_flag(d.zymz_print));
    v[8] = w(d.patient_type); v[9] = w(d.requester); v[10] = w(d.group_name);
    v[11] = w(d.rep_no); v[12] = w(d.chk_flag); v[13] = w(d.conf);
    v[14] = w(d.txm_no); v[15] = w(d.group_name); v[16] = w(d.sample_name);
    v[17] = w(d.note); v[18] = w(d.dean_oper);
    v[19] = w(regularSlashDateTimeMinute(d.chk_date));
    v[20] = w(regularSlashDateTimeMinute(d.collection_time));
    v[21] = w(regularSlashDate(d.inspect_date));
    v[22] = w(regularSlashDateTimeMinute(d.rep_time));
    v[23] = w(d.fee); v[24] = w(d.req_doctor); v[25] = w(d.diag_name);
    v[26] = w(d.reg_no); v[27] = w(d.create_time); v[28] = w(d.patient_phone);
    return v;
}

bool reportDisplayEqual(const search::ReportRow& l, const search::ReportRow& r) {
    return reportDisplayValues(l) == reportDisplayValues(r);
}

void insertReportRow(HWND list, int row, const search::ReportRow& d) {
    const auto vals = reportDisplayValues(d);
    LVITEMW item{}; item.mask = LVIF_TEXT; item.iItem = row;
    item.pszText = const_cast<wchar_t*>(vals[0].c_str());
    ListView_InsertItem(list, &item);
    for (int c = 1; c < REGULAR_REPORT_COLUMN_COUNT; ++c)
        setCell(list, row, c, vals[static_cast<size_t>(c)].c_str());
}

void updateReportRowCells(HWND list, int row, const search::ReportRow& d) {
    const auto vals = reportDisplayValues(d);
    for (int c = 0; c < REGULAR_REPORT_COLUMN_COUNT; ++c)
        setCellIfChanged(list, row, c, vals[static_cast<size_t>(c)]);
}

bool sameReportOrder(const std::vector<search::ReportRow>& oldR,
                     const std::vector<search::ReportRow>& newR) {
    if (oldR.size() != newR.size()) return false;
    for (size_t i = 0; i < oldR.size(); ++i)
        if (search::trim(oldR[i].id) != search::trim(newR[i].id)) return false;
    return true;
}

// Sort helpers
std::string reportSortValue(const search::ReportRow& r, int col) {
    switch (col) {
        case REGULAR_RIGHT_REPORT_SAMPLE_COL: return r.oper_no;
        case REGULAR_RIGHT_REPORT_NAME_COL: return r.name;
        case 2: return r.sex; case 3: return r.age;
        case 4: return r.order_text; case 5: return r.dept_name;
        case 6: return r.bed_code; case REGULAR_RIGHT_REPORT_PRINT_COL: return r.zymz_print;
        case 8: return r.patient_type; case 9: return r.requester;
        case 10: return r.group_name; case 11: return r.rep_no;
        case 12: return r.chk_flag; case 13: return r.conf; case 14: return r.txm_no;
        case 15: return r.group_name; case 16: return r.sample_name;
        case 17: return r.note; case 18: return r.dean_oper;
        case 19: return r.chk_date; case 20: return r.collection_time;
        case 21: return r.inspect_date; case 22: return r.rep_time;
        case 23: return r.fee; case 24: return r.req_doctor;
        case 25: return r.diag_name; case 26: return r.reg_no;
        case 27: return r.create_time; case 28: return r.patient_phone;
        default: return r.id;
    }
}

bool parseSortNumber(const std::string& v, double& out) {
    const std::string t = search::trim(v);
    if (t.empty()) return false;
    char* e = nullptr; out = std::strtod(t.c_str(), &e);
    return e && *e == '\0';
}

int compareReportSortValue(const search::ReportRow& a, const search::ReportRow& b, int col) {
    const std::string lv = search::trim(reportSortValue(a, col));
    const std::string rv = search::trim(reportSortValue(b, col));
    if (col == REGULAR_RIGHT_REPORT_SAMPLE_COL) {
        const int compared = regular_barcode::compare_sample_numbers(lv, rv);
        if (compared != 0) return compared;
    }
    double ln = 0, rn = 0;
    if (parseSortNumber(lv, ln) && parseSortNumber(rv, rn) && ln != rn)
        return ln < rn ? -1 : 1;
    if (lv != rv) return lv < rv ? -1 : 1;
    return search::trim(a.id) < search::trim(b.id) ? -1 :
           (search::trim(a.id) == search::trim(b.id) ? 0 : 1);
}

bool reportSampleLess(const search::ReportRow& a, const search::ReportRow& b) {
    const std::string l = search::trim(a.oper_no), r = search::trim(b.oper_no);
    const int compared = regular_barcode::compare_sample_numbers(l, r);
    if (compared != 0) return compared < 0;
    return search::trim(a.id) < search::trim(b.id);
}

void sortReportRowsForDisplay(RegularReportState* st, std::vector<search::ReportRow>& rows,
                              bool preserveSort) {
    if (preserveSort && st && st->reportSortColumn >= 0) {
        const int col = st->reportSortColumn;
        const bool asc = st->reportSortAscending;
        std::stable_sort(rows.begin(), rows.end(),
            [col, asc](const auto& a, const auto& b) {
                int c = compareReportSortValue(a, b, col);
                return asc ? c < 0 : c > 0;
            });
        return;
    }
    std::stable_sort(rows.begin(), rows.end(), reportSampleLess);
}

bool containsId(const std::vector<std::string>& ids, const std::string& id) {
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

void presentReportRows(RegularReportState* st,
                       const std::vector<search::ReportRow>* prev = nullptr) {
    if (!st || !st->reportList) return;
    if (prev && sameReportOrder(*prev, st->reportRows)) {
        SendMessageW(st->reportList, WM_SETREDRAW, FALSE, 0);
        for (size_t i = 0; i < st->reportRows.size(); ++i)
            updateReportRowCells(st->reportList, static_cast<int>(i), st->reportRows[i]);
        SendMessageW(st->reportList, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(st->reportList, nullptr, TRUE);
        InvalidateRect(st->rightPanel, nullptr, TRUE);
        return;
    }
    SendMessageW(st->reportList, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(st->reportList);
    for (size_t i = 0; i < st->reportRows.size(); ++i)
        insertReportRow(st->reportList, static_cast<int>(i), st->reportRows[i]);
    SendMessageW(st->reportList, WM_SETREDRAW, TRUE, 0);
    if (st->compactAttached) layoutCompactReportColumns(st);
    InvalidateRect(st->reportList, nullptr, TRUE);
    InvalidateRect(st->rightPanel, nullptr, TRUE);
}

void sortReportRowsByColumn(RegularReportState* st, int col) {
    if (!st || !st->reportList || st->reportRows.empty() || col < 0) return;
    if (st->reportSortColumn == col) st->reportSortAscending = !st->reportSortAscending;
    else { st->reportSortColumn = col; st->reportSortAscending = true; }
    const bool asc = st->reportSortAscending;

    std::string selId;
    const int sel = ListView_GetNextItem(st->reportList, -1, LVNI_SELECTED);
    if (sel >= 0 && sel < static_cast<int>(st->reportRows.size()))
        selId = st->reportRows[static_cast<size_t>(sel)].id;

    std::vector<std::string> chkIds;
    for (int idx : regularCheckedReportIndexes(st))
        chkIds.push_back(st->reportRows[static_cast<size_t>(idx)].id);

    std::stable_sort(st->reportRows.begin(), st->reportRows.end(),
        [col, asc](const auto& a, const auto& b) {
            int c = compareReportSortValue(a, b, col); return asc ? c < 0 : c > 0;
        });

    st->suppressReportSelectionQuery = true;
    presentReportRows(st);
    int rest = -1;
    for (int i = 0; i < static_cast<int>(st->reportRows.size()); ++i) {
        if (containsId(chkIds, st->reportRows[static_cast<size_t>(i)].id))
            ListView_SetCheckState(st->reportList, i, TRUE);
        if (!selId.empty() && st->reportRows[static_cast<size_t>(i)].id == selId) rest = i;
    }
    if (rest >= 0) {
        selectReportRow(st, rest); st->selectedReportIndex = rest;
        populateLeftPanelFromReport(st, rest);
    } else {
        st->selectedReportIndex = -1; populateLeftPanelFromReport(st, -1);
    }
    st->contextReportIndex = -1;
    st->suppressReportSelectionQuery = false;
}

// ============================================================================
// Result row display
// ============================================================================

std::string referenceRange(const search::ResultRow& r) {
    const std::string d = search::trim(r.downbound), u = search::trim(r.upbound);
    if (!d.empty() && !u.empty()) return d + "-" + u;
    return d.empty() ? u : d;
}

bool matchesStoolResultHighlight(const search::ResultRow& row) {
    constexpr char stoolRoutineGroupCode[] = "62209";
    constexpr char unseenResult[] = "未见";
    // Match the displayed reference to limit the rule to the relevant rows within the group.
    if (row.group_code != stoolRoutineGroupCode || referenceRange(row) != unseenResult) return false;
    const std::string value = search::trim(row.result);
    return !value.empty() && value != unseenResult;
}

const wchar_t* deviationMarker(const search::ResultRow& r) {
    const std::string v = search::trim(r.normal);
    if (v == "1") return L"↑";
    if (v == "5") return L"↓";
    return L"";
}

void insertResultRow(HWND list, int row, const search::ResultRow& d,
                     const std::string& groupName) {
    LVITEMW item{}; item.mask = LVIF_TEXT; item.iItem = row;
    wchar_t no[16]{}; wsprintfW(no, L"%d", row + 1);
    item.pszText = no;
    ListView_InsertItem(list, &item);
    setCell(list, row, 1, groupName);
    setCell(list, row, 2, d.item_eng);
    setCell(list, row, 3, d.item_name);
    setCell(list, row, 4, d.result);
    setCell(list, row, 5, deviationMarker(d));
    setCell(list, row, 6, referenceRange(d));
    setCell(list, row, 7, d.unit);
    setCell(list, row, 8, L"");
}

void presentResultRows(RegularReportState* st, bool redraw) {
    if (!st || !st->resultList) return;
    regularFinishResultEdit(st, RegularResultEditExit::discard);
    if (st->resultCache.key) {
        const auto& key = *st->resultCache.key;
        const auto draft = st->resultDrafts.find({key[0], key[1]});
        if (draft != st->resultDrafts.end()) {
            for (auto& row : st->resultRows) {
                const auto change = draft->second.find(row.entry_id);
                if (change != draft->second.end()) row.result = change->second.result;
            }
        }
    }
    std::stable_sort(st->resultRows.begin(), st->resultRows.end(), [](const auto& left, const auto& right) {
        return left.regular_display_position < right.regular_display_position;
    });
    SendMessageW(st->resultList, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(st->resultList);
    std::string prevGroup;
    for (size_t i = 0; i < st->resultRows.size(); ++i) {
        const std::string gn = search::trim(st->resultRows[i].group_name);
        const bool same = i > 0 && !gn.empty() && gn == prevGroup;
        insertResultRow(st->resultList, static_cast<int>(i),
                        st->resultRows[i], same ? "" : st->resultRows[i].group_name);
        prevGroup = gn;
    }
    if (redraw) {
        SendMessageW(st->resultList, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(st->resultList, nullptr, TRUE);
    }
}

// ============================================================================
// Left panel population from report
// ============================================================================

void populateLeftPanelFromReport(RegularReportState* st, int sel) {
    auto clr = [&]() {
        regularSetControlText(st->groupEdit, "");  regularSetControlText(st->sampleEdit, "");
        regularSetControlText(st->reportNoEdit, "");  regularSetControlText(st->operNoEdit, "");
        regularSetComboSingleText(st->patientTypeCombo, "");
        if (st->urgentCheck) SendMessageW(st->urgentCheck, BM_SETCHECK, BST_UNCHECKED, 0);
        regularSetControlText(st->urgentEdit, "");  regularSetControlText(st->barcodeEdit, "");
        regularSetControlText(st->regNoEdit, "");  regularSetControlText(st->patientNameEdit, "");
        regularSetControlText(st->sexEdit, "");  regularSetControlText(st->ageEdit, "");
        regularFillAgeUnitCombo(st->ageUnitCombo);
        regularSetControlText(st->bedEdit, "");  regularSetControlText(st->phoneEdit, "");
        regularSetControlText(st->deptEdit, "");  regularSetControlText(st->diagEdit, "");
        regularSetControlText(st->reqDoctorEdit, "");  regularSetControlText(st->feeEdit, "");
        regularSetControlText(st->testerEdit, "");  regularSetControlText(st->auditEdit, "");
        regularSetControlText(st->noteCodeEdit, "");  regularSetControlText(st->noteEdit, "");
        regularClearDatePickerValue(st->applyDatePicker);
        regularClearDatePickerValue(st->receiveDatePicker);
        regularClearDatePickerValue(st->machineDatePicker);
        regularClearDatePickerValue(st->reportDatePicker);
        regularSetControlText(st->collectDateEdit, "");
    };
    if (!st || sel < 0 || sel >= static_cast<int>(st->reportRows.size())) {
        if (st) { clr(); updateCompactSummary(st); }
        return;
    }
    const auto& r = st->reportRows[static_cast<size_t>(sel)];
    regularSetControlText(st->groupEdit, r.group_name);
    regularSetControlText(st->sampleEdit, r.sample_name);
    regularSetControlText(st->reportNoEdit, r.rep_no);
    regularSetControlText(st->operNoEdit, r.oper_no);
    regularSetComboSingleText(st->patientTypeCombo, r.patient_type);
    if (st->urgentCheck) SendMessageW(st->urgentCheck, BM_SETCHECK,
        regularReportUsesEmergencyTextColor(r) ? BST_CHECKED : BST_UNCHECKED, 0);
    regularSetControlText(st->urgentEdit, "");
    regularSetControlText(st->barcodeEdit, r.txm_no);
    regularSetControlText(st->regNoEdit, r.reg_no);
    regularSetControlText(st->patientNameEdit, r.name);
    regularSetControlText(st->sexEdit, r.sex);
    const auto age = regularSplitAgeDisplayText(r.age);
    regularSetControlText(st->ageEdit, age.value);
    regularFillAgeUnitCombo(st->ageUnitCombo, age.unit);
    regularSetControlText(st->bedEdit, r.bed_code);
    regularSetControlText(st->phoneEdit, r.patient_phone);
    regularSetControlText(st->deptEdit, r.dept_name);
    regularSetControlText(st->diagEdit, r.diag_name);
    regularSetControlText(st->reqDoctorEdit, r.req_doctor);
    regularSetControlText(st->feeEdit, r.fee);
    regularSetControlText(st->testerEdit, r.requester);
    regularSetControlText(st->auditEdit, r.dean_oper);
    regularSetControlText(st->noteCodeEdit, "");
    regularSetControlText(st->noteEdit, r.note);
    regularSetDatePickerValue(st->applyDatePicker, r.chk_date);
    regularSetDatePickerValue(st->receiveDatePicker, r.collection_time);
    regularSetDatePickerValue(st->machineDatePicker, r.create_time);
    regularSetDatePickerValue(st->reportDatePicker, r.rep_time);
    st->suppressInspectDateQuery = true;
    regularSetDatePickerValue(st->inspectDatePicker, r.inspect_date);
    st->suppressInspectDateQuery = false;
    regularSetControlText(st->collectDateEdit, "");
    updateCompactSummary(st);
}

// ============================================================================
// Sample input
// ============================================================================

std::string normalizeSampleNo(std::string v) {
    v = search::trim(std::move(v));
    if (v.empty()) return v;
    if (!std::all_of(v.begin(), v.end(), [](char c) { return c >= '0' && c <= '9'; }))
        return v;
    auto nz = v.find_first_not_of('0');
    return nz == std::string::npos ? "0" : v.substr(nz);
}

int findReportIndexBySampleNo(const RegularReportState* st, const std::string& input) {
    if (!st) return -1;
    const std::string exact = search::trim(input);
    if (exact.empty()) return -1;
    const std::string norm = normalizeSampleNo(exact);
    for (int i = 0; i < static_cast<int>(st->reportRows.size()); ++i) {
        const std::string s = search::trim(st->reportRows[static_cast<size_t>(i)].oper_no);
        if (s == exact || normalizeSampleNo(s) == norm) return i;
    }
    return -1;
}

int findReportIndexByRepNo(const RegularReportState* st, const std::string& repNo) {
    if (!st) return -1;
    const std::string target = search::trim(repNo);
    if (target.empty()) return -1;
    for (int i = 0; i < static_cast<int>(st->reportRows.size()); ++i) {
        if (search::trim(st->reportRows[static_cast<size_t>(i)].rep_no) == target) return i;
    }
    return -1;
}

// ============================================================================
// Query results dispatch
// ============================================================================

void querySelectedResults(RegularReportState* st, int sel) {
    if (st) regularSyncManualReviewPage(st, sel);
    // Selection notifications can be repeated while a report load is pending.
    if (st && sel >= 0 && sel < static_cast<int>(st->reportRows.size()) &&
        st->resultQueryLoading && st->resultCache.key &&
        *st->resultCache.key == reportCacheKey(st, sel)) return;
    if (st && sel >= 0 && sel < static_cast<int>(st->reportRows.size()) &&
        st->resultCache.key && *st->resultCache.key == reportCacheKey(st, sel) &&
        st->resultCache.current == regular_comparison::LoadPhase::Ready) {
        loadComparison(st);
        return;
    }
    regularFinishResultEdit(st, RegularResultEditExit::leave, false);
    resetComparison(st);
    if (st) st->resultCache.invalidate();
    if (st && (sel < 0 || sel >= static_cast<int>(st->reportRows.size()) ||
               search::trim(st->reportRows[static_cast<size_t>(sel)].rep_no) !=
                   st->highlightReportRepNo)) {
        st->highlightItemCodes.clear();
        st->highlightReportRepNo.clear();
    }
    if (!st || sel < 0 || sel >= static_cast<int>(st->reportRows.size())) {
        if (st) regularFinishResultEdit(st, RegularResultEditExit::discard);
        if (st && st->resultList) ListView_DeleteAllItems(st->resultList);
        if (st) {
            populateLeftPanelFromReport(st, -1);
            st->resultRows.clear(); st->selectedReportIndex = -1;
            st->contextReportIndex = -1; st->resultQueryLoading = false;
            st->resultQueryTask.cancel();
            ++st->resultQueryGeneration;
            st->pictureQueryLoading = false; st->pictureRepNo.clear();
            st->pictureQueryTask.cancel();
            ++st->pictureQueryGeneration;
            regularClearPictureView(st, L"");
        }
        return;
    }
    st->resultCache.select(reportCacheKey(st, sel));
    populateLeftPanelFromReport(st, sel);
    st->pictureQueryLoading = false; st->pictureRepNo.clear();
    st->pictureQueryTask.cancel();
    ++st->pictureQueryGeneration;
    regularClearPictureView(st, L"");
    regularQuerySelectedPicture(st, sel);
    if (TabCtrl_GetCurSel(st->rightTab) == 1) {
        st->selectedReportIndex = sel;
        loadComparison(st);
        return;
    }
    regularFinishResultEdit(st, RegularResultEditExit::discard);
    ListView_DeleteAllItems(st->resultList);
    st->resultRows.clear(); st->selectedReportIndex = sel;
    st->resultQueryLoading = true;
    st->resultCache.current = regular_comparison::LoadPhase::Loading;
    const int gen = ++st->resultQueryGeneration;
    const HWND hwnd = st->hwnd;
    const std::string conn = st->reportConnectionString;
    const std::string repNo = st->reportRows[static_cast<size_t>(sel)].rep_no;
    const bool queued = st->resultQueryTask.start<ResultLoadResult>(
        [conn, repNo, gen] {
            ResultLoadResult result;
            result.generation = gen;
            result.ok = search::load_result_rows(conn, repNo, result.rows, result.error,
                                                 search::ResultDisplayPositions::regular_report);
            return result;
        },
        [hwnd](std::optional<ResultLoadResult> result, std::exception_ptr error) {
            auto* state = reinterpret_cast<RegularReportState*>(
                GetPropW(hwnd, REGULAR_REPORT_PROP_STATE));
            if (!state) return;
            if (error || !result) {
                state->resultQueryLoading = false;
                state->resultCache.current = regular_comparison::LoadPhase::Failed;
                if (TabCtrl_GetCurSel(state->rightTab) == 1) loadComparison(state);
                LOG_ERROR("Regular report result task failed");
                return;
            }
            finishResultQuery(state, hwnd,
                std::make_unique<ResultLoadResult>(std::move(*result)));
        });
    if (!queued) {
        st->resultQueryLoading = false;
        st->resultCache.current = regular_comparison::LoadPhase::Failed;
        LOG_ERROR("Could not start regular report result task");
    }
}

// ============================================================================
// Query completion
// ============================================================================

void finishReportQuery(RegularReportState* st, HWND hwnd,
                       std::unique_ptr<ReportLoadResult> result) {
    if (!st || !result || result->generation != st->reportQueryGeneration) return;
    st->reportQueryLoading = false;
    if (!result->ok) {
        st->pendingSentNextRepNo.clear();
        MessageBoxW(reportOwner(st), search::utf8_to_wide(result->error).c_str(), L"查询失败", MB_ICONERROR);
        return;
    }
    regularFinishResultEdit(st, RegularResultEditExit::leave, false);
    // A successful list refresh is an explicit boundary for result freshness,
    // even when the selected report and its displayed metadata did not change.
    resetComparison(st);
    st->resultCache.invalidate();
    st->resultQueryTask.cancel();
    ++st->resultQueryGeneration;
    st->resultQueryLoading = false;
    const bool ps = result->preserveState;
    const std::vector<search::ReportRow> prev = st->reportRows;
    std::string selId;
    const int sel = st->reportList ? ListView_GetNextItem(st->reportList, -1, LVNI_SELECTED) : -1;
    if (sel >= 0 && sel < static_cast<int>(prev.size()))
        selId = search::trim(prev[static_cast<size_t>(sel)].id);

    std::vector<std::string> chkIds;
    if (ps) {
        for (int idx : regularCheckedReportIndexes(st))
            if (idx >= 0 && idx < static_cast<int>(prev.size()))
                chkIds.push_back(search::trim(prev[static_cast<size_t>(idx)].id));
    }
    const int top = ps && st->reportList ? ListView_GetTopIndex(st->reportList) : -1;

    sortReportRowsForDisplay(st, result->rows, ps);
    st->reportRows = std::move(result->rows);
    st->reportConnectionString = std::move(result->connectionString);
    st->reportQueryDate = std::move(result->queryDate);

    st->suppressReportSelectionQuery = true;
    presentReportRows(st, ps ? &prev : nullptr);
    int rest = -1;
    int pendingTarget = -1;
    if (ps) {
        for (int i = 0; i < static_cast<int>(st->reportRows.size()); ++i) {
            if (containsId(chkIds, st->reportRows[static_cast<size_t>(i)].id))
                ListView_SetCheckState(st->reportList, i, TRUE);
            if (!selId.empty() &&
                st->reportRows[static_cast<size_t>(i)].id == selId) rest = i;
        }
        if (top >= 0 && top < ListView_GetItemCount(st->reportList))
            ListView_EnsureVisible(st->reportList, top, FALSE);
    }
    if (st->pendingAuditAdvance) {
        if (ps) {
            const int audited = findReportIndexByRepNo(st, st->pendingAuditRepNo);
            if (audited >= 0) {
                rest = audited + 1 < static_cast<int>(st->reportRows.size())
                           ? audited + 1
                           : audited;
            }
        }
        st->pendingAuditAdvance = false;
        st->pendingAuditRepNo.clear();
    }
    if (!st->pendingSentNextRepNo.empty()) {
        const int next = ps ? findReportIndexByRepNo(st, st->pendingSentNextRepNo) : -1;
        if (next >= 0) rest = next;
        st->pendingSentNextRepNo.clear();
    }
    if (st->pendingOpenReport) {
        pendingTarget = findReportIndexByRepNo(st, st->pendingOpenRepNo);
        if (pendingTarget < 0 && !st->pendingOpenOperNo.empty()) {
            pendingTarget = findReportIndexBySampleNo(st, st->pendingOpenOperNo);
        }
        rest = pendingTarget;
    }
    if (rest >= 0) selectReportRow(st, rest);
    st->suppressReportSelectionQuery = false;

    if (st->pendingOpenReport) {
        st->pendingOpenReport = false;
        if (pendingTarget >= 0) {
            st->selectedReportIndex = pendingTarget;
            populateLeftPanelFromReport(st, pendingTarget);
            querySelectedResults(st, pendingTarget);
        } else {
            querySelectedResults(st, -1);
            MessageBoxW(reportOwner(st), L"已打开常规报告，但未在当前日期和仪器下找到目标报告。",
                        L"常规报告", MB_ICONINFORMATION);
        }
        st->pendingOpenRepNo.clear();
        st->pendingOpenOperNo.clear();
    } else if (ps) {
        if (rest >= 0) {
            st->selectedReportIndex = rest;
            populateLeftPanelFromReport(st, rest);
            querySelectedResults(st, rest);
        } else {
            querySelectedResults(st, -1);
        }
    } else if (!st->reportRows.empty()) {
        selectReportRow(st, 0);
        querySelectedResults(st, 0);
    } else {
        querySelectedResults(st, -1);
    }
}

void finishResultQuery(RegularReportState* st, HWND hwnd,
                       std::unique_ptr<ResultLoadResult> result) {
    if (!st || !result || result->generation != st->resultQueryGeneration) return;
    st->resultQueryLoading = false;
    if (!result->ok) {
        st->resultCache.current = regular_comparison::LoadPhase::Failed;
        if (TabCtrl_GetCurSel(st->rightTab) == 1) loadComparison(st);
        MessageBoxW(reportOwner(st), search::utf8_to_wide(result->error).c_str(),
                    L"查询项目明细失败", MB_ICONERROR);
        return;
    }
    regularFinishResultEdit(st, RegularResultEditExit::discard);
    st->resultRows = std::move(result->rows);
    st->resultCache.current = regular_comparison::LoadPhase::Ready;
    presentResultRows(st);
    loadComparison(st);
}

// ============================================================================
// Barcode printing
// ============================================================================

const search::ReportRow* contextReportRow(const RegularReportState* st) {
    if (!st || st->contextReportIndex < 0 ||
        st->contextReportIndex >= static_cast<int>(st->reportRows.size())) return nullptr;
    return &st->reportRows[static_cast<size_t>(st->contextReportIndex)];
}

search::BarcodeLabelPayload barcodePayloadForReport(const search::ReportRow& r,
                                                    const std::string& gn,
                                                    const std::string& machineCode) {
    return regular_machine::barcode_payload(r, gn, regularSlashDate(r.chk_date), machineCode);
}

}  // namespace

// ============================================================================
// Exported wrappers (regular* functions declared in state.h)
// ============================================================================

void regularSaveEditedResultAndAdvance(RegularReportState* st) {
    using Status = search::SaveReportResultsStatus;
    const HWND window = st->hwnd;
    const int row = st->resultEditRow;
    if (!st->resultEditKey || row < 0 || row >= static_cast<int>(st->resultRows.size())) return;
    const auto key = *st->resultEditKey;
    if (!isCurrentResultReport(window, st, key)) return;
    const HWND owner = GetAncestor(reportOwner(st), GA_ROOT);
    const auto id = st->resultRows[row].entry_id;
    const auto nextId = row + 1 < static_cast<int>(st->resultRows.size())
        ? st->resultRows[row + 1].entry_id : std::string{};
    regularFinishResultEdit(st, RegularResultEditExit::confirm);
    const auto findRow = [st](const std::string& entryId) {
        const auto it = std::find_if(st->resultRows.begin(), st->resultRows.end(),
            [&](const auto& item) { return item.entry_id == entryId; });
        return static_cast<int>(it - st->resultRows.begin());
    };
    auto draft = st->resultDrafts.find(key);
    if (draft == st->resultDrafts.end() || draft->second.find(id) == draft->second.end()) {
        if (!nextId.empty()) regularBeginResultEdit(st, row + 1);
        return;
    }
    search::SaveReportResultsOutcome outcome;
    if (!saveResultChanges(st, key, {draft->second.at(id)}, false, outcome)) {
        if (isCurrentResultReport(window, st, key)) regularBeginResultEdit(st, findRow(id));
        return;
    }
    if (outcome.status != Status::saved) {
        const wchar_t* message = L"验单已不可用，本次输入仍保留。";
        if (outcome.status == Status::read_only)
            message = L"验单已审核或发送，本次输入仍保留。";
        if (outcome.status == Status::conflict)
            message = L"数据库中的项目结果已变化，本次输入仍保留。可按 F2 处理冲突。";
        MessageBoxW(owner, message, L"保存检验结果", MB_ICONWARNING);
        if (isCurrentResultReport(window, st, key)) regularBeginResultEdit(st, findRow(id));
        return;
    }

    // A confirmation dialog can dispatch pending query completions. Look up the
    // saved draft again and only refresh the report currently on screen.
    draft = st->resultDrafts.find(key);
    if (draft != st->resultDrafts.end()) {
        draft->second.erase(id);
        if (draft->second.empty()) st->resultDrafts.erase(draft);
    }
    if (!isCurrentResultReport(window, st, key)) return;
    std::vector<search::ResultRow> rows;
    std::string error;
    resetComparison(st);
    if (!search::load_result_rows(key.first, key.second, rows, error,
                                  search::ResultDisplayPositions::regular_report)) {
        st->resultCache.current = regular_comparison::LoadPhase::Failed;
        MessageBoxW(owner, search::utf8_to_wide(error).c_str(), L"项目已保存，刷新失败", MB_ICONWARNING);
        return;
    }
    st->resultRows = std::move(rows);
    presentResultRows(st);
    loadComparison(st);
    showResultSaveNotice(owner, outcome);
    if (!isCurrentResultReport(window, st, key)) return;
    const int next = nextId.empty() ? static_cast<int>(st->resultRows.size()) : findRow(nextId);
    if (next < static_cast<int>(st->resultRows.size())) {
        regularBeginResultEdit(st, next);
    } else {
        const int saved = findRow(id);
        if (saved < static_cast<int>(st->resultRows.size())) {
            ListView_SetItemState(st->resultList, saved, LVIS_SELECTED | LVIS_FOCUSED,
                                  LVIS_SELECTED | LVIS_FOCUSED);
            ListView_EnsureVisible(st->resultList, saved, FALSE);
        }
    }
}

bool applyQuickMachineSlot(RegularReportState* st, int slot, bool showMissingMessage) {
    if (!st || slot < 0 || slot >= REGULAR_QUICK_MACHINE_COUNT) return false;
    const std::wstring name = search::load_module_str(
        L"RegularReport", regularQuickMachineNameKey(slot), L"");
    const std::wstring code = search::load_module_str(
        L"RegularReport", regularQuickMachineCodeKey(slot), L"");
    const std::wstring room = search::load_module_str(
        L"RegularReport", regularQuickMachineRoomKey(slot), L"");
    if (search::trim(search::wide_to_utf8(code)).empty()) {
        if (showMissingMessage)
            MessageBoxW(reportOwner(st), L"请先在系统设置中配置该快捷检验仪器。", L"常规报告", MB_ICONINFORMATION);
        return false;
    }
    const std::string nextCode = search::wide_to_utf8(code);
    const std::string nextRoom = search::wide_to_utf8(room);
    const bool sameMachine = search::trim(st->selectedMachineCode) == search::trim(nextCode) &&
                             search::trim(st->selectedRoomCode) == search::trim(nextRoom);
    SetWindowTextW(st->machineEdit, name.empty() ? code.c_str() : name.c_str());
    st->selectedMachineCode = nextCode;
    st->selectedRoomCode = nextRoom;
    regularUpdateQuickMachineButtonLabels(st);
    runReportQuery(st, sameMachine && hasSelectedReportRow(st));
    return true;
}

void regularApplyQuickMachine(RegularReportState* st, int slot) {
    applyQuickMachineSlot(st, slot, true);
}

void regularOpenReportTarget(RegularReportState* st, const RegularReportOpenTarget& target) {
    if (!st) return;
    const std::string machCode = search::trim(target.mach_code);
    const std::string repNo = search::trim(target.rep_no);
    if (machCode.empty() || repNo.empty()) {
        MessageBoxW(reportOwner(st),
                    L"目标报告缺少检验仪器或报告号，无法跳转到常规报告。",
                    L"常规报告", MB_ICONWARNING);
        return;
    }

    SYSTEMTIME date{};
    const std::string dateText = search::trim(target.inspect_date);
    if (!regularParseDateTimeText(dateText, date)) {
        MessageBoxW(reportOwner(st),
                    L"目标报告缺少有效检验日期，无法跳转到常规报告。",
                    L"常规报告", MB_ICONWARNING);
        return;
    }

    st->selectedMachineCode = machCode;
    st->selectedRoomCode = search::trim(target.room_code);
    st->pendingOpenReport = true;
    st->pendingOpenRepNo = repNo;
    st->pendingOpenOperNo = search::trim(target.oper_no);
    st->highlightItemCodes = target.highlight_item_codes;
    st->highlightReportRepNo = repNo;

    const std::wstring machineText = search::utf8_to_wide(
        search::trim(target.mach_name).empty() ? machCode : search::trim(target.mach_name));
    SetWindowTextW(st->machineEdit, machineText.c_str());
    regularUpdateQuickMachineButtonLabels(st);

    st->suppressInspectDateQuery = true;
    DateTime_SetSystemtime(st->inspectDatePicker, GDT_VALID, &date);
    st->suppressInspectDateQuery = false;
    runReportQuery(st, false);
}

void regularShowReportContextMenu(RegularReportState* st, const NMITEMACTIVATE* item) {
    if (!st || !st->reportList || !item || item->iItem < 0 ||
        item->iItem >= static_cast<int>(st->reportRows.size())) return;

    const auto& report = st->reportRows[static_cast<size_t>(item->iItem)];
    const std::string rep_no = search::trim(report.rep_no);
    const std::string connection = st->reportConnectionString;
    // The popup runs a nested message loop. Keep the clicked report across refreshes.
    const auto historyReport = report;
    const auto canQueryHistory = [&] {
        return !connection.empty() && !st->reportQueryLoading &&
               can_query_lis_history(historyReport);
    };
    const auto cancel_state = search::trim(report.conf);
    const bool can_cancel_audit = !rep_no.empty() && !connection.empty() &&
        (cancel_state == "T" || cancel_state == "S");
    const std::wstring cancel_label = can_cancel_audit
        ? L"验单号 " + search::utf8_to_wide(rep_no) + L"    样本号 " + search::utf8_to_wide(report.oper_no) +
          (cancel_state == "S" ? L"    已发送" : L"    已审核未发送")
        : std::wstring{};
    const HWND window = st->hwnd;
    const auto session = app::window_task_detail::sessionGeneration();
    ListView_SetItemState(st->reportList, item->iItem,
                          LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    st->contextReportIndex = item->iItem;
    POINT pt = item->ptAction;
    ClientToScreen(st->reportList, &pt);
    if (pt.x == 0 && pt.y == 0) GetCursorPos(&pt);

    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    const bool printing = st->barcodePrintTask.active();
    AppendMenuW(menu, printing ? (MF_STRING | MF_GRAYED) : MF_STRING,
                REGULAR_IDM_REPORT_PRINT_BARCODE, L"打印条码");
    AppendMenuW(menu,
                (printing || regularCheckedReportIndexes(st).empty())
                    ? (MF_STRING | MF_GRAYED) : MF_STRING,
                REGULAR_IDM_REPORT_PRINT_CHECKED_BARCODES, L"打印勾选条码");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    const UINT inspection_item = (rep_no.empty() || connection.empty())
        ? (MF_STRING | MF_GRAYED) : MF_STRING;
    AppendMenuW(menu, inspection_item, REGULAR_IDM_REPORT_MARK_INSPECTION, L"标记为复查");
    AppendMenuW(menu, inspection_item, REGULAR_IDM_REPORT_CLEAR_INSPECTION, L"取消复查标记");
    AppendMenuW(menu, can_cancel_audit ? MF_STRING : (MF_STRING | MF_GRAYED),
                REGULAR_IDM_REPORT_CANCEL_AUDIT, L"取消审核");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, REGULAR_IDM_REPORT_TREND, L"趋势图");
    AppendMenuW(menu, canQueryHistory() ? MF_STRING : (MF_STRING | MF_GRAYED),
                REGULAR_IDM_REPORT_ID_HISTORY, L"按身份证查询");
    const auto command = TrackPopupMenu(menu,
        TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON | TPM_RETURNCMD,
        pt.x, pt.y, 0, reportOwner(st), nullptr);
    DestroyMenu(menu);
    if (!command || GetPropW(window, REGULAR_REPORT_PROP_STATE) != st) return;
    if (command != REGULAR_IDM_REPORT_MARK_INSPECTION && command != REGULAR_IDM_REPORT_CLEAR_INSPECTION &&
        command != REGULAR_IDM_REPORT_CANCEL_AUDIT && command != REGULAR_IDM_REPORT_ID_HISTORY) {
        SendMessageW(window, WM_COMMAND, command, 0);
        return;
    }
    if (app::window_task_detail::sessionSuspended() ||
        session != app::window_task_detail::sessionGeneration() ||
        connection != st->reportConnectionString) return;
    if (command == REGULAR_IDM_REPORT_ID_HISTORY) {
        if (canQueryHistory()) show_regular_lis_history(window, st->ctx, connection, historyReport);
        return;
    }
    if (command == REGULAR_IDM_REPORT_CANCEL_AUDIT) {
        if (can_cancel_audit) regularCancelAudit(st, connection, rep_no, cancel_state, cancel_label);
        return;
    }

    const bool need_inspect = command == REGULAR_IDM_REPORT_MARK_INSPECTION;
    const wchar_t* title = need_inspect ? L"标记为复查" : L"取消复查标记";
    bool changed = false;
    std::string error;
    if (!search::set_report_need_inspect(connection, rep_no, need_inspect, changed, error)) {
        LOG_WARN("regular_report inspection flag update failed: " + error);
        MessageBoxW(reportOwner(st), L"更新复查标记失败，请刷新验单后重试。", title, MB_ICONWARNING);
        return;
    }
    if (changed) {
        const int row = findReportIndexByRepNo(st, rep_no);
        if (row >= 0) {
            st->reportRows[static_cast<size_t>(row)].need_inspect = need_inspect;
            ListView_RedrawItems(st->reportList, row, row);
        }
    }
    runReportQuery(st, true);
    const wchar_t* message = changed ? L"操作成功。" : (need_inspect
        ? L"当前验单已标记为复查，或验单已不可用。"
        : L"当前验单无需取消复查标记，或验单已不可用。");
    MessageBoxW(reportOwner(st), message, title, MB_ICONINFORMATION);
}

std::vector<int> regularCheckedReportIndexes(const RegularReportState* st) {
    std::vector<int> indexes;
    if (!st || !st->reportList) return indexes;
    const int count = ListView_GetItemCount(st->reportList);
    for (int i = 0; i < count && i < static_cast<int>(st->reportRows.size()); ++i) {
        if (ListView_GetCheckState(st->reportList, i)) indexes.push_back(i);
    }
    return indexes;
}

void regularClearReportChecks(RegularReportState* st) {
    if (!st || !st->reportList) return;
    const int count = ListView_GetItemCount(st->reportList);
    for (int i = 0; i < count; ++i) ListView_SetCheckState(st->reportList, i, FALSE);
}

std::wstring regularPrintBarcodeForContext(RegularReportState* st) {
    if (st && st->barcodePrintTask.active())
        return L"已有批量条码正在提交到打印队列。";
    const search::ReportRow* row = contextReportRow(st);
    if (!row) return L"请先右键选择一条报告记录。";

    const auto payload = barcodePayloadForReport(
        *row, search::trim(row->group_name), st->selectedMachineCode);
    const std::wstring details = search::barcode_label_details(payload);

    if (!search::barcode_label_printing_available()) {
        std::wstring msg = L"打印条码功能不可用：构建时未找到 LabelPrint 项目。\n\n";
        msg += details;
        return msg;
    }
    try {
        const std::wstring printerName = search::configured_barcode_printer_name();
        search::print_barcode_label(payload, printerName);
        std::wstring msg = L"打印条码已发送。\n打印机：";
        msg += printerName + L"\n\n" + details;
        return msg;
    } catch (const std::exception& ex) {
        std::wstring msg = L"打印条码失败：";
        msg += search::utf8_to_wide(ex.what());
        msg += L"\n打印机：" + search::configured_barcode_printer_name();
        msg += L"\n请在系统设置页重新选择条码打印机。\n\n" + details;
        return msg;
    }
}

namespace {

struct BarcodeBatchResult {
    int sent = 0;
    int total = 0;
    std::string failed_sample;
    std::string error;
};

void setBarcodePrintControlsEnabled(RegularReportState* st, bool enabled) {
    if (!st || !st->bottomPanel) return;
    EnableWindow(GetDlgItem(st->bottomPanel, REGULAR_IDC_BOTTOM_PRINT_BARCODE), enabled);
    EnableWindow(GetDlgItem(st->bottomPanel, REGULAR_IDC_BOTTOM_BATCH_PRINT_BARCODE), enabled);
}

std::wstring startBarcodeBatch(RegularReportState* st,
                               std::vector<search::BarcodeLabelPayload> payloads) {
    if (!st || payloads.empty()) return L"没有可打印的条码记录。";
    if (st->barcodePrintTask.active()) return L"已有批量条码正在提交到打印队列。";
    if (!search::barcode_label_printing_available())
        return L"打印条码功能不可用：构建时未找到 LabelPrint 项目。";

    const std::wstring printer = search::configured_barcode_printer_name();
    const HWND hwnd = st->hwnd;
    setBarcodePrintControlsEnabled(st, false);
    const bool started = st->barcodePrintTask.start<BarcodeBatchResult>(
        [payloads = std::move(payloads), printer](app::WindowTaskContext task) {
            BarcodeBatchResult result;
            result.total = static_cast<int>(payloads.size());
            for (const auto& payload : payloads) {
                if (task.cancelled()) break;
                try {
                    search::print_barcode_label(payload, printer);
                    ++result.sent;
                } catch (const std::exception& ex) {
                    result.failed_sample = payload.sample_no;
                    result.error = ex.what();
                    break;
                }
            }
            return result;
        },
        [hwnd, printer](std::optional<BarcodeBatchResult> result,
                        std::exception_ptr error) {
            auto* state = reinterpret_cast<RegularReportState*>(
                GetPropW(hwnd, REGULAR_REPORT_PROP_STATE));
            if (!state) return;
            setBarcodePrintControlsEnabled(state, true);
            if (error || !result) {
                MessageBoxW(reportOwner(state), L"批量条码打印任务异常终止。", L"常规报告",
                            MB_ICONERROR);
                return;
            }
            std::wstring message = L"已提交到打印队列：" +
                                   std::to_wstring(result->sent) + L" / " +
                                   std::to_wstring(result->total) +
                                   L"\n打印机：" + printer;
            if (!result->error.empty()) {
                message += L"\n\n停止于样本号：" +
                           search::utf8_to_wide(result->failed_sample);
                message += L"\n失败原因：" + search::utf8_to_wide(result->error);
                message += L"\n未尝试：" +
                           std::to_wstring(result->total - result->sent - 1);
                message += L"\n已入队的条码不会自动重试。";
            }
            MessageBoxW(reportOwner(state), message.c_str(), L"常规报告",
                        result->error.empty() ? MB_ICONINFORMATION : MB_ICONWARNING);
        });
    if (!started) {
        setBarcodePrintControlsEnabled(st, true);
        return L"无法启动批量条码打印任务。";
    }
    return L"";
}

}  // namespace

std::wstring regularPrintCheckedBarcodes(RegularReportState* st) {
    const std::vector<int> indexes = regularCheckedReportIndexes(st);
    if (indexes.empty()) return L"请先勾选需要打印条码的报告记录。";
    if (indexes.size() > 50) {
        const std::wstring warning = L"即将向打印队列提交 " +
            std::to_wstring(indexes.size()) +
            L" 张勾选条码。\n\n提交后无法在本页面撤销，确定继续吗？";
        if (MessageBoxW(reportOwner(st), warning.c_str(), L"确认大批量打印",
                        MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES)
            return L"";
    }
    std::vector<search::BarcodeLabelPayload> payloads;
    payloads.reserve(indexes.size());
    for (int idx : indexes) {
        const auto& report = st->reportRows[static_cast<std::size_t>(idx)];
        if (!regular_machine::is_blood_manual_report(report, st->selectedMachineCode) &&
            search::trim(report.txm_no).empty()) {
            return L"勾选记录中存在条码号为空的报告，请取消勾选后重试。\n样本号：" +
                   search::utf8_to_wide(report.oper_no);
        }
        payloads.push_back(barcodePayloadForReport(
            report, search::trim(report.group_name), st->selectedMachineCode));
    }
    std::wstring error = startBarcodeBatch(st, std::move(payloads));
    if (error.empty()) regularClearReportChecks(st);
    return error;
}

namespace {

constexpr const wchar_t* BATCH_BARCODE_DIALOG_CLASS = L"RegularReportBatchBarcodeDialog";
constexpr int IDC_BATCH_RANGE_START = 5460;
constexpr int IDC_BATCH_RANGE_END = 5461;
constexpr int IDC_BATCH_LIST = 5463;
constexpr int IDC_BATCH_SELECT_ALL = 5464;
constexpr int IDC_BATCH_CLEAR = 5465;

struct BatchBarcodeDialogState {
    HFONT font = nullptr;
    std::string machine_code;
    std::vector<search::ReportRow> rows;
    regular_barcode::RangeSelection selection;
    std::vector<search::BarcodeLabelPayload> payloads;
    std::wstring context_text;
    std::wstring printer_text;
    std::wstring initial_sample;
    std::string preview_first;
    std::string preview_last;
    HWND context_label = nullptr;
    HWND printer_label = nullptr;
    HWND start_label = nullptr;
    HWND start = nullptr;
    HWND end_label = nullptr;
    HWND end = nullptr;
    HWND list = nullptr;
    HWND summary = nullptr;
    HWND select_all = nullptr;
    HWND clear = nullptr;
    HWND print = nullptr;
    HWND cancel = nullptr;
    bool syncing = false;
    bool input_ready = false;
    bool accepted = false;
    bool done = false;
};

int batchCheckedCount(const BatchBarcodeDialogState* state) {
    if (!state || !state->list) return 0;
    int count = 0;
    for (int row = 0; row < ListView_GetItemCount(state->list); ++row)
        if (ListView_GetCheckState(state->list, row)) ++count;
    return count;
}

void updateBatchSummary(BatchBarcodeDialogState* state) {
    if (!state) return;
    const int selected = batchCheckedCount(state);
    std::wstring text = L"范围内 " + std::to_wstring(state->selection.candidates.size()) +
                        L" 条，已选 " + std::to_wstring(selected) +
                        L" 条，不可打印 " +
                        std::to_wstring(state->selection.invalid_count) +
                        L" 条，疑似重复 " +
                        std::to_wstring(state->selection.duplicate_count) + L" 条。";
    SetWindowTextW(state->summary, text.c_str());
    SetWindowTextW(state->print,
                   (L"打印 " + std::to_wstring(selected) + L" 张").c_str());
    EnableWindow(state->print, selected > 0);
}

void populateBatchPreview(BatchBarcodeDialogState* state) {
    if (!state) return;
    state->preview_first = search::trim(
        search::wide_to_utf8(regularWindowText(state->start)));
    state->preview_last = search::trim(
        search::wide_to_utf8(regularWindowText(state->end)));
    state->selection = regular_barcode::select_range(
        state->rows, state->preview_first, state->preview_last,
        !regular_machine::is_blood_manual(state->machine_code));
    state->syncing = true;
    ListView_DeleteAllItems(state->list);
    if (!state->selection.error.empty()) {
        const wchar_t* message = state->preview_first.empty() || state->preview_last.empty()
            ? L"请输入起始和结束样本号。"
            : L"起始样本号不能大于结束样本号。";
        SetWindowTextW(state->summary, message);
        SetWindowTextW(state->print, L"打印 0 张");
        EnableWindow(state->print, FALSE);
        state->syncing = false;
        return;
    }

    for (std::size_t i = 0; i < state->selection.candidates.size(); ++i) {
        const auto& candidate = state->selection.candidates[i];
        const auto& report = state->rows[candidate.source_index];
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = static_cast<int>(i);
        const std::wstring sample = search::utf8_to_wide(report.oper_no);
        item.pszText = const_cast<wchar_t*>(sample.c_str());
        ListView_InsertItem(state->list, &item);
        setCell(state->list, static_cast<int>(i), 1, report.name);
        setCell(state->list, static_cast<int>(i), 2, report.txm_no);
        setCell(state->list, static_cast<int>(i), 3, report.group_name);
        const wchar_t* status = !candidate.printable
            ? L"不可打印：条码号为空"
            : candidate.duplicate ? L"疑似重复（默认不选）" : L"可打印";
        setCell(state->list, static_cast<int>(i), 4, status);
        ListView_SetCheckState(state->list, static_cast<int>(i),
                               candidate.default_selected ? TRUE : FALSE);
    }
    state->syncing = false;
    updateBatchSummary(state);
}

void setBatchChecks(BatchBarcodeDialogState* state, bool checked) {
    if (!state) return;
    state->syncing = true;
    for (int row = 0; row < static_cast<int>(state->selection.candidates.size()); ++row) {
        const bool allowed = state->selection.candidates[static_cast<std::size_t>(row)].printable;
        ListView_SetCheckState(state->list, row, checked && allowed ? TRUE : FALSE);
    }
    state->syncing = false;
    updateBatchSummary(state);
}

void layoutBatchBarcodeDialog(HWND hwnd, BatchBarcodeDialogState* state) {
    if (!hwnd || !state) return;
    RECT client{};
    GetClientRect(hwnd, &client);
    const int clientW = client.right - client.left;
    const int clientH = client.bottom - client.top;
    const int pad = S(hwnd, 18);
    const int gap = S(hwnd, 10);
    const int textH = S(hwnd, 24);
    const int editH = S(hwnd, 28);
    const int buttonH = S(hwnd, 30);
    const int contentW = std::max(0, clientW - pad * 2);

    int y = S(hwnd, 10);
    MoveWindow(state->context_label, pad, y, contentW, textH, TRUE);
    y += textH + S(hwnd, 2);
    MoveWindow(state->printer_label, pad, y, contentW, textH, TRUE);
    y += textH + gap;

    const int inputGap = S(hwnd, 20);
    const int inputGroupW = std::max(0, (contentW - inputGap) / 2);
    const int labelW = std::min(S(hwnd, 96), inputGroupW);
    MoveWindow(state->start_label, pad, y, labelW, editH, TRUE);
    MoveWindow(state->start, pad + labelW, y,
               std::max(0, inputGroupW - labelW), editH, TRUE);
    const int secondX = pad + inputGroupW + inputGap;
    MoveWindow(state->end_label, secondX, y, labelW, editH, TRUE);
    MoveWindow(state->end, secondX + labelW, y,
               std::max(0, inputGroupW - labelW), editH, TRUE);

    const int buttonY = std::max(y + editH + gap,
                                 clientH - pad - buttonH);
    const int selectW = S(hwnd, 108);
    const int clearW = S(hwnd, 94);
    const int printW = S(hwnd, 106);
    const int cancelW = S(hwnd, 88);
    MoveWindow(state->select_all, pad, buttonY, selectW, buttonH, TRUE);
    MoveWindow(state->clear, pad + selectW + S(hwnd, 8), buttonY,
               clearW, buttonH, TRUE);
    MoveWindow(state->cancel, clientW - pad - cancelW, buttonY,
               cancelW, buttonH, TRUE);
    MoveWindow(state->print, clientW - pad - cancelW - S(hwnd, 8) - printW,
               buttonY, printW, buttonH, TRUE);

    const int summaryH = textH;
    const int summaryY = buttonY - gap - summaryH;
    MoveWindow(state->summary, pad, summaryY, contentW, summaryH, TRUE);
    const int listY = y + editH + S(hwnd, 12);
    const int listH = std::max(0, summaryY - gap - listY);
    MoveWindow(state->list, pad, listY, contentW, listH, TRUE);

    RECT listClient{};
    GetClientRect(state->list, &listClient);
    const int listW = std::max(
        0, static_cast<int>(listClient.right - listClient.left));
    const int sampleW = listW * 15 / 100;
    const int nameW = listW * 15 / 100;
    const int barcodeW = listW * 22 / 100;
    const int groupW = listW * 22 / 100;
    ListView_SetColumnWidth(state->list, 0, sampleW);
    ListView_SetColumnWidth(state->list, 1, nameW);
    ListView_SetColumnWidth(state->list, 2, barcodeW);
    ListView_SetColumnWidth(state->list, 3, groupW);
    ListView_SetColumnWidth(state->list, 4,
                            std::max(0, listW - sampleW - nameW - barcodeW - groupW));
}

LRESULT CALLBACK batchBarcodeDialogProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* state = reinterpret_cast<BatchBarcodeDialogState*>(
        GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            state = reinterpret_cast<BatchBarcodeDialogState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
            auto label = [hwnd](const wchar_t* text) {
                return CreateWindowExW(0, L"STATIC", text,
                    WS_CHILD | WS_VISIBLE | SS_LEFT | SS_CENTERIMAGE,
                    0, 0, 0, 0, hwnd, nullptr,
                    GetModuleHandleW(nullptr), nullptr);
            };
            auto edit = [hwnd](int id) {
                return CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                    0, 0, 0, 0, hwnd,
                    win32_control_id(id), GetModuleHandleW(nullptr), nullptr);
            };
            state->context_label = label(state->context_text.c_str());
            state->printer_label = label(state->printer_text.c_str());
            state->start_label = label(L"起始样本号：");
            state->start = edit(IDC_BATCH_RANGE_START);
            state->end_label = label(L"结束样本号：");
            state->end = edit(IDC_BATCH_RANGE_END);
            SendMessageW(state->start, EM_SETLIMITTEXT, 64, 0);
            SendMessageW(state->end, EM_SETLIMITTEXT, 64, 0);

            state->list = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SHOWSELALWAYS,
                0, 0, 0, 0, hwnd,
                win32_control_id(IDC_BATCH_LIST), GetModuleHandleW(nullptr), nullptr);
            ListView_SetExtendedListViewStyle(state->list,
                LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER |
                LVS_EX_CHECKBOXES);
            const wchar_t* columns[] = {L"样本号", L"姓名", L"条码号", L"组合项目", L"状态"};
            for (int i = 0; i < 5; ++i)
                search::add_list_column(state->list, i, columns[i], 0);

            state->summary = label(L"");
            state->select_all = search::create_button(
                hwnd, IDC_BATCH_SELECT_ALL, L"全选可打印", 0, 0, 0, 0);
            state->clear = search::create_button(
                hwnd, IDC_BATCH_CLEAR, L"全部取消", 0, 0, 0, 0);
            state->print = search::create_button(
                hwnd, IDOK, L"打印 0 张", 0, 0, 0, 0);
            state->cancel = search::create_button(
                hwnd, IDCANCEL, L"取消", 0, 0, 0, 0);
            search::apply_font_to_children(hwnd, state->font ? state->font :
                static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT)));
            layoutBatchBarcodeDialog(hwnd, state);
            state->syncing = true;
            SetWindowTextW(state->start, state->initial_sample.c_str());
            SetWindowTextW(state->end, state->initial_sample.c_str());
            state->syncing = false;
            state->input_ready = true;
            populateBatchPreview(state);
            SetFocus(state->start);
            SendMessageW(state->start, EM_SETSEL, 0, -1);
            return 0;
        }
        case WM_SIZE:
            if (state) layoutBatchBarcodeDialog(hwnd, state);
            return 0;
        case WM_COMMAND:
            if (!state) break;
            if ((LOWORD(wp) == IDC_BATCH_RANGE_START ||
                 LOWORD(wp) == IDC_BATCH_RANGE_END) &&
                HIWORD(wp) == EN_CHANGE && state->input_ready && !state->syncing) {
                populateBatchPreview(state);
                return 0;
            }
            if (LOWORD(wp) == IDC_BATCH_SELECT_ALL) {
                setBatchChecks(state, true);
                return 0;
            }
            if (LOWORD(wp) == IDC_BATCH_CLEAR) {
                setBatchChecks(state, false);
                return 0;
            }
            if (LOWORD(wp) == IDOK) {
                const std::string first = search::trim(
                    search::wide_to_utf8(regularWindowText(state->start)));
                const std::string last = search::trim(
                    search::wide_to_utf8(regularWindowText(state->end)));
                if (first != state->preview_first || last != state->preview_last) {
                    populateBatchPreview(state);
                }
                if (!state->selection.error.empty()) return 0;
                state->payloads.clear();
                for (int row = 0; row < ListView_GetItemCount(state->list); ++row) {
                    if (!ListView_GetCheckState(state->list, row)) continue;
                    const auto& candidate = state->selection.candidates[static_cast<std::size_t>(row)];
                    if (!candidate.printable) continue;
                    const auto& report = state->rows[candidate.source_index];
                    state->payloads.push_back(
                        barcodePayloadForReport(report, search::trim(report.group_name),
                                                state->machine_code));
                }
                if (state->payloads.empty()) {
                    MessageBoxW(hwnd, L"请至少选择一条可打印记录。",
                                L"批量打印条码", MB_ICONINFORMATION);
                    return 0;
                }
                if (state->payloads.size() > 50) {
                    const std::wstring warning = L"即将向打印队列提交 " +
                        std::to_wstring(state->payloads.size()) +
                        L" 张条码。\n\n提交后无法在本页面撤销，确定继续吗？";
                    if (MessageBoxW(hwnd, warning.c_str(), L"确认大批量打印",
                                    MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES)
                        return 0;
                }
                state->accepted = true;
                state->done = true;
                DestroyWindow(hwnd);
                return 0;
            }
            if (LOWORD(wp) == IDCANCEL) {
                state->done = true;
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        case WM_NOTIFY:
            if (state) {
                auto* header = reinterpret_cast<NMHDR*>(lp);
                if (header && header->idFrom == IDC_BATCH_LIST &&
                    header->code == LVN_ITEMCHANGED && !state->syncing) {
                    auto* changed = reinterpret_cast<NMLISTVIEW*>(lp);
                    if ((changed->uChanged & LVIF_STATE) &&
                        ((changed->uOldState ^ changed->uNewState) & LVIS_STATEIMAGEMASK)) {
                        const int row = changed->iItem;
                        if (row >= 0 && row < static_cast<int>(state->selection.candidates.size()) &&
                            !state->selection.candidates[static_cast<std::size_t>(row)].printable &&
                            ListView_GetCheckState(state->list, row)) {
                            state->syncing = true;
                            ListView_SetCheckState(state->list, row, FALSE);
                            state->syncing = false;
                        }
                        updateBatchSummary(state);
                    }
                }
            }
            break;
        case WM_CLOSE:
            if (state) state->done = true;
            DestroyWindow(hwnd);
            return 0;
        case WM_NCDESTROY:
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void ensureBatchBarcodeDialogClass() {
    static bool registered = false;
    if (registered) return;
    WNDCLASSW wc{};
    wc.lpfnWndProc = batchBarcodeDialogProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = BATCH_BARCODE_DIALOG_CLASS;
    RegisterClassW(&wc);
    registered = true;
}

bool showBatchBarcodeDialog(RegularReportState* st,
                            std::vector<search::BarcodeLabelPayload>& payloads) {
    ensureBatchBarcodeDialogClass();
    const HWND ownerHwnd = reportOwner(st);
    BatchBarcodeDialogState state;
    state.font = st->ctx.uiFont;
    state.machine_code = st->selectedMachineCode;
    state.rows = st->reportRows;
    const int current = currentReportIndex(st);
    if (current >= 0 && current < static_cast<int>(state.rows.size()))
        state.initial_sample = search::utf8_to_wide(
            state.rows[static_cast<std::size_t>(current)].oper_no);
    const std::wstring date = search::utf8_to_wide(st->reportQueryDate);
    const std::wstring machine = regularWindowText(st->machineEdit);
    state.context_text = L"当前范围：检验日期 " +
                         (date.empty() ? L"-" : date) + L"    检验仪器 " +
                         (machine.empty() ? L"-" : machine);
    state.printer_text = L"打印机：" + search::configured_barcode_printer_name();

    RECT owner{};
    GetWindowRect(ownerHwnd, &owner);
    const DWORD dialogStyle = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    const DWORD dialogExStyle = WS_EX_DLGMODALFRAME;
    RECT dialogRect{0, 0, S(ownerHwnd, 740), S(ownerHwnd, 540)};
    AdjustWindowRectEx(&dialogRect, dialogStyle, FALSE, dialogExStyle);
    const int width = dialogRect.right - dialogRect.left;
    const int height = dialogRect.bottom - dialogRect.top;
    int x = owner.left + ((owner.right - owner.left) - width) / 2;
    int y = owner.top + ((owner.bottom - owner.top) - height) / 2;
    RECT work{};
    MONITORINFO monitorInfo{};
    monitorInfo.cbSize = sizeof(monitorInfo);
    const HMONITOR monitor = MonitorFromRect(&owner, MONITOR_DEFAULTTONEAREST);
    if (monitor && GetMonitorInfoW(monitor, &monitorInfo)) {
        work = monitorInfo.rcWork;
        x = std::max(static_cast<int>(work.left),
                     std::min(x, static_cast<int>(work.right) - width));
        y = std::max(static_cast<int>(work.top),
                     std::min(y, static_cast<int>(work.bottom) - height));
    }
    HWND dialog = CreateWindowExW(dialogExStyle, BATCH_BARCODE_DIALOG_CLASS,
        L"批量打印条码", dialogStyle,
        x, y, width, height, ownerHwnd, nullptr, GetModuleHandleW(nullptr), &state);
    if (!dialog) return false;
    EnableWindow(ownerHwnd, FALSE);
    ShowWindow(dialog, SW_SHOW);
    UpdateWindow(dialog);
    MSG message{};
    bool quit = false;
    while (!state.done) {
        const BOOL received = GetMessageW(&message, nullptr, 0, 0);
        if (received <= 0) {
            quit = received == 0;
            break;
        }
        if (!IsDialogMessageW(dialog, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    if (IsWindow(ownerHwnd)) {
        EnableWindow(ownerHwnd, TRUE);
        SetForegroundWindow(ownerHwnd);
    }
    if (quit) PostQuitMessage(static_cast<int>(message.wParam));
    if (quit || !state.accepted || !IsWindow(ownerHwnd)) return false;
    payloads = std::move(state.payloads);
    return true;
}

}  // namespace

void regularShowBatchBarcodeDialog(RegularReportState* st) {
    if (!st) return;
    if (st->barcodePrintTask.active()) {
        MessageBoxW(reportOwner(st), L"已有批量条码正在提交到打印队列。",
                    L"常规报告", MB_ICONINFORMATION);
        return;
    }
    if (st->reportQueryLoading) {
        MessageBoxW(reportOwner(st), L"报告列表正在刷新，请等待查询完成后再批量打印。",
                    L"常规报告", MB_ICONINFORMATION);
        return;
    }
    if (st->reportRows.empty()) {
        MessageBoxW(reportOwner(st), L"当前页面没有可用的报告记录。", L"常规报告",
                    MB_ICONINFORMATION);
        return;
    }
    if (!search::barcode_label_printing_available()) {
        MessageBoxW(reportOwner(st), L"打印条码功能不可用：构建时未找到 LabelPrint 项目。",
                    L"常规报告", MB_ICONWARNING);
        return;
    }
    std::vector<search::BarcodeLabelPayload> payloads;
    if (!showBatchBarcodeDialog(st, payloads)) return;
    const std::wstring error = startBarcodeBatch(st, std::move(payloads));
    if (!error.empty())
        MessageBoxW(reportOwner(st), error.c_str(), L"常规报告", MB_ICONWARNING);
}

void regularShowTrendForContext(RegularReportState* st) {
    const search::ReportRow* row = contextReportRow(st);
    if (!st || !row) {
        MessageBoxW(reportOwner(st), L"请先右键选择一条报告记录。",
                    L"趋势图提示", MB_ICONINFORMATION);
        return;
    }
    if (search::build_connection_string_w(st->ctx.dbSettings).empty()) {
        MessageBoxW(reportOwner(st), L"请先在“设置”中填写数据库连接信息。",
                    L"缺少数据库设置", MB_ICONWARNING);
        return;
    }
    const std::string patientId = search::trim(row->reg_no);
    const std::string patientName = search::trim(row->name);
    if (patientId.empty() && patientName.empty()) {
        MessageBoxW(reportOwner(st), L"当前报告缺少病人号和姓名，无法打开趋势图。",
                    L"趋势图提示", MB_ICONWARNING);
        return;
    }

    SYSTEMTIME endDate = regularReportTrendEndDate(*row);
    SYSTEMTIME startDate = regularAddDays(endDate, -REGULAR_TREND_DEFAULT_DAYS + 1);

    search::QueryInput input;
    input.patient_id = patientId;
    input.patient_name = patientName;
    input.room_code = st->selectedRoomCode;
    input.mach_code = regular_machine::query_code(st->selectedMachineCode);
    input.start_date = regularDateText(startDate);
    input.end_date = regularDateText(endDate);
    input.limit = 0;

    if (patientId.empty()) {
        MessageBoxW(reportOwner(st),
                    L"当前报告缺少病人号，将按姓名查询趋势，可能包含同名病人结果。",
                    L"趋势图提示", MB_ICONINFORMATION);
    }
    search::show_trend_window(reportOwner(st),
                              st->ctx.uiFont ? st->ctx.uiFont :
                                  static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT)),
                              st->ctx.dbSettings, input);
}

void regularSelectReportRowBySampleInput(RegularReportState* st) {
    if (!st || !st->operNoEdit) return;
    const std::string input = search::wide_to_utf8(regularWindowText(st->operNoEdit));
    const int index = findReportIndexBySampleNo(st, input);
    if (index < 0) {
        MessageBoxW(reportOwner(st), L"当前右侧列表中未找到该样本号。", L"常规报告", MB_ICONINFORMATION);
        return;
    }
    const int current = st->reportList ?
        ListView_GetNextItem(st->reportList, -1, LVNI_SELECTED) : -1;
    selectReportRow(st, index);
    if (current == index) querySelectedResults(st, index);
}

namespace {

// ============================================================================
// wndProc
// ============================================================================

LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<RegularReportState*>(
        GetPropW(hwnd, REGULAR_REPORT_PROP_STATE));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            auto* mcs = reinterpret_cast<MDICREATESTRUCTW*>(cs->lpCreateParams);
            st = reinterpret_cast<RegularReportState*>(mcs->lParam);
            if (!st) {
                LOG_ERROR("WM_CREATE: lpCreateParams is null (RegularReportState)");
                return -1;
            }
            SetPropW(hwnd, REGULAR_REPORT_PROP_STATE, reinterpret_cast<HANDLE>(st));
            st->hwnd = hwnd;
            st->bgBrush = CreateSolidBrush(RGB(0xB8, 0xB8, 0xB8));
            st->panelBrush = CreateSolidBrush(RGB(0xEF, 0xEF, 0xEF));
            st->blackBrush = CreateSolidBrush(RGB(0, 0, 0));
            st->pendingSplitterX = search::load_module_int(L"RegularReport", L"SplitterX", 0);
            createControls(hwnd, st);
            layout(hwnd, st);
            st->initialQuickMachineTimerActive =
                SetTimer(hwnd, IDT_REPORT_INITIAL_QUICK_MACHINE, 1, nullptr) != 0;
            return 0;
        }

        case WM_REGULAR_OPEN_REPORT: {
            if (st && st->initialQuickMachineTimerActive) {
                KillTimer(hwnd, IDT_REPORT_INITIAL_QUICK_MACHINE);
                st->initialQuickMachineTimerActive = false;
            }
            if (st) st->skipInitialQuickMachineLoad = true;
            std::unique_ptr<RegularReportOpenTarget> target(
                reinterpret_cast<RegularReportOpenTarget*>(lp));
            if (app::window_task_detail::sessionSuspended() ||
                (target && target->session != app::window_task_detail::sessionGeneration())) return 0;
            if (st && target) regularOpenReportTarget(st, *target);
            return 0;
        }

        case WM_SIZE:
            if (st && st->pendingSplitterX > 0 && IsZoomed(hwnd)) {
                st->splitterX = st->pendingSplitterX; st->splitterUserSet = true;
                st->pendingSplitterX = 0;
            }
            layout(hwnd, st); return 0;

        case WM_TIMER:
            if (st && wp == IDT_REPORT_INITIAL_QUICK_MACHINE) {
                KillTimer(hwnd, IDT_REPORT_INITIAL_QUICK_MACHINE);
                st->initialQuickMachineTimerActive = false;
                if (!st->skipInitialQuickMachineLoad &&
                    search::trim(st->selectedMachineCode).empty()) {
                    applyQuickMachineSlot(st, 0, false);
                }
                return 0;
            }
            if (st && wp == IDT_REPORT_AUTO_REFRESH) {
                if (regularIsAutoRefreshChecked(st)) runAutoRefreshQuery(st);
                else regularStopAutoRefreshTimer(st);
                return 0;
            }
            break;

        case search::WM_SPLITTER_DRAG:
            if (st && reinterpret_cast<HWND>(lp) == st->splitter) {
                st->splitterX = static_cast<int>(wp); st->splitterUserSet = true;
                layout(hwnd, st);
            }
            return 0;

        case search::WM_SPLITTER_RELEASED:
            if (st && reinterpret_cast<HWND>(lp) == st->splitter) {
                st->splitterX = static_cast<int>(wp); st->splitterUserSet = true;
                layout(hwnd, st);
                search::save_module_int(L"RegularReport", L"SplitterX", st->splitterX);
            }
            return 0;

        case WM_COMMAND:
            if (st && LOWORD(wp) == REGULAR_IDC_COMPACT) {
                enterCompactMode(st); return 0;
            }
            if (LOWORD(wp) == REGULAR_IDM_REPORT_PRINT_BARCODE) {
                MessageBoxW(reportOwner(st), regularPrintBarcodeForContext(st).c_str(),
                            L"常规报告", MB_ICONINFORMATION);
                return 0;
            }
            if (LOWORD(wp) == REGULAR_IDM_REPORT_PRINT_CHECKED_BARCODES) {
                const std::wstring message = regularPrintCheckedBarcodes(st);
                if (!message.empty())
                    MessageBoxW(reportOwner(st), message.c_str(), L"常规报告",
                                MB_ICONINFORMATION);
                return 0;
            }
            if (LOWORD(wp) == REGULAR_IDM_REPORT_TREND) {
                regularShowTrendForContext(st);
                return 0;
            }
            break;

        case app::WM_APP_FONT_CHANGED:
            if (st && lp) {
                if (IsWindow(st->machinePickerPopup)) DestroyWindow(st->machinePickerPopup);
                // Update existing controls so detached panels and selections survive.
                st->ctx.uiFont = reinterpret_cast<HFONT>(lp);
                if (st->compactWindow) regularApplyFont(st->compactWindow, st->ctx.uiFont);
                regularApplyFont(hwnd, st->ctx.uiFont);
                regularRefreshLeftGroupTitleFont(st);
                layout(hwnd, st);
            }
            return 0;

        case app::WM_APP_SETTINGS_CHANGED:
            if (st) regularUpdateQuickMachineButtonLabels(st);
            return 0;

        case WM_CTLCOLORSTATIC: {
            HDC dc = reinterpret_cast<HDC>(wp);
            HWND ctl = reinterpret_cast<HWND>(lp);
            if (GetPropW(ctl, L"RegularEmergencyLabel")) {
                SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(0xE6, 0, 0));
                return reinterpret_cast<LRESULT>(st ? st->panelBrush : nullptr);
            }
            if (GetPropW(ctl, L"RegularLeftLabel")) {
                SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(0x00, 0x00, 0xC4));
                return reinterpret_cast<LRESULT>(st ? st->panelBrush : nullptr);
            }
            SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(0, 0, 0xCC));
            return reinterpret_cast<LRESULT>(st ? st->panelBrush : nullptr);
        }

        case WM_CTLCOLORDLG:
            return reinterpret_cast<LRESULT>(st ? st->bgBrush : nullptr);

        case WM_DESTROY: {
            MSG pending{};
            while (PeekMessageW(&pending, hwnd, WM_REGULAR_OPEN_REPORT,WM_REGULAR_OPEN_REPORT, PM_REMOVE))
                delete reinterpret_cast<RegularReportOpenTarget*>(pending.lParam);
        }

            RemovePropW(hwnd, REGULAR_REPORT_PROP_STATE);
            if (st) {
                st->destroying = true;
                leaveCompactMode(st, false);
                st->reportQueryTask.cancel();
                st->resultQueryTask.cancel();
                st->pictureQueryTask.cancel();
                st->barcodePrintTask.cancel();
                st->reportSendTask.cancel();
                st->comparisonTask.cancel();
                if (st->initialQuickMachineTimerActive) {
                    KillTimer(hwnd, IDT_REPORT_INITIAL_QUICK_MACHINE);
                    st->initialQuickMachineTimerActive = false;
                }
                regularStopAutoRefreshTimer(st);
                regularFinishResultEdit(st, RegularResultEditExit::discard);
                if (IsWindow(st->machinePickerPopup)) DestroyWindow(st->machinePickerPopup);
                if (IsWindow(st->picturePopup)) DestroyWindow(st->picturePopup);
                delete st->pictureImage; st->pictureImage = nullptr;
                if (st->pictureStream) { st->pictureStream->Release(); st->pictureStream = nullptr; }
                if (st->gdiplusReady) {
                    Gdiplus::GdiplusShutdown(st->gdiplusToken);
                    st->gdiplusReady = false; st->gdiplusToken = 0;
                }
                if (st->bgBrush) DeleteObject(st->bgBrush);
                if (st->panelBrush) DeleteObject(st->panelBrush);
                if (st->blackBrush) DeleteObject(st->blackBrush);
                if (st->groupTitleFont) DeleteObject(st->groupTitleFont);
                delete st;
            }
            break;
    }
    return DefMDIChildProcW(hwnd, msg, wp, lp);
}

}  // namespace

// ============================================================================
// Public entry point
// ============================================================================

bool regular_report_translate_action_message(MSG* message) {
    if (!message || message->message != WM_KEYDOWN || (message->wParam != VK_F2 && message->wParam != VK_F9) ||
        app::window_task_detail::sessionSuspended()) return false;
    for (HWND window = message->hwnd; window; window = GetAncestor(window, GA_PARENT)) {
        auto* state = reinterpret_cast<RegularReportState*>(GetPropW(window, REGULAR_REPORT_PROP_STATE));
        if (!state) continue;
        if (state->compactAttached || !IsWindowEnabled(GetAncestor(window, GA_ROOT))) return false;
        if ((message->lParam & (1LL << 30)) == 0) {
            if (message->wParam == VK_F9) regularSendSelectedReport(state);
            else regularSaveSelectedReportResults(state);
        }
        return true;
    }
    return false;
}

bool regular_report_translate_compact_message(MSG* message) {
    if (!message || !message->hwnd) return false;
    HWND root = GetAncestor(message->hwnd, GA_ROOT);
    wchar_t className[64]{};
    GetClassNameW(root, className, 64);
    if (lstrcmpW(className, REGULAR_REPORT_COMPACT_CLASS) != 0) return false;
    auto* st = reinterpret_cast<RegularReportState*>(GetWindowLongPtrW(root, GWLP_USERDATA));
    if (!st || !st->compactAttached || !IsWindowEnabled(root) ||
        app::window_task_detail::sessionSuspended()) return false;
    if (message->message == WM_KEYDOWN) {
        if (message->wParam == VK_F9) {
            if ((message->lParam & (1LL << 30)) == 0) regularSendSelectedReport(st);
            return true;
        }
        if (message->wParam == VK_F5) {
            regularFinishResultEdit(st, RegularResultEditExit::leave, false);
            SendMessageW(root, WM_COMMAND, REGULAR_IDC_COMPACT_REFRESH, 0);
            return true;
        }
        // Let the in-cell editor handle its own Enter/Escape/Tab keys.
        if (message->hwnd == st->resultEdit || message->hwnd == st->resultOptions) return false;
        if (message->wParam == VK_ESCAPE ||
            (message->wParam == VK_F4 && GetKeyState(VK_CONTROL) < 0)) {
            leaveCompactMode(st);
            return true;
        }
    }
    return IsDialogMessageW(root, message) != FALSE;
}

HWND create_regular_report_module(const ModuleContext& ctx) {
    if (HWND ex = activate_existing_mdi_child_by_title(
            ctx.mdiClient, REGULAR_REPORT_WINDOW_TITLE)) {
        auto* existing = reinterpret_cast<RegularReportState*>(GetPropW(ex, REGULAR_REPORT_PROP_STATE));
        if (existing && existing->compactWindow) enterCompactMode(existing);
        return ex;
    }

    static bool reg = false;
    if (!reg) {
        REGISTER_MDI_CHILD_CLASS(ctx.instance, wndProc, REGULAR_REPORT_WND_CLASS, reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1));
        reg = true;
    }

    auto* st = new RegularReportState; st->ctx = ctx;
    MDICREATESTRUCTW mcs{};
    mcs.szClass = REGULAR_REPORT_WND_CLASS;
    mcs.szTitle = REGULAR_REPORT_WINDOW_TITLE;
    mcs.hOwner = ctx.instance;
    mcs.x = mcs.y = mcs.cx = mcs.cy = CW_USEDEFAULT;

    mcs.lParam = reinterpret_cast<LPARAM>(st);
    HWND child = reinterpret_cast<HWND>(
        SendMessageW(ctx.mdiClient, WM_MDICREATE, 0, reinterpret_cast<LPARAM>(&mcs)));
    if (child) SendMessageW(ctx.mdiClient, WM_MDIMAXIMIZE, reinterpret_cast<WPARAM>(child), 0);
    else { delete st; }
    return child;
}

#endif

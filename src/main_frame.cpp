#include <winsock2.h> // must come before windows.h

#include "main_app.h"
#include "window_message_loop.h"
#include "single_instance.h"
#include "resource.h"
#include "search_text.h"

#include <algorithm>
#include <commctrl.h>
#include <exception>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <iphlpapi.h>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <windows.h>

#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "ws2_32.lib")

#include "app_settings.h"
#include "app_settings_io.h"
#include "backup_blood_statistics_module.h"
#include "barcode_module.h"
#include "blood_module.h"
#include "crash_handler.h"
#include "emergency_statistics_module.h"
#include "hiv_statistics_module.h"
#include "immune_duplicate_statistics_module.h"
#include "log.h"
#include "massive_transfusion_statistics_module.h"
#include "mchc_correction_module.h"
#include "menu_toolbar.h"
#include "microbiology_report_module.h"
#include "module_registry.h"
#include "outpatient_query_module.h"
#include "phone_directory_module.h"
#include "quality_control_module.h"
#include "query_module.h"
#include "regular_report_module.h"
#include "scheduled_result_check_module.h"
#include "search_ui_layout.h"
#include "settings_module.h"
#include "specimen_sign_module.h"
#include "tat_statistics_module.h"
#include "transfusion_order_statistics_module.h"
#include "update_config.h"
#include "update_source.h"
#include "update_database.h"
#include "update_package.h"
#include "update_updater.h"
#include "version.h"
#include "win32_control_id.h"
#include "window_task.h"
#include "login_dialog.h"
#include "login_source_guard.h"
namespace {

constexpr int IDM_QUERY = 1001;
constexpr int IDM_BLOOD = 1002;
constexpr int IDM_QCONTROL = 1011;
constexpr int IDM_SETTINGS = 2001;
constexpr int IDM_EXIT = 2002;
constexpr int IDM_ABOUT = 2003;
constexpr int IDM_CHECK_UPDATE = 2004;
constexpr int IDM_LOGOUT = 2005;
constexpr int IDM_SWITCH_USER = 2006;
constexpr int IDM_CASCADE = 2101;
constexpr int IDM_TILE_H = 2102;
constexpr int IDM_TILE_V = 2103;
constexpr int IDM_ARRANGE = 2104;
constexpr int IDM_CLOSE_ACTIVE = 2105;
constexpr int ID_TOOLBAR = 3100;
constexpr int ID_BTNCLOSE = 3101;
constexpr int IDM_TOOL1 = 3011;
constexpr int IDM_TOOL2 = 3012;
constexpr int IDM_TOOL3 = 3013;
constexpr int IDM_TOOL4 = 3014;
constexpr int IDM_TOOL5 = 3015;
constexpr int IDM_TOOL6 = 3016;
constexpr int IDM_MICROBIOLOGY_REPORT = 3017;
constexpr int IDM_STAT1 = 3021;
constexpr int IDM_STAT2 = 3022;
constexpr int IDM_STAT3 = 3023;
constexpr int IDM_STAT4 = 3024;
constexpr int IDM_STAT5 = 3025;
constexpr int IDM_STAT6 = 3026;
constexpr int IDM_STAT7 = 3027;
constexpr int IDM_SCHEDULED_RESULT_CHECK = 3031;
constexpr int ID_STATUS = 4001;
constexpr int ID_TIMER = 5001;
constexpr int ID_AUTO_UPDATE_TIMER = 5002;
constexpr int ID_SCHEDULED_CHECK_TIMER = 5003;

constexpr const wchar_t *MDI_CHILD_CLASS = L"MdiPlaceholderChild";
constexpr const wchar_t *UPDATE_CACHE_DIR_NAME = L"LISWorkbench\\UpdateCache";
constexpr const wchar_t *UPDATE_APP_EXE_NAME = L"lis_workbench.exe";

app::Context g_ctx;
std::optional<login::Identity> g_identity;
search::DbSettings g_authenticatedDb;
bool g_relogin = false;
login::LoginMode g_loginMode = login::LoginMode::startup;
std::wstring g_sourceDirectory;
bool authenticatedConnectionChanged() {
  return g_ctx.dbSettings.server != g_authenticatedDb.server ||
         g_ctx.dbSettings.initial_database != g_authenticatedDb.initial_database ||
         g_ctx.dbSettings.user != g_authenticatedDb.user ||
         g_ctx.dbSettings.password != g_authenticatedDb.password;
}
bool g_manualUpdateChecking = false;
std::shared_ptr<std::atomic<bool>> g_updateCancelled;
app::WindowTask g_manualUpdateTask;
app::WindowTask g_autoUpdateTask;

struct MenuDrawText {
  std::wstring text;
  bool topLevel = false;
};

struct AutoUpdateCheckDone {
  bool ok = false;
  bool updateAvailable = false;
  std::string version;
  std::string error;
};

struct ManualUpdateCheckDone {
  bool ok = false;
  lis_update::UpdateCheckResult result;
  std::string error;
};

struct UpdateSourceConfig {
  std::wstring sourceType;
  std::wstring manifestUrl;
  std::wstring folderPath;
  search::DbSettings db;
};

void showManualUpdateCheckResult(HWND hwnd, const ManualUpdateCheckDone &done);
void showAutoUpdateCheckResult(HWND hwnd, const AutoUpdateCheckDone &done);

std::vector<std::unique_ptr<MenuDrawText>> g_menuDrawTexts;

MenuDrawText *addMenuDrawText(const wchar_t *text, bool topLevel) {
  g_menuDrawTexts.push_back(std::make_unique<MenuDrawText>(
      MenuDrawText{text ? text : L"", topLevel}));
  return g_menuDrawTexts.back().get();
}

HFONT createMenuFont(int pointSize) {
  NONCLIENTMETRICSW nm{};
  nm.cbSize = sizeof(nm);
  SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(nm), &nm, 0);
  LOGFONTW lf = nm.lfMenuFont;
  HDC screen = GetDC(nullptr);
  lf.lfHeight = -MulDiv(pointSize, GetDeviceCaps(screen, LOGPIXELSY), 72);
  ReleaseDC(nullptr, screen);
  return CreateFontIndirectW(&lf);
}

void applyFontToChildren(HWND root, HFONT font) {
  if (!root || !font)
    return;
  EnumChildWindows(
      root,
      [](HWND child, LPARAM p) -> BOOL {
        if (GetDlgCtrlID(child) == ID_STATUS)
          return TRUE;
        SendMessageW(child, WM_SETFONT, static_cast<WPARAM>(p), TRUE);
        return TRUE;
      },
      reinterpret_cast<LPARAM>(font));
  InvalidateRect(root, nullptr, TRUE);
}

void broadcastFontChanged() {
  const LPARAM fontParam = reinterpret_cast<LPARAM>(g_ctx.uiFont);
  if (g_ctx.mdiClient) {
    HWND child = GetWindow(g_ctx.mdiClient, GW_CHILD);
    while (child) {
      SendMessageW(child, app::WM_APP_FONT_CHANGED, 0, fontParam);
      child = GetWindow(child, GW_HWNDNEXT);
    }
  }
  EnumThreadWindows(
      GetCurrentThreadId(),
      [](HWND hwnd, LPARAM p) -> BOOL {
        SendMessageW(hwnd, app::WM_APP_FONT_CHANGED, 0, p);
        return TRUE;
      },
      fontParam);
}

void broadcastSettingsChangedToMdiChildren() {
  if (!g_ctx.mdiClient)
    return;
  HWND child = GetWindow(g_ctx.mdiClient, GW_CHILD);
  while (child) {
    SendMessageW(child, app::WM_APP_SETTINGS_CHANGED, 0, 0);
    child = GetWindow(child, GW_HWNDNEXT);
  }
}

void rebuildUiFont(int fontSize) {
  g_ctx.fontSize = search::clamp_font_size(fontSize);
  HFONT newFont = search::create_ui_font(g_ctx.fontSize);
  HFONT newMenuFont = createMenuFont(g_ctx.fontSize);
  if (!newFont || !newMenuFont) {
    if (newFont)
      DeleteObject(newFont);
    if (newMenuFont)
      DeleteObject(newMenuFont);
    return;
  }
  HFONT oldFont = g_ctx.uiFont;
  HFONT oldMenuFont = g_ctx.menuFont;
  g_ctx.uiFont = newFont;
  g_ctx.menuFont = newMenuFont;
  applyFontToChildren(g_ctx.mainWindow, g_ctx.uiFont);
  HWND tb = GetDlgItem(g_ctx.mainWindow, ID_TOOLBAR);
  if (tb) {
    mtSetFont(tb, g_ctx.menuFont);
    RECT rc{};
    GetClientRect(g_ctx.mainWindow, &rc);
    SendMessageW(g_ctx.mainWindow, WM_SIZE, 0,
                 MAKELPARAM(rc.right - rc.left, rc.bottom - rc.top));
  }
  if (g_ctx.mainWindow)
    DrawMenuBar(g_ctx.mainWindow);
  broadcastFontChanged();
  if (oldFont)
    DeleteObject(oldFont);
  if (oldMenuFont)
    DeleteObject(oldMenuFont);
}

LRESULT CALLBACK mdiChildProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
  case WM_CREATE: {
    wchar_t title[256];
    GetWindowTextW(hwnd, title, 256);
    CreateWindowExW(0, L"STATIC", title, WS_CHILD | WS_VISIBLE | SS_CENTER, 0,
                    0, 0, 0, hwnd, nullptr, g_ctx.instance, nullptr);
    return 0;
  }
  case WM_SIZE: {
    HWND label = GetWindow(hwnd, GW_CHILD);
    if (label) {
      RECT rc;
      GetClientRect(hwnd, &rc);
      MoveWindow(label, 0, 0, rc.right, rc.bottom, TRUE);
    }
    return 0;
  }
  }
  return DefMDIChildProcW(hwnd, msg, wp, lp);
}

HWND createMdiChild(const wchar_t *title) {
  MDICREATESTRUCTW mcs{};
  mcs.szClass = MDI_CHILD_CLASS;
  mcs.szTitle = title;
  mcs.hOwner = g_ctx.instance;
  mcs.x = CW_USEDEFAULT;
  mcs.y = CW_USEDEFAULT;
  mcs.cx = CW_USEDEFAULT;
  mcs.cy = CW_USEDEFAULT;
  HWND child = reinterpret_cast<HWND>(SendMessageW(
      g_ctx.mdiClient, WM_MDICREATE, 0, reinterpret_cast<LPARAM>(&mcs)));
  SendMessageW(g_ctx.mdiClient, WM_MDIMAXIMIZE, reinterpret_cast<WPARAM>(child),
               0);
  return child;
}

HWND getActiveMdiChild() {
  if (!g_ctx.mdiClient)
    return nullptr;
  return reinterpret_cast<HWND>(
      SendMessageW(g_ctx.mdiClient, WM_MDIGETACTIVE, 0, 0));
}

int toolbarCommandForMdiChild(HWND child) {
  if (!child)
    return 0;
  wchar_t title[256]{};
  if (!GetWindowTextW(child, title, 256))
    return 0;
  if (lstrcmpW(title, L"标本签收中心") == 0)
    return IDM_TOOL3;
  if (lstrcmpW(title, L"常规报告") == 0)
    return IDM_TOOL2;
  if (lstrcmpW(title, L"输血结果查询") == 0)
    return IDM_BLOOD;
  if (lstrcmpW(title, L"微生物报告") == 0)
    return IDM_MICROBIOLOGY_REPORT;
  if (lstrcmpW(title, L"检验结果查询") == 0)
    return IDM_QUERY;
  if (lstrcmpW(title, L"质控分析") == 0)
    return IDM_QCONTROL;
  if (lstrcmpW(title, L"门诊查询") == 0)
    return IDM_TOOL5;
  if (lstrcmpW(title, L"常用电话") == 0)
    return IDM_TOOL6;
  return 0;
}

void updateToolbarState() {
  HWND tb = GetDlgItem(g_ctx.mainWindow, ID_TOOLBAR);
  if (!tb)
    return;
  HWND active = getActiveMdiChild();
  mtSetActiveButton(tb, toolbarCommandForMdiChild(active));
  mtEnableButton(tb, ID_BTNCLOSE, active != nullptr);
}

void closeActiveMdiChild() {
  HWND active = getActiveMdiChild();
  if (active)
    SendMessageW(g_ctx.mdiClient, WM_MDIDESTROY,
                 reinterpret_cast<WPARAM>(active), 0);
  updateToolbarState();
}

// ── placeholder factories (to be replaced with real modules) ────

HWND create_tool4_placeholder(const ModuleContext &) {
  return createMdiChild(L"工具4");
}

// ── module registry ─────────────────────────────────────────────

const ModuleDef g_modules[] = {
    {L"Query", L"检验管理", L"检验结果查询(&Q)...", IDM_QUERY,
     create_query_module},
    {L"Blood", L"检验管理", L"输血结果查询(&B)...", IDM_BLOOD,
     create_blood_module},
    {L"QualityControl", L"检验管理", L"质控分析(&C)", IDM_QCONTROL,
     create_quality_control_module},
    {L"Barcode", L"工具", L"已签收条码查询(&1)...", IDM_TOOL1,
     create_barcode_module},
    {L"MchcCorrection", L"工具", L"脂血MCHC校正(&2)", IDM_TOOL4,
     create_mchc_correction_module},
    {L"OutpatientQuery", L"工具", L"门诊查询(&3)", IDM_TOOL5,
     create_outpatient_query_module},
    {L"PhoneDirectory", L"工具", L"常用电话(&4)", IDM_TOOL6,
     create_phone_directory_module},
    {L"HivStatistics", L"统计分析管理", L"HIV 抗体检测统计(&1)", IDM_STAT1,
     create_hiv_statistics_module},
    {L"EmergencyStatistics", L"统计分析管理", L"急诊样本统计(&2)", IDM_STAT2,
     create_emergency_statistics_module},
    {L"ImmuneDuplicateStatistics", L"统计分析管理", L"免疫重复项目统计(&3)",
     IDM_STAT3, create_immune_duplicate_statistics_module},
    {L"BackupBloodStatistics", L"统计分析管理", L"备血统计(&4)", IDM_STAT4,
     create_backup_blood_statistics_module},
    {L"MassiveTransfusionStatistics", L"统计分析管理", L"大量输血统计(&5)",
     IDM_STAT5, create_massive_transfusion_statistics_module},
    {L"TransfusionOrderStatistics", L"统计分析管理", L"输血单统计(&6)",
     IDM_STAT6, create_transfusion_order_statistics_module},
    {L"TatStatistics", L"统计分析管理", L"检验周转时间统计(&7)", IDM_STAT7,
     create_tat_statistics_module},
    {L"ScheduledResultCheck", L"定时任务", L"定时核查结果(&1)",
     IDM_SCHEDULED_RESULT_CHECK, create_scheduled_result_check_module},
    {L"Settings", L"系统", L"系统设置(&S)...", IDM_SETTINGS,
     create_settings_module},
};
constexpr int g_moduleCount = sizeof(g_modules) / sizeof(g_modules[0]);

// ── helpers ─────────────────────────────────────────────────────

void updateStatusBarParts(HWND sb, int clientWidth) {
  int ipW = (std::max)(220, clientWidth * 22 / 100);
  int timeW = (std::max)(300, clientWidth * 26 / 100);
  int parts[] = {clientWidth * 30 / 100, clientWidth - ipW - timeW,
                 clientWidth - timeW, clientWidth};
  SendMessageW(sb, SB_SETPARTS, 4, (LPARAM)parts);
  SendMessageW(sb, WM_SIZE, 0, 0);
}

ModuleContext makeCtx() {
  ModuleContext ctx{g_ctx.mdiClient,  g_ctx.instance, g_ctx.uiFont,
                    g_ctx.dbSettings, g_ctx.fontSize, &g_ctx};
  if (g_identity) {
    ctx.employee_id = g_identity->employee_id;
    ctx.employee_name = g_identity->name;
    ctx.login_code = g_identity->code;
  }
  return ctx;
}

bool dispatchToolbarOnlyModule(int id) {
  switch (id) {
  case IDM_TOOL2:
    create_regular_report_module(makeCtx());
    updateToolbarState();
    return true;
  case IDM_TOOL3:
    create_specimen_sign_module(makeCtx());
    updateToolbarState();
    return true;
  case IDM_MICROBIOLOGY_REPORT:
    create_microbiology_report_module(makeCtx());
    updateToolbarState();
    return true;
  default:
    return false;
  }
}

void setMainStatusText(const wchar_t *text) {
  HWND sb = GetDlgItem(g_ctx.mainWindow, ID_STATUS);
  if (sb)
    SendMessageW(sb, SB_SETTEXT, 0,
                 reinterpret_cast<LPARAM>(text ? text : L""));
}

UpdateSourceConfig loadUpdateSourceConfig() {
  UpdateSourceConfig cfg;
  cfg.sourceType = search::load_module_str(
      lis_update::kConfigSection, L"SourceType", lis_update::kSourceLis);
  cfg.sourceType = lis_update::normalize_source_type(cfg.sourceType);
  cfg.db = search::load_settings(search::default_ini_path()).db;

  cfg.manifestUrl =
      search::load_module_str(lis_update::kConfigSection, L"ManifestUrl",
                              lis_update::kDefaultGithubManifestUrl);
  if (cfg.manifestUrl.empty()) {
    cfg.manifestUrl = lis_update::kDefaultGithubManifestUrl;
  }
  cfg.folderPath =
      search::load_module_str(lis_update::kConfigSection, L"FolderPath", L"");
  return cfg;
}

std::wstring quoteProcessArg(const std::wstring &value) {
  std::wstring out = L"\"";
  for (wchar_t ch : value) {
    if (ch == L'"')
      out += L'\\';
    out += ch;
  }
  out += L"\"";
  return out;
}

std::wstring programDataUpdateCacheDir() {
  DWORD needed = GetEnvironmentVariableW(L"ProgramData", nullptr, 0);
  std::wstring base;
  if (needed > 0) {
    std::wstring buffer(static_cast<size_t>(needed), L'\0');
    DWORD written =
        GetEnvironmentVariableW(L"ProgramData", buffer.data(), needed);
    if (written > 0 && written < needed) {
      buffer.resize(static_cast<size_t>(written));
      base = buffer;
    }
  }
  if (base.empty()) {
    base = search::module_dir();
  }
  return lis_update::join_update_path(base, UPDATE_CACHE_DIR_NAME);
}

std::string updateHelperError(const lis_update::UpdaterCheck& checked) {
  if (!checked.ready) LOG_WARN("update helper " + checked.diagnostic);
  else if (!checked.diagnostic.empty()) LOG_INFO("update helper " + checked.diagnostic);
  return checked.error;
}

std::string prepareLisUpdateHelper(const lis_update::UpdateCheckResult& result, const std::atomic<bool>& cancelled) {
  return updateHelperError(lis_update::prepare_lis_updater(search::module_dir(),
      result.package_path, result.manifest, cancelled));
}

bool enoughInstallSpace(const std::wstring& package_path) {
  lis_update::UpdateZipInfo zip;
  std::string error;
  if (!lis_update::validate_update_zip(package_path, zip, error)) return false;
  std::uint64_t backup_bytes=0;
  std::error_code ec;
  std::filesystem::recursive_directory_iterator it(std::filesystem::path(search::module_dir()), ec), end;
  if (ec) return false;
  for (; it!=end; it.increment(ec)) {
    if (ec) return false;
    const auto name=it->path().filename().wstring();
    if (it->is_directory(ec) && (_wcsicmp(name.c_str(),L"backup")==0 || _wcsicmp(name.c_str(),L"log")==0)) {
      it.disable_recursion_pending(); continue;
    }
    if (ec || it->is_symlink(ec)) return false;
    if (it->is_regular_file(ec)) backup_bytes+=it->file_size(ec);
    if (ec) return false;
  }
  ULARGE_INTEGER free{};
  return !ec && GetDiskFreeSpaceExW(search::module_dir().c_str(),&free,nullptr,nullptr) &&
         free.QuadPart>=backup_bytes+zip.expanded_bytes+1024*1024;
}

bool launchUpdaterForPackage(HWND hwnd, const std::wstring &package_path,
                             const std::wstring &manifest_path = {}, bool closeWindow = true) {
  const std::wstring app_dir = search::module_dir();
  const std::wstring updater_path =
      lis_update::join_update_path(app_dir, lis_update::kUpdaterExeName);
  if (!manifest_path.empty() && !enoughInstallSpace(package_path)) {
    MessageBoxW(hwnd,L"安装目录空间不足或无法完整备份，请检查磁盘空间及文件访问权限。",L"安装更新",MB_ICONERROR);
    return false;
  }
  std::wstring args;
  args += L"--app-dir " + quoteProcessArg(app_dir);
  args += L" --app-exe " + quoteProcessArg(UPDATE_APP_EXE_NAME);
  args += L" --package-file " + quoteProcessArg(package_path);
  args += L" --pid " + std::to_wstring(GetCurrentProcessId());
  if (!manifest_path.empty()) args += L" --manifest " + quoteProcessArg(manifest_path);

  auto command = quoteProcessArg(updater_path) + L" " + args;
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(updater_path.c_str(), command.data(), nullptr, nullptr, FALSE, 0,
                      nullptr, app_dir.c_str(), &startup, &process)) {
    const DWORD code = GetLastError();
    LOG_WARN("update helper install_launch win32=" + std::to_string(code));
    const auto message = L"启动 Updater.exe 失败（Windows 错误 " + std::to_wstring(code) + L"）。";
    MessageBoxW(hwnd, message.c_str(), L"安装更新", MB_ICONERROR);
    return false;
  }
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);

  if (closeWindow) PostMessageW(hwnd, WM_CLOSE, 0, 0);
  return true;
}

bool sameLisConfig(const UpdateSourceConfig& a, const UpdateSourceConfig& b) {
  return a.sourceType == b.sourceType && a.db.server == b.db.server &&
         a.db.initial_database == b.db.initial_database && a.db.user == b.db.user &&
         a.db.password == b.db.password;
}

// Fixed phase/outcome labels and validated package identifiers only: no connection data.
struct LisUpdateActivity {
  ULONGLONG started=GetTickCount64();
  std::string phase, outcome="failed", version;
  std::int64_t id=0;
  std::uint64_t bytes=0;
  explicit LisUpdateActivity(std::string stage):phase(std::move(stage)) {}
  void capture(const lis_update::UpdateManifest& m) {
    id=m.database_package_id; version=m.version; bytes=m.package.size;
  }
  ~LisUpdateActivity() {
    const std::string message="LIS update phase="+phase+" outcome="+outcome+
        " package_id="+std::to_string(id)+" version="+version+" bytes="+std::to_string(bytes)+
        " elapsed_ms="+std::to_string(GetTickCount64()-started);
    if(outcome=="failed") LOG_WARN(message); else LOG_INFO(message);
  }
};

// Shared by manual updates and the pre-login startup check.
ManualUpdateCheckDone downloadLisUpdate(const UpdateSourceConfig& cfg,
    const lis_update::UpdateManifest& manifest,
    const std::shared_ptr<std::atomic<bool>>& cancel, const std::wstring& root) {
  ManualUpdateCheckDone downloaded;
  downloaded.result.manifest = manifest;
  LisUpdateActivity activity("cache_prepare");
  activity.capture(manifest);
  GUID guid{};
  if (FAILED(CoCreateGuid(&guid))) { downloaded.error="cannot create cache identity"; return downloaded; }
  wchar_t guidText[40]{}; StringFromGUID2(guid, guidText, 40);
  const auto sharedDir = lis_update::join_update_path(root, L"db\\" + std::to_wstring(manifest.database_package_id) +
      L"-" + search::utf8_to_wide(manifest.package.sha256));
  const auto packageDir = lis_update::join_update_path(sharedDir, guidText);
  std::error_code ec;
  std::filesystem::create_directories(std::filesystem::path(packageDir), ec);
  if (ec) { downloaded.error="cannot create update cache"; return downloaded; }
  ULARGE_INTEGER free{};
  if (!GetDiskFreeSpaceExW(packageDir.c_str(),&free,nullptr,nullptr) || free.QuadPart<manifest.package.size+1024*1024) {
    downloaded.error="insufficient update cache disk space";
    std::filesystem::remove_all(std::filesystem::path(packageDir),ec);
    return downloaded;
  }
  const auto target = lis_update::join_update_path(packageDir, search::utf8_to_wide(manifest.package.file));
  lis_update::DatabaseUpdateSource source(cfg.db, [cancel]{return cancel->load();});
  const auto reusable = lis_update::join_update_path(sharedDir, search::utf8_to_wide(manifest.package.file));
  lis_update::UpdateZipInfo zip;
  std::string cacheError;
  if (!cancel->load() && lis_update::verify_update_package(reusable, manifest, cacheError) &&
      lis_update::validate_update_zip(reusable, zip, cacheError) && CopyFileW(reusable.c_str(), target.c_str(), TRUE)) {
    downloaded.ok = lis_update::verify_update_package(target, manifest, cacheError) &&
                    lis_update::validate_update_zip(target, zip, cacheError);
    if (!downloaded.ok) DeleteFileW(target.c_str());
  }
  activity.phase="download";
  if (!downloaded.ok) downloaded.ok = source.fetch_package(manifest, target, downloaded.error);
  if (downloaded.ok) {
    activity.phase="snapshot_write";
    // Never overwrite another process's reusable cache; each installer uses its own copy.
    CopyFileW(target.c_str(), reusable.c_str(), TRUE);
    std::ofstream metadata(std::filesystem::path(target+L".json"), std::ios::binary);
    metadata << lis_update::serialize_update_manifest(manifest);
    metadata.close();
    if (!metadata) { downloaded.ok=false; downloaded.error="cannot save update snapshot"; }
  }
  if (!downloaded.ok || cancel->load()) std::filesystem::remove_all(std::filesystem::path(packageDir), ec);
  downloaded.result.package_path=target;
  activity.outcome=cancel->load()?"cancelled":(downloaded.ok?"success":"failed");
  if(downloaded.ok) activity.phase="download_verified";
  return downloaded;
}

void discardLisDownload(const std::wstring& package_path) {
  if (package_path.empty()) return;
  std::error_code ec;
  std::filesystem::remove_all(std::filesystem::path(package_path).parent_path(), ec);
}

struct StartupUpdateState {
  std::shared_ptr<std::atomic<bool>> cancelled = std::make_shared<std::atomic<bool>>(false);
  bool updaterLaunched = false;
  bool closed = false;
  HWND status = nullptr;
};

LRESULT CALLBACK startupUpdateWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* state = reinterpret_cast<StartupUpdateState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (msg == WM_NCCREATE) {
    state = static_cast<StartupUpdateState*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
  }
  if (msg == WM_CLOSE && state) {
    state->closed = true;
    state->cancelled->store(true);
    SetWindowTextW(state->status, L"正在取消更新，请稍候…");
    return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

// Returns true when the current process must exit for installation or cancellation.
// Run only once per process, before any login (including adoption of an LIS session).
bool runStartupLisUpdate(HINSTANCE instance) {
  const auto cfg = loadUpdateSourceConfig();
  if (cfg.sourceType != lis_update::kSourceLis || cfg.db.server.empty() ||
      cfg.db.initial_database.empty() || cfg.db.user.empty()) return false;

  WNDCLASSW wc{};
  wc.lpfnWndProc = startupUpdateWndProc;
  wc.hInstance = instance;
  wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP));
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
  wc.lpszClassName = L"LISWorkbenchStartupUpdate";
  if (!RegisterClassW(&wc)) return false;

  StartupUpdateState state;
  HWND hwnd = CreateWindowExW(WS_EX_APPWINDOW, wc.lpszClassName, L"LIS 工作台 - 启动更新",
      WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
      (GetSystemMetrics(SM_CXSCREEN) - 480) / 2,
      (GetSystemMetrics(SM_CYSCREEN) - 150) / 2, 480, 150,
      nullptr, nullptr, instance, &state);
  if (!hwnd) return false;
  HWND status = CreateWindowExW(0, L"STATIC", L"正在检查 LIS 更新，请稍候…",
      WS_CHILD | WS_VISIBLE, 24, 24, 420, 60, hwnd, nullptr, instance, nullptr);
  state.status = status;
  SendMessageW(status, WM_SETFONT, reinterpret_cast<WPARAM>(g_ctx.uiFont), TRUE);
  ShowWindow(hwnd, SW_SHOW);
  UpdateWindow(hwnd);

  app::WindowTask task;
  const auto cancel = state.cancelled;
  const auto root = programDataUpdateCacheDir();
  const bool queued = task.start<ManualUpdateCheckDone>(
      [cfg, cancel, root, status](app::WindowTaskContext context) {
        ManualUpdateCheckDone done;
        LisUpdateActivity activity("startup_metadata");
        lis_update::DatabaseUpdateSource source(cfg.db, [cancel] { return cancel->load(); });
        done.ok = source.fetch_manifest(done.result.manifest, done.error);
        if (done.ok) activity.capture(done.result.manifest);
        activity.outcome = cancel->load() ? "cancelled" : (done.ok ? "success" : "failed");
        done.result.update_available = done.ok && lis_update::compare_version_strings(
            done.result.manifest.version, search::kVersion) > 0;
        if (!done.result.update_available || cancel->load()) return done;
        context.post([status, cancel] {
          if (!cancel->load()) SetWindowTextW(status, L"发现 LIS 新版本，正在下载并校验，完成后将自动安装重启…");
        });
        done = downloadLisUpdate(cfg, done.result.manifest, cancel, root);
        if (done.ok && !cancel->load()) {
          done.error = prepareLisUpdateHelper(done.result, *cancel);
          done.ok = done.error.empty();
        }
        return done;
      },
      [hwnd, cfg, &state](std::optional<ManualUpdateCheckDone> done, std::exception_ptr error) {
        if (!IsWindow(hwnd)) return;
        if (!state.closed && !error && done && done->ok && !done->result.package_path.empty() &&
            sameLisConfig(cfg, loadUpdateSourceConfig())) {
          const auto& path = done->result.package_path;
          state.updaterLaunched = launchUpdaterForPackage(hwnd, path, path + L".json", false);
          LOG_INFO(std::string("LIS update phase=startup_updater_launch outcome=") +
                   (state.updaterLaunched ? "success" : "failed"));
        } else if (!state.closed && (error || !done || !done->ok)) {
          LOG_WARN("LIS startup update failed; continuing to login");
          // Metadata failures (offline/unpublished) should not interrupt startup.
          // A failed download of an available version deserves a visible explanation.
          if (done && !done->result.manifest.version.empty()) {
            const auto message = L"自动更新未完成，将继续登录。\r\n" + search::utf8_to_wide(done->error);
            MessageBoxW(hwnd, message.c_str(), L"LIS 更新", MB_OK | MB_ICONWARNING);
          }
        }
        if (!state.updaterLaunched && done) discardLisDownload(done->result.package_path);
        DestroyWindow(hwnd);
        app::wake_window_message_loop();
      });
  if (!queued) DestroyWindow(hwnd);
  MSG msg{};
  while (IsWindow(hwnd)) {
    const auto result = GetMessageW(&msg, nullptr, 0, 0);
    if (result <= 0) { state.closed = true; break; }
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  cancel->store(true);
  task.cancel();
  if (IsWindow(hwnd)) DestroyWindow(hwnd);
  return state.updaterLaunched || state.closed;
}

void prepareManualLisInstall(HWND hwnd, const UpdateSourceConfig& cfg,
                             const std::shared_ptr<std::atomic<bool>>& cancel,
                             const lis_update::UpdateCheckResult& result) {
  g_manualUpdateChecking = true;
  setMainStatusText(L"正在检查安装所需的更新器；再次点击检查更新可取消...");
  const bool queued = g_manualUpdateTask.start<std::string>(
      [result, cancel] { return prepareLisUpdateHelper(result, *cancel); },
      [hwnd, cfg, cancel, path = result.package_path](std::optional<std::string> error, std::exception_ptr exception) {
        g_manualUpdateChecking = false;
        setMainStatusText(L"就绪");
        if (!IsWindow(hwnd) || cancel->load()) {
          discardLisDownload(path);
          return;
        }
        if (!sameLisConfig(cfg, loadUpdateSourceConfig())) {
          discardLisDownload(path);
          MessageBoxW(hwnd, L"数据库或更新源配置已改变，请重新检查更新。", L"LIS 更新", MB_ICONINFORMATION);
          return;
        }
        if (exception || !error || !error->empty()) {
          discardLisDownload(path);
          const auto message = error ? search::utf8_to_wide(*error) : L"更新器检查失败。";
          MessageBoxW(hwnd, message.c_str(), L"LIS 安装失败", MB_ICONERROR);
          return;
        }
        const bool launched = launchUpdaterForPackage(hwnd, path, path + L".json");
        LOG_INFO(std::string("LIS update phase=updater_launch outcome=") + (launched ? "success" : "failed"));
        if (!launched) discardLisDownload(path);
      });
  if (!queued) {
    discardLisDownload(result.package_path);
    g_manualUpdateChecking = false;
    setMainStatusText(L"就绪");
    MessageBoxW(hwnd, L"无法启动更新器检查任务。", L"LIS 安装失败", MB_ICONERROR);
  }
}

void startLisUpdateCheck(HWND hwnd, const UpdateSourceConfig& cfg) {
  if (cfg.db.server.empty() || cfg.db.initial_database.empty() || cfg.db.user.empty()) {
    MessageBoxW(hwnd, L"请先在系统设置中配置 LIS 数据库连接。", L"检查更新", MB_ICONWARNING);
    return;
  }
  g_manualUpdateChecking = true;
  g_updateCancelled = std::make_shared<std::atomic<bool>>(false);
  const auto cancel = g_updateCancelled;
  setMainStatusText(L"正在检查 LIS 版本；再次点击检查更新可取消...");
  bool queued = g_manualUpdateTask.start<ManualUpdateCheckDone>(
      [cfg, cancel] {
        ManualUpdateCheckDone done;
        LisUpdateActivity activity("metadata");
        lis_update::DatabaseUpdateSource source(cfg.db, [cancel]{return cancel->load();});
        done.ok = source.fetch_manifest(done.result.manifest, done.error);
        if(done.ok) activity.capture(done.result.manifest);
        activity.outcome=cancel->load()?"cancelled":(done.ok?"success":"failed");
        done.result.update_available = done.ok && lis_update::compare_version_strings(
            done.result.manifest.version, search::kVersion) > 0;
        return done;
      },
      [hwnd, cfg, cancel](std::optional<ManualUpdateCheckDone> done, std::exception_ptr exception) {
        g_manualUpdateChecking = false;
        setMainStatusText(L"就绪");
        if (!IsWindow(hwnd) || cancel->load()) return;
        if (!sameLisConfig(cfg, loadUpdateSourceConfig())) {
          MessageBoxW(hwnd, L"数据库或更新源配置已改变，请重新检查更新。", L"检查更新", MB_ICONINFORMATION);
          return;
        }
        if (exception || !done || !done->ok) {
          const auto error = done ? done->error : "update task failed";
          MessageBoxW(hwnd, search::utf8_to_wide(error).c_str(), L"LIS 检查失败", MB_ICONERROR);
          return;
        }
        if (!done->result.update_available) {
          MessageBoxW(hwnd, L"当前已是最新版本。", L"检查更新", MB_ICONINFORMATION);
          return;
        }
        const auto manifest = done->result.manifest;
        std::wstring message = L"当前版本：" + search::utf8_to_wide(search::kVersion) +
            L"\r\n新版本：" + search::utf8_to_wide(manifest.version) + L"\r\n更新包：" +
            std::to_wstring((manifest.package.size + 1024*1024-1)/(1024*1024)) + L" MB";
        if (!manifest.release_notes.empty()) message += L"\r\n" + search::utf8_to_wide(manifest.release_notes);
        message += L"\r\n\r\n是否下载此版本？";
        if (MessageBoxW(hwnd, message.c_str(), L"LIS 更新", MB_YESNO|MB_ICONQUESTION|MB_DEFBUTTON2) != IDYES) return;
        if (!sameLisConfig(cfg, loadUpdateSourceConfig())) return;
        g_manualUpdateChecking = true;
        setMainStatusText(L"正在下载 LIS 更新；再次点击检查更新可取消...");
        const auto root = programDataUpdateCacheDir();
        bool downloading = g_manualUpdateTask.start<ManualUpdateCheckDone>(
            [cfg, manifest, cancel, root] {
              return downloadLisUpdate(cfg, manifest, cancel, root);
            },
            [hwnd, cfg, cancel](std::optional<ManualUpdateCheckDone> downloaded, std::exception_ptr exception) {
              g_manualUpdateChecking=false; setMainStatusText(L"就绪");
              // This path belongs to this task's GUID directory; shared complete caches remain reusable.
              const auto discardSession = [&] {
                if (downloaded) discardLisDownload(downloaded->result.package_path);
              };
              if (!IsWindow(hwnd) || cancel->load()) { discardSession(); return; }
              if (!sameLisConfig(cfg,loadUpdateSourceConfig())) {
                discardSession();
                LOG_INFO("LIS update phase=install_confirmation outcome=config_changed");
                MessageBoxW(hwnd,L"数据库或更新源配置已改变，请重新检查更新。",L"LIS 更新",MB_ICONINFORMATION); return;
              }
              if (exception || !downloaded || !downloaded->ok) {
                const auto error=downloaded ? downloaded->error : "download task failed";
                MessageBoxW(hwnd,search::utf8_to_wide(error).c_str(),L"LIS 下载失败",MB_ICONERROR); return;
              }
              if (MessageBoxW(hwnd,L"更新包已下载并校验。是否立即安装并重启？",L"LIS 更新",
                              MB_YESNO|MB_ICONQUESTION|MB_DEFBUTTON2)==IDYES && sameLisConfig(cfg,loadUpdateSourceConfig())) {
                prepareManualLisInstall(hwnd, cfg, cancel, downloaded->result);
              } else {
                LOG_INFO("LIS update phase=install_confirmation outcome=declined_or_config_changed");
                discardSession();
              }
            });
        if (!downloading) {g_manualUpdateChecking=false;setMainStatusText(L"无法启动下载任务");}
      });
  if (!queued) {g_manualUpdateChecking=false;setMainStatusText(L"无法启动检查任务");}
}

void startManualUpdateCheck(HWND hwnd) {
  if (g_manualUpdateChecking) {
    if (g_updateCancelled && !g_updateCancelled->load()) {
      g_updateCancelled->store(true);
      setMainStatusText(L"正在取消更新任务...");
      return;
    }
    MessageBoxW(hwnd, L"正在检查更新，请稍候。", L"检查更新",
                MB_ICONINFORMATION);
    return;
  }

  const UpdateSourceConfig cfg = loadUpdateSourceConfig();
  if (cfg.sourceType == lis_update::kSourceLis) { startLisUpdateCheck(hwnd, cfg); return; }
  g_updateCancelled.reset();
  if (cfg.sourceType == lis_update::kSourceHttp) {
    if (cfg.manifestUrl.empty()) {
      MessageBoxW(hwnd, L"请先在系统设置中填写 HTTP manifest URL。",
                  L"检查更新", MB_ICONWARNING);
      return;
    }
  } else if (cfg.folderPath.empty()) {
    MessageBoxW(hwnd, L"请先在系统设置中填写共享文件夹路径。", L"检查更新",
                MB_ICONWARNING);
    return;
  }

  g_manualUpdateChecking = true;
  setMainStatusText(L"正在检查更新...");

  const std::wstring cache_dir = programDataUpdateCacheDir();
  const bool queued = g_manualUpdateTask.start<ManualUpdateCheckDone>(
      [cfg, cache_dir] {
        ManualUpdateCheckDone done;
        std::unique_ptr<lis_update::IUpdateSource> source;
        if (cfg.sourceType == lis_update::kSourceHttp) {
          source =
              std::make_unique<lis_update::HttpUpdateSource>(cfg.manifestUrl);
        } else {
          source =
              std::make_unique<lis_update::FolderUpdateSource>(cfg.folderPath);
        }

        done.ok = lis_update::check_and_fetch_update(
            *source, search::kVersion, cache_dir, done.result, done.error);
        if (done.ok && done.result.update_available) {
          const auto app_dir = search::module_dir();
          done.error = updateHelperError(lis_update::probe_updater(
              app_dir, lis_update::join_update_path(app_dir, lis_update::kUpdaterExeName)));
          done.ok = done.error.empty();
        }
        return done;
      },
      [hwnd](std::optional<ManualUpdateCheckDone> done,
             std::exception_ptr error) {
        if (!IsWindow(hwnd))
          return;
        if (error || !done) {
          g_manualUpdateChecking = false;
          setMainStatusText(L"就绪");
          MessageBoxW(hwnd, L"检查更新时发生后台任务异常。", L"检查更新失败",
                      MB_ICONERROR);
          return;
        }
        showManualUpdateCheckResult(hwnd, *done);
      });
  if (!queued) {
    g_manualUpdateChecking = false;
    setMainStatusText(L"就绪");
    MessageBoxW(hwnd, L"无法启动更新检查后台任务。", L"检查更新失败",
                MB_ICONERROR);
  }
}

void showManualUpdateCheckResult(HWND hwnd, const ManualUpdateCheckDone &done) {
  g_manualUpdateChecking = false;
  setMainStatusText(L"就绪");

  if (!done.ok) {
    MessageBoxW(hwnd, search::utf8_to_wide(done.error).c_str(), L"检查更新失败",
                MB_ICONERROR);
    return;
  }

  if (!done.result.update_available) {
    const std::wstring message = L"当前已是最新版本。\r\n当前版本：" +
                                 search::utf8_to_wide(search::kVersion);
    MessageBoxW(hwnd, message.c_str(), L"检查更新", MB_ICONINFORMATION);
    return;
  }

  const std::wstring message =
      L"发现新版本：" + search::utf8_to_wide(done.result.manifest.version) +
      L"\r\n更新包已缓存到：\r\n" + done.result.package_path +
      L"\r\n\r\n是否立即安装并重启程序？";
  const int answer = MessageBoxW(hwnd, message.c_str(), L"检查更新",
                                 MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2);
  if (answer == IDYES) {
    launchUpdaterForPackage(hwnd, done.result.package_path);
  }
}

std::wstring todayUpdateStamp() {
  SYSTEMTIME st{};
  GetLocalTime(&st);
  wchar_t buf[16]{};
  swprintf(buf, 16, L"%04d%02d%02d", st.wYear, st.wMonth, st.wDay);
  return buf;
}

bool shouldAutoCheckUpdateToday() {
  if (loadUpdateSourceConfig().sourceType == lis_update::kSourceLis) return false;
  if (!search::load_module_int(lis_update::kConfigSection, L"AutoCheck", 0)) {
    return false;
  }
  const std::wstring today = todayUpdateStamp();
  const std::wstring last = search::load_module_str(lis_update::kConfigSection,
                                                    L"LastCheckTime", L"");
  return last != today;
}

void markAutoCheckUpdateToday() {
  search::save_module_str(lis_update::kConfigSection, L"LastCheckTime",
                          todayUpdateStamp());
}

void startAutoUpdateCheck(HWND hwnd) {
  if (loadUpdateSourceConfig().sourceType == lis_update::kSourceLis) return;
  const UpdateSourceConfig cfg = loadUpdateSourceConfig();

  if (cfg.sourceType == lis_update::kSourceHttp && cfg.manifestUrl.empty())
    return;
  if (cfg.sourceType != lis_update::kSourceHttp && cfg.folderPath.empty())
    return;

  g_autoUpdateTask.start<AutoUpdateCheckDone>(
      [cfg] {
        AutoUpdateCheckDone done;
        std::unique_ptr<lis_update::IUpdateSource> source;
        if (cfg.sourceType == lis_update::kSourceHttp) {
          source =
              std::make_unique<lis_update::HttpUpdateSource>(cfg.manifestUrl);
        } else {
          source =
              std::make_unique<lis_update::FolderUpdateSource>(cfg.folderPath);
        }

        lis_update::UpdateManifest manifest;
        done.ok = source->fetch_manifest(manifest, done.error);
        if (done.ok && lis_update::compare_version_strings(
                           manifest.version, search::kVersion) > 0) {
          done.updateAvailable = true;
          done.version = manifest.version;
        }
        return done;
      },
      [hwnd](std::optional<AutoUpdateCheckDone> done,
             std::exception_ptr error) {
        if (!IsWindow(hwnd) || error || !done)
          return;
        showAutoUpdateCheckResult(hwnd, *done);
      });
}

void showAutoUpdateCheckResult(HWND hwnd, const AutoUpdateCheckDone &done) {
  if (!done.ok || !done.updateAvailable)
    return;
  const std::wstring message = L"发现新版本：" +
                               search::utf8_to_wide(done.version) +
                               L"\r\n是否现在下载并安装更新？";
  const int answer = MessageBoxW(hwnd, message.c_str(), L"自动检查更新",
                                 MB_ICONINFORMATION | MB_YESNO | MB_DEFBUTTON2);
  if (answer == IDYES) {
    startManualUpdateCheck(hwnd);
  }
}

void appendOwnerDrawItem(HMENU menu, UINT_PTR id, const wchar_t *text,
                         bool enabled = true) {
  UINT flags = MF_OWNERDRAW | (enabled ? MF_ENABLED : MF_GRAYED);
  AppendMenuW(menu, flags, id,
              reinterpret_cast<LPCWSTR>(addMenuDrawText(text, false)));
}

// ── menu setup ──────────────────────────────────────────────────

HMENU setupMenus(HWND hwnd) {
  HMENU bar = CreateMenu();
  HMENU subMenus[8]{};
  const wchar_t *subNames[8]{};
  int subCount = 0;

  // Keep the main menu order stable, including empty categories reserved for
  // future modules. Modules can opt into a category through menuParent.
  constexpr const wchar_t *kTopLevelMenuNames[] = {
      L"检验管理", L"工具", L"统计分析管理", L"定时任务", L"系统",
  };
  for (const wchar_t *name : kTopLevelMenuNames) {
    subMenus[subCount] = CreatePopupMenu();
    subNames[subCount] = name;
    AppendMenuW(bar, MF_POPUP | MF_OWNERDRAW, (UINT_PTR)subMenus[subCount],
                reinterpret_cast<LPCWSTR>(addMenuDrawText(name, true)));
    ++subCount;
  }

  // Auto-generate menus from g_modules[], grouped by menuParent
  for (int i = 0; i < g_moduleCount; i++) {
    const auto &m = g_modules[i];
    int idx = -1;
    for (int j = 0; j < subCount; j++) {
      if (wcscmp(subNames[j], m.menuParent) == 0) {
        idx = j;
        break;
      }
    }
    if (idx < 0) {
      subMenus[subCount] = CreatePopupMenu();
      subNames[subCount] = m.menuParent;
      AppendMenuW(
          bar, MF_POPUP | MF_OWNERDRAW, (UINT_PTR)subMenus[subCount],
          reinterpret_cast<LPCWSTR>(addMenuDrawText(m.menuParent, true)));
      idx = subCount++;
    }
    appendOwnerDrawItem(subMenus[idx], static_cast<UINT_PTR>(m.menuId),
                        m.menuLabel);
  }

  // Avoid presenting a blank popup until the first scheduled-task module is
  // registered. The placeholder is disabled and carries no command.
  for (int j = 0; j < subCount; j++) {
    if (wcscmp(subNames[j], L"定时任务") == 0 &&
        GetMenuItemCount(subMenus[j]) == 0) {
      appendOwnerDrawItem(subMenus[j], 0, L"功能预留", false);
      break;
    }
  }

  // Fixed: window menu
  HMENU windowMenu = CreatePopupMenu();
  appendOwnerDrawItem(windowMenu, IDM_CASCADE, L"层叠(&C)");
  appendOwnerDrawItem(windowMenu, IDM_TILE_H, L"水平平铺(&H)");
  appendOwnerDrawItem(windowMenu, IDM_TILE_V, L"垂直平铺(&V)");
  AppendMenuW(windowMenu, MF_SEPARATOR, 0, nullptr);
  appendOwnerDrawItem(windowMenu, IDM_ARRANGE, L"排列图标(&A)");
  AppendMenuW(windowMenu, MF_SEPARATOR, 0, nullptr);
  appendOwnerDrawItem(windowMenu, IDM_CLOSE_ACTIVE, L"关闭当前(&L)");
  AppendMenuW(bar, MF_POPUP | MF_OWNERDRAW, (UINT_PTR)windowMenu,
              reinterpret_cast<LPCWSTR>(addMenuDrawText(L"窗口(&W)", true)));

  // Fixed items appended to last menu (L"系统")
  for (int j = 0; j < subCount; j++) {
    if (wcscmp(subNames[j], L"系统") == 0) {
      appendOwnerDrawItem(subMenus[j], IDM_SWITCH_USER, L"切换账号...");
      appendOwnerDrawItem(subMenus[j], IDM_LOGOUT, L"退出登录");
      AppendMenuW(subMenus[j], MF_SEPARATOR, 0, nullptr);
      appendOwnerDrawItem(subMenus[j], IDM_CHECK_UPDATE, L"检查更新(&U)...");
      AppendMenuW(subMenus[j], MF_SEPARATOR, 0, nullptr);
      appendOwnerDrawItem(subMenus[j], IDM_ABOUT, L"关于(&A)...");
      appendOwnerDrawItem(subMenus[j], IDM_EXIT, L"退出(&X)");
      break;
    }
  }

  SetMenu(hwnd, bar);
  return windowMenu;
}

void updateTimePane(HWND hwnd) {
  HWND sb = GetDlgItem(hwnd, ID_STATUS);
  if (!sb)
    return;
  SYSTEMTIME st{};
  GetLocalTime(&st);
  wchar_t buf[64];
  swprintf(buf, 64, L"当前时间：%d年%d月%d日 %d:%02d:%02d", st.wYear, st.wMonth,
           st.wDay, st.wHour, st.wMinute, st.wSecond);
  SendMessageW(sb, SB_SETTEXT, MAKEWPARAM(3, SBT_NOBORDERS), (LPARAM)buf);
}

std::wstring getLocalIp() {
  ULONG bufLen = 0;
  GetAdaptersInfo(nullptr, &bufLen);
  if (bufLen == 0)
    return L"0.0.0.0";
  std::vector<BYTE> buf(bufLen);
  auto *p = reinterpret_cast<PIP_ADAPTER_INFO>(buf.data());
  if (GetAdaptersInfo(p, &bufLen) != ERROR_SUCCESS)
    return L"0.0.0.0";
  while (p) {
    if (p->IpAddressList.IpAddress.String[0] != '0' &&
        strcmp(p->IpAddressList.IpAddress.String, "127.0.0.1") != 0) {
      return search::utf8_to_wide(p->IpAddressList.IpAddress.String);
    }
    p = p->Next;
  }
  return L"0.0.0.0";
}

void setupStatusBar(HWND hwnd) {
  HWND sb = CreateWindowExW(0, STATUSCLASSNAMEW, L"", WS_CHILD | WS_VISIBLE, 0,
                            0, 0, 0, hwnd, win32_control_id(ID_STATUS),
                            g_ctx.instance, nullptr);
  RECT rc;
  GetClientRect(hwnd, &rc);
  updateStatusBarParts(sb, rc.right - rc.left);
  const auto status = g_identity ? L"操作员：" + g_identity->name : L"未登录";
  SendMessageW(sb, SB_SETTEXT, 0, reinterpret_cast<LPARAM>(status.c_str()));
  std::wstring ip = L"本机：" + getLocalIp();
  SendMessageW(sb, SB_SETTEXT, MAKEWPARAM(2, SBT_NOBORDERS),
               (LPARAM)ip.c_str());
}

bool measureMenuItem(LPMEASUREITEMSTRUCT mi) {
  if (!mi || mi->CtlType != ODT_MENU || !mi->itemData)
    return false;
  auto *data = reinterpret_cast<MenuDrawText *>(mi->itemData);
  HDC dc = GetDC(g_ctx.mainWindow);
  HFONT old = g_ctx.menuFont
                  ? static_cast<HFONT>(SelectObject(dc, g_ctx.menuFont))
                  : nullptr;
  RECT textRc{0, 0, 0, 0};
  DrawTextW(dc, data->text.c_str(), -1, &textRc, DT_SINGLELINE | DT_CALCRECT);
  TEXTMETRICW tm{};
  GetTextMetricsW(dc, &tm);
  if (old)
    SelectObject(dc, old);
  ReleaseDC(g_ctx.mainWindow, dc);
  const int horizontalPad = data->topLevel ? 22 : 42;
  mi->itemWidth = (std::max)(textRc.right - textRc.left + horizontalPad,
                             tm.tmAveCharWidth * 4);
  mi->itemHeight = tm.tmHeight + 8;
  return true;
}

bool drawMenuItem(LPDRAWITEMSTRUCT di) {
  if (!di || di->CtlType != ODT_MENU || !di->itemData)
    return false;
  auto *data = reinterpret_cast<MenuDrawText *>(di->itemData);
  const bool selected = (di->itemState & ODS_SELECTED) != 0;
  HBRUSH bg = GetSysColorBrush(selected ? COLOR_HIGHLIGHT : COLOR_MENU);
  FillRect(di->hDC, &di->rcItem, bg);

  HFONT old = g_ctx.menuFont
                  ? static_cast<HFONT>(SelectObject(di->hDC, g_ctx.menuFont))
                  : nullptr;
  SetBkMode(di->hDC, TRANSPARENT);
  const bool disabled = (di->itemState & (ODS_DISABLED | ODS_GRAYED)) != 0;
  SetTextColor(di->hDC, GetSysColor(selected ? COLOR_HIGHLIGHTTEXT
                                             : (disabled ? COLOR_GRAYTEXT
                                                         : COLOR_MENUTEXT)));
  RECT textRc = di->rcItem;
  textRc.left += data->topLevel ? 10 : 24;
  textRc.right -= data->topLevel ? 10 : 16;
  DrawTextW(di->hDC, data->text.c_str(), -1, &textRc,
            DT_SINGLELINE | DT_VCENTER |
                (data->topLevel ? DT_CENTER : DT_LEFT));
  if (old)
    SelectObject(di->hDC, old);
  return true;
}

LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
  case WM_CREATE: {
    HMENU windowMenu = setupMenus(hwnd);

    WNDCLASSEXW childWc{};
    childWc.cbSize = sizeof(childWc);
    childWc.lpfnWndProc = mdiChildProc;
    childWc.hInstance = g_ctx.instance;
    childWc.hIcon = LoadIconW(g_ctx.instance, MAKEINTRESOURCEW(IDI_APP));
    childWc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    childWc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    childWc.lpszClassName = MDI_CHILD_CLASS;
    RegisterClassExW(&childWc);

    CLIENTCREATESTRUCT ccs{};
    ccs.hWindowMenu = windowMenu;
    ccs.idFirstChild = 5000;
    g_ctx.mdiClient = CreateWindowExW(
        WS_EX_CLIENTEDGE, L"MDICLIENT", L"",
        WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_VSCROLL | WS_HSCROLL, 0, 0,
        0, 0, hwnd, nullptr, g_ctx.instance, &ccs);

    HWND tb = mtCreate(hwnd, g_ctx.instance, g_ctx.menuFont, ID_TOOLBAR);
    mtAddButton(tb, L"标本签收中心", IDM_TOOL3);
    mtAddButton(tb, L"常规报告", IDM_TOOL2);
    mtAddButton(tb, L"输血查询", IDM_BLOOD);
    mtAddButton(tb, L"微生物报告", IDM_MICROBIOLOGY_REPORT);
    mtAddButton(tb, L"结果查询", IDM_QUERY);
    mtAddButton(tb, L"质控分析", IDM_QCONTROL);
    mtAddButton(tb, L"门诊查询", IDM_TOOL5);
    mtAddButton(tb, L"常用电话", IDM_TOOL6);
    mtAddStretch(tb);
    mtAddCloseButton(tb, L"关闭当前", ID_BTNCLOSE, false);

    setupStatusBar(hwnd);
    updateTimePane(hwnd);
    SetTimer(hwnd, ID_TIMER, 1000, nullptr);
    start_scheduled_result_check_monitor(hwnd, makeCtx());
    SetTimer(hwnd, ID_SCHEDULED_CHECK_TIMER, 60000, nullptr);
    if (shouldAutoCheckUpdateToday()) {
      markAutoCheckUpdateToday();
      SetTimer(hwnd, ID_AUTO_UPDATE_TIMER, 15000, nullptr);
    }
    return 0;
  }
  case WM_MDIACTIVATE:
    updateToolbarState();
    break;
  case WM_TIMER: {
    if (!g_identity) return 0;
    if (wp == ID_TIMER) {
      updateTimePane(hwnd);
    } else if (wp == ID_AUTO_UPDATE_TIMER) {
      KillTimer(hwnd, ID_AUTO_UPDATE_TIMER);
      startAutoUpdateCheck(hwnd);
    } else if (wp == ID_SCHEDULED_CHECK_TIMER) {
      run_scheduled_result_check_timer();
    }
    return 0;
  }
  case WM_SIZE: {
    HWND tb = GetDlgItem(hwnd, ID_TOOLBAR);
    int tbH = tb ? mtGetHeight(tb) : 28;
    if (tb)
      MoveWindow(tb, 0, 0, LOWORD(lp), tbH, TRUE);

    RECT sbRc{};
    HWND sb = GetDlgItem(hwnd, ID_STATUS);
    if (sb)
      GetWindowRect(sb, &sbRc);
    int sbH = sb ? (sbRc.bottom - sbRc.top) : 24;
    if (g_ctx.mdiClient)
      MoveWindow(g_ctx.mdiClient, 0, tbH, LOWORD(lp), HIWORD(lp) - tbH - sbH,
                 TRUE);

    if (sb)
      updateStatusBarParts(sb, LOWORD(lp));
    return 0;
  }
  case WM_MEASUREITEM:
    if (measureMenuItem(reinterpret_cast<LPMEASUREITEMSTRUCT>(lp)))
      return TRUE;
    break;
  case WM_DRAWITEM:
    if (drawMenuItem(reinterpret_cast<LPDRAWITEMSTRUCT>(lp)))
      return TRUE;
    break;
  case WM_COMMAND: {
    int id = LOWORD(wp);
    if (!g_identity) return 0;

    // Module registry dispatch
    for (int i = 0; i < g_moduleCount; i++) {
      if (g_modules[i].menuId == id) {
        g_modules[i].create(makeCtx());
        updateToolbarState();
        return 0;
      }
    }

    if (dispatchToolbarOnlyModule(id))
      return 0;

    // Fixed items
    switch (id) {
    case IDM_LOGOUT:
    case IDM_SWITCH_USER:
      LOG_INFO(id == IDM_SWITCH_USER ? "Session transition requested mode=recommend" : "Session transition requested mode=manual");
      g_loginMode = id == IDM_SWITCH_USER ? login::LoginMode::recommend : login::LoginMode::manual;
      g_identity.reset();
      app::window_task_detail::invalidateSession();
      g_relogin = true;
      // Let the native menu/command callback unwind before destroying its
      // owner and rebuilding the authenticated session.
      if (!PostMessageW(hwnd, WM_CLOSE, 0, 0))
        DestroyWindow(hwnd);
      return 0;
    case IDM_ABOUT: {
      const std::wstring aboutText = L"LIS 工作台\n版本 " +
                                     search::utf8_to_wide(search::kVersion);
      MessageBoxW(hwnd, aboutText.c_str(), L"关于", MB_ICONINFORMATION);
      return 0;
    }
    case ID_BTNCLOSE:
      closeActiveMdiChild();
      return 0;
    case IDM_CHECK_UPDATE:
      startManualUpdateCheck(hwnd);
      return 0;
    case IDM_EXIT:
      DestroyWindow(hwnd);
      return 0;
    case IDM_CASCADE:
      SendMessageW(g_ctx.mdiClient, WM_MDICASCADE, 0, 0);
      return 0;
    case IDM_TILE_H:
      SendMessageW(g_ctx.mdiClient, WM_MDITILE, MDITILE_HORIZONTAL, 0);
      return 0;
    case IDM_TILE_V:
      SendMessageW(g_ctx.mdiClient, WM_MDITILE, MDITILE_VERTICAL, 0);
      return 0;
    case IDM_ARRANGE:
      SendMessageW(g_ctx.mdiClient, WM_MDIICONARRANGE, 0, 0);
      return 0;
    case IDM_CLOSE_ACTIVE:
      closeActiveMdiChild();
      return 0;
    }
    break;
  }
  case app::WM_APP_SETTINGS_CHANGED:
    if (!g_identity) return 0;
    if (authenticatedConnectionChanged()) {
      g_identity.reset();
      app::window_task_detail::invalidateSession();
      g_relogin = true;
      g_loginMode = login::LoginMode::manual;
      // Defer destruction until the settings page finishes its save callback.
      PostMessageW(hwnd, WM_CLOSE, 0, 0);
      return 0;
    }
    start_scheduled_result_check_monitor(hwnd, makeCtx());
    rebuildUiFont(g_ctx.fontSize);
    broadcastSettingsChangedToMdiChildren();
    return 0;
  case WM_SCHEDULED_RESULT_NOTIFICATION:
    if (g_identity) handle_scheduled_result_check_notification(lp);
    return 0;
  case WM_CLOSE:
    DestroyWindow(hwnd);
    return 0;
  case WM_DESTROY:
    LOG_INFO(g_relogin ? "Session frame closed outcome=relogin" : "Session frame closed outcome=exit");
    app::window_task_detail::invalidateSession();
    if (g_updateCancelled) g_updateCancelled->store(true);
    KillTimer(hwnd, ID_TIMER);
    KillTimer(hwnd, ID_AUTO_UPDATE_TIMER);
    KillTimer(hwnd, ID_SCHEDULED_CHECK_TIMER);
    stop_scheduled_result_check_monitor();
    g_manualUpdateTask.cancel();
    g_autoUpdateTask.cancel();
    g_manualUpdateChecking = false;
    // A main frame is one authenticated session, not the application lifetime.
    // In particular, switching accounts may destroy it inside a menu loop.
    app::wake_window_message_loop();
    return 0;
  }
  return DefFrameProcW(hwnd, g_ctx.mdiClient, msg, wp, lp);
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
  // Keep the guard alive across login, account switches and suspended sessions.
  // Do this before reading configuration, initializing logs or starting workers.
  app::SingleInstance singleInstance;
  if (!singleInstance.primary()) {
    if (singleInstance.already_running()) {
      app::activate_workbench();
      return 0;
    }
    MessageBoxW(nullptr, L"无法检查工作台运行状态，请稍后重试。", L"LIS 工作台", MB_OK | MB_ICONERROR);
    return 1;
  }
  install_crash_handler();
  applog::init(
      L"log",
      static_cast<unsigned>((std::max)(
          1, search::load_module_int(L"Logging", L"RetentionDays", 14))),
      static_cast<unsigned long long>((std::max)(
          1, (std::min)(1024,
                        search::load_module_int(L"Logging", L"MaxMiB", 20)))) *
          1024 * 1024);
  LOG_INFO("LIS 工作台 starting");

  g_ctx.instance = instance;
  auto iniSettings = search::load_settings(search::default_ini_path());
  g_ctx.dbSettings = iniSettings.db;
  g_ctx.fontSize = search::clamp_font_size(iniSettings.ui.font_size);
  g_ctx.uiFont = search::create_ui_font(g_ctx.fontSize);
  g_ctx.menuFont = createMenuFont(g_ctx.fontSize);

  INITCOMMONCONTROLSEX icc{};
  icc.dwSize = sizeof(icc);
  icc.dwICC = ICC_STANDARD_CLASSES | ICC_BAR_CLASSES;
  InitCommonControlsEx(&icc);

  if (runStartupLisUpdate(instance)) {
    DeleteObject(g_ctx.uiFont);
    DeleteObject(g_ctx.menuFont);
    return 0;
  }

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = wndProc;
  wc.hInstance = instance;
  wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP));
  wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
  wc.hbrBackground = (HBRUSH)(COLOR_APPWORKSPACE + 1);
  wc.lpszClassName = L"LISWorkbenchMainWindow";
  RegisterClassExW(&wc);

  g_sourceDirectory = search::load_module_str(L"Authentication", L"SourceDirectory", L"");
  std::optional<login::Identity> nextIdentity;
  do {
    g_relogin = false;
    if (nextIdentity) {
      g_identity = std::move(nextIdentity);
      nextIdentity.reset();
    } else {
      LOG_INFO("Session login opening");
      g_identity = login::show_dialog(instance, g_ctx.dbSettings, g_loginMode, g_sourceDirectory);
    }
    if (!g_identity) {
      LOG_INFO("Session login closed outcome=cancelled");
      break;
    }
    g_authenticatedDb = g_ctx.dbSettings;
    rebuildUiFont(g_ctx.fontSize);
    const auto title = L"LIS 工作台 — " + g_identity->name + (g_identity->adopted_source ? L"（采用已有登录）" : L"");
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, title.c_str(),
                                WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                                CW_USEDEFAULT, CW_USEDEFAULT, 1200, 800, nullptr,
                                nullptr, instance, nullptr);

    if (!hwnd) {g_identity.reset();break;}
    g_ctx.mainWindow = hwnd;
    ShowWindow(hwnd, SW_MAXIMIZE);
    UpdateWindow(hwnd);

    bool sourceSessionEnding = false;
    auto endSourceSession = [&](bool relogin) {
      g_identity.reset();
      g_relogin = relogin;
      sourceSessionEnding = true;
      app::window_task_detail::invalidateSession();
      // Unwind any modal dialog before the outer loop destroys its owner.
      PostQuitMessage(0);
    };
    std::unique_ptr<login::SourceGuard> sourceGuard;
    if (IsWindow(hwnd) && g_identity && g_identity->adopted_source) {
      sourceGuard = std::make_unique<login::SourceGuard>(
          *g_identity, g_ctx.dbSettings, g_sourceDirectory,
          [&](const login::Identity& identity) {
            if (!g_identity) return;
            if (authenticatedConnectionChanged()) {
              g_loginMode = login::LoginMode::manual;
              endSourceSession(true);
              return;
            }
            if (identity.user_id != g_identity->user_id ||
                identity.employee_id != g_identity->employee_id) {
              LOG_INFO("Session transition requested mode=verified_source");
              nextIdentity = identity;
              endSourceSession(true);
              return;
            }
            const bool nameChanged = identity.name != g_identity->name;
            g_identity = identity;
            if (nameChanged) {
              const auto title = L"LIS 工作台 — " + identity.name + L"（采用已有登录）";
              SetWindowTextW(hwnd, title.c_str());
              setMainStatusText((L"操作员：" + identity.name).c_str());
            }
          },
          [&] {
            if (!g_identity) return;
            LOG_INFO("Session login source verification expired");
            endSourceSession(false);
          });
      if (!sourceGuard->start()) endSourceSession(false);
    }
    MSG msg{};
    while (!sourceSessionEnding && IsWindow(hwnd) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
      if (!regular_report_translate_action_message(&msg) &&
          !regular_report_translate_compact_message(&msg) &&
          !TranslateMDISysAccel(g_ctx.mdiClient, &msg)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
      }
    }
    sourceGuard.reset();
    if (sourceSessionEnding) {
      // A nested loop may have consumed or reposted the session's quit message.
      PeekMessageW(&msg, nullptr, WM_QUIT, WM_QUIT, PM_REMOVE);
      if (IsWindow(hwnd)) DestroyWindow(hwnd);
    }
    // Destroy detached report/trend/settings windows as well as the MDI frame.
    // Invalidate all task generations before another user's login loop is created.
    app::window_task_detail::invalidateSession();
    std::vector<HWND> remainingWindows;
    EnumThreadWindows(GetCurrentThreadId(), [](HWND window, LPARAM parameter) -> BOOL {
      reinterpret_cast<std::vector<HWND>*>(parameter)->push_back(window);
      return TRUE;
    }, reinterpret_cast<LPARAM>(&remainingWindows));
    for (HWND window : remainingWindows) {
      if (IsWindow(window)) DestroyWindow(window);
    }
    g_identity.reset();
    g_ctx.mainWindow = nullptr;
    g_ctx.mdiClient = nullptr;
    g_menuDrawTexts.clear();
  } while (g_relogin);

  if (g_ctx.uiFont)
    DeleteObject(g_ctx.uiFont);
  if (g_ctx.menuFont)
    DeleteObject(g_ctx.menuFont);
  return 0;
}

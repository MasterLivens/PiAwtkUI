/**
 * \file updater.c
 * \brief GitHub Releases 检查 / 下载 / 准备升级包 / 启动替换脚本。
 */
#include "updater.h"
#include "app_log.h"
#include "i18n.h"
#include "util.h"

#include <cJSON.h>
#include "tkc/fs.h"
#include "tkc/path.h"
#include "tkc/process.h"
#include "tkc/thread.h"
#include "tkc/mutex.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

#ifndef PIGUI_VERSION
#define PIGUI_VERSION "0.0.0-dev"
#endif

#define UPDATER_DEFAULT_API "https://api.github.com/repos/MasterLivens/PiAwtkUI/releases/latest"

static tk_mutex_t* s_lock = NULL;
static tk_thread_t* s_thread = NULL;
static updater_status_t s_status;
static volatile bool_t s_cancel = FALSE;
static bool_t s_inited = FALSE;
static char s_payload_dir[1024] = "";
static char s_install_dir[1024] = "";
static char s_exe_name[128] = "";
static char s_updates_dir[1024] = "";

static int32_t updater_platform(void) {
#if defined(_WIN32)
  return 0;
#elif defined(__APPLE__)
  return 2;
#else
  return 1;
#endif
}

static const char* updater_platform_suffix(int32_t platform) {
  if (platform == 0) return "win-x64.zip";
  if (platform == 2) return "macos-arm64.tar.gz";
  return "linux-x64.tar.gz";
}

static void updater_lock(void) {
  if (s_lock != NULL) tk_mutex_lock(s_lock);
}

static void updater_unlock(void) {
  if (s_lock != NULL) tk_mutex_unlock(s_lock);
}

static void updater_set_state_locked(updater_state_t st) {
  s_status.state = st;
}

static void updater_set_state(updater_state_t st) {
  updater_lock();
  s_status.state = st;
  updater_unlock();
}

static void updater_set_error(const char* fmt, ...) {
  char buf[512];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  updater_lock();
  s_status.state = UPDATER_ERROR;
  tk_strncpy(s_status.message, buf, sizeof(s_status.message) - 1);
  updater_unlock();
  app_logf("步骤：升级失败：%s", buf);
}

static void updater_set_download_progress(int64_t got, int64_t total) {
  int32_t pct = -1;
  if (total > 0) {
    pct = (int32_t)((got * 100) / total);
    if (pct < 0) pct = 0;
    if (pct > 99) pct = 99;
  }
  updater_lock();
  s_status.progress = pct;
  s_status.downloaded = got;
  s_status.total_size = total;
  updater_unlock();
}

/* ==================== 纯函数 ==================== */

typedef struct _ver_parts_t {
  long nums[4];
  int32_t n;
  bool_t pre;
} ver_parts_t;

static void parse_version(const char* s, ver_parts_t* out) {
  const char* p = s;
  int32_t i;
  memset(out, 0, sizeof(*out));
  if (p == NULL) return;
  while (*p == ' ' || *p == '\t' || *p == 'v' || *p == 'V') p++;
  for (i = 0; i < 4; i++) {
    long v = 0;
    bool_t any = FALSE;
    while (*p >= '0' && *p <= '9') {
      any = TRUE;
      if (v < 100000000L) v = v * 10 + (*p - '0');
      p++;
    }
    if (!any) break;
    out->nums[out->n++] = v;
    if (*p == '.') {
      p++;
      continue;
    }
    break;
  }
  {
    const char* dash = strchr(p, '-');
    const char* plus = strchr(p, '+');
    out->pre = (dash != NULL && (plus == NULL || dash < plus)) ? TRUE : FALSE;
  }
}

int32_t updater_compare_versions(const char* a, const char* b) {
  ver_parts_t va, vb;
  int32_t i;
  parse_version(a, &va);
  parse_version(b, &vb);
  for (i = 0; i < 4; i++) {
    if (va.nums[i] != vb.nums[i]) return va.nums[i] > vb.nums[i] ? 1 : -1;
  }
  if (va.pre != vb.pre) return va.pre ? -1 : 1;
  return 0;
}

static bool_t str_ends_ci(const char* s, const char* suffix) {
  size_t ls, lf;
  if (s == NULL || suffix == NULL) return FALSE;
  ls = strlen(s);
  lf = strlen(suffix);
  if (ls < lf) return FALSE;
  return tk_str_ieq(s + ls - lf, suffix) ? TRUE : FALSE;
}

bool_t updater_asset_matches(const char* asset_name, const char* version, int32_t platform) {
  char expected[512];
  char needle[128];
  const char* suffix = updater_platform_suffix(platform);
  if (asset_name == NULL || version == NULL || version[0] == '\0') return FALSE;
  tk_snprintf(expected, sizeof(expected), "piGui-%s-%s", version, suffix);
  if (tk_str_ieq(asset_name, expected)) return TRUE;
  tk_snprintf(needle, sizeof(needle), "-%s-", version);
  if (!str_contains_ci(asset_name, needle)) return FALSE;
  if (platform == 0) {
    return (str_contains_ci(asset_name, "win-x64") && str_ends_ci(asset_name, ".zip")) ? TRUE
                                                                                    : FALSE;
  }
  if (platform == 1) {
    return (str_contains_ci(asset_name, "linux-x64") && str_ends_ci(asset_name, ".tar.gz"))
               ? TRUE
               : FALSE;
  }
  return (str_contains_ci(asset_name, "macos-") && str_ends_ci(asset_name, ".tar.gz")) ? TRUE
                                                                                     : FALSE;
}

/* ==================== 子进程 / 文件辅助 ==================== */

static bool_t updater_run_proc(char* const* argv, const char* log_path, int32_t timeout_ms,
                               int32_t* out_code) {
  tk_process_t* proc = tk_process_create();
  char* err = NULL;
  int64_t start;
  int32_t code = -1;
  if (proc == NULL) return FALSE;
  if (tk_process_start(proc, NULL, argv, NULL, log_path, &err) != RET_OK) {
    TKMEM_FREE(err);
    tk_process_destroy(proc);
    return FALSE;
  }
  start = now_ms();
  for (;;) {
    if (tk_process_wait_exit(proc, 100)) break;
    if (s_cancel || (timeout_ms >= 0 && now_ms() - start >= timeout_ms)) {
      tk_process_terminate(proc);
      tk_process_wait_exit(proc, 1000);
      break;
    }
  }
  tk_process_get_exit_code(proc, &code);
  if (out_code != NULL) *out_code = code;
  tk_process_destroy(proc);
  return TRUE;
}

static char* ps_single_quote(const char* s) {
  str_t out;
  const char* p;
  if (s == NULL) return xstrdup("");
  str_init(&out, 64);
  for (p = s; *p; p++) {
    if (*p == '\'') str_append(&out, "''");
    else str_append_char(&out, *p);
  }
  {
    char* ret = xstrdup(out.str == NULL ? "" : out.str);
    str_reset(&out);
    return ret;
  }
}

static const char* updater_package_exe_name(void) {
#ifdef _WIN32
  return "pigui.exe";
#else
  return "pigui";
#endif
}

static char* find_payload_dir_depth(const char* staging, const char* exe_name, int32_t depth) {
  char* probe = path_join(staging, exe_name);
  fs_dir_t* d;
  fs_item_t item;
  char* found = NULL;
  if (probe != NULL && path_exists(probe)) {
    TKMEM_FREE(probe);
    return xstrdup(staging);
  }
  TKMEM_FREE(probe);
  if (depth >= 2) return NULL;
  d = fs_open_dir(os_fs(), staging);
  if (d == NULL) return NULL;
  while (fs_dir_read(d, &item) == RET_OK) {
    char* child;
    if (!item.is_dir) continue;
    if (tk_str_eq(item.name, ".") || tk_str_eq(item.name, "..")) continue;
    child = path_join(staging, item.name);
    if (child != NULL) found = find_payload_dir_depth(child, exe_name, depth + 1);
    TKMEM_FREE(child);
    if (found != NULL) break;
  }
  fs_dir_close(d);
  return found;
}

static char* find_payload_dir(const char* staging, const char* exe_name) {
  return find_payload_dir_depth(staging, exe_name, 0);
}

/* 用户可能把 pigui.exe 改过名（如 piguiApp.exe）：升级包里仍叫 pigui.exe。
 * 优先按当前 exe 名找；找不到就按包内标准名找，并在解压目录里补一份当前 exe 名。 */
bool_t updater_prepare_payload_exe(const char* payload, const char* cur_exe, char** err_msg) {
  const char* pkg_exe = updater_package_exe_name();
  char* cur_path = path_join(payload, cur_exe);
  char* pkg_path = path_join(payload, pkg_exe);
  bool_t ok = TRUE;
  if (cur_path != NULL && path_exists(cur_path)) {
    /* 已是当前名字 */
  } else if (pkg_path != NULL && path_exists(pkg_path)) {
    size_t len = 0;
    char* data = read_file_all(pkg_path, &len);
    if (data == NULL || len == 0 || !write_file_all(cur_path, data, len)) {
      if (err_msg != NULL) *err_msg = xstrdup(TR("Failed to copy update executable."));
      ok = FALSE;
    }
    TKMEM_FREE(data);
  } else {
    ok = FALSE;
  }
  TKMEM_FREE(cur_path);
  TKMEM_FREE(pkg_path);
  return ok;
}

static bool_t updater_check_dir_writable(const char* dir) {
  char* probe = path_join(dir, ".pigui-update-write-test");
  bool_t ok;
  if (probe == NULL) return FALSE;
  ok = write_file_all(probe, "x", 1);
  fs_remove_file(os_fs(), probe);
  TKMEM_FREE(probe);
  return ok;
}

/* ==================== 后台 worker ==================== */

static bool_t worker_fetch_release_json(const char* curl, const char* api_url, const char* updates_dir,
                                        char** out_text, char** err) {
  char* api_path = path_join(updates_dir, "latest.json");
  char* curl_log = path_join(updates_dir, "curl.log");
  int32_t code = -1;
  char* argv[] = {(char*)curl,
                  (char*)"-fsSL",
                  (char*)"--connect-timeout",
                  (char*)"10",
                  (char*)"--max-time",
                  (char*)"25",
                  (char*)"-H",
                  (char*)"User-Agent: piGui-updater",
                  (char*)"-H",
                  (char*)"Accept: application/vnd.github+json",
                  (char*)"-o",
                  api_path,
                  (char*)api_url,
                  NULL};
  bool_t ok = FALSE;
  if (out_text != NULL) *out_text = NULL;
  if (err != NULL) *err = NULL;
  fs_remove_file(os_fs(), api_path);
  if (updater_run_proc(argv, curl_log, 30000, &code)) {
    if (code == 0) {
      size_t len = 0;
      char* text = read_file_all(api_path, &len);
      if (text != NULL && len > 0) {
        if (out_text != NULL) *out_text = text;
        else TKMEM_FREE(text);
        ok = TRUE;
      } else {
        TKMEM_FREE(text);
        if (err != NULL) *err = xstrdup(TR("GitHub returned an empty release response."));
      }
    } else if (err != NULL) {
      *err = xstrdupf(TR("Failed to fetch GitHub release info (curl exit code %d)."), (int)code);
    }
  } else if (err != NULL) {
    *err = xstrdup(TR("Failed to start curl for update check."));
  }
  TKMEM_FREE(api_path);
  TKMEM_FREE(curl_log);
  return ok;
}

static bool_t worker_pick_asset(cJSON* root, const char* latest, char** out_name, char** out_url,
                                int64_t* out_size, char** err) {
  int32_t platform = updater_platform();
  const char* suffix = updater_platform_suffix(platform);
  char exact[512];
  cJSON* assets;
  cJSON* it;
  const char* picked_name = NULL;
  const char* picked_url = NULL;
  double picked_size = 0;
  if (out_name != NULL) *out_name = NULL;
  if (out_url != NULL) *out_url = NULL;
  if (err != NULL) *err = NULL;
  tk_snprintf(exact, sizeof(exact), "piGui-%s-%s", latest, suffix);
  assets = cJSON_GetObjectItemCaseSensitive(root, "assets");
  if (!cJSON_IsArray(assets)) {
    if (err != NULL) *err = xstrdup(TR("Release has no downloadable assets."));
    return FALSE;
  }
  cJSON_ArrayForEach(it, assets) {
    cJSON* vn;
    if (!cJSON_IsObject(it)) continue;
    vn = cJSON_GetObjectItemCaseSensitive(it, "name");
    if (cJSON_IsString(vn) && vn->valuestring != NULL && tk_str_ieq(vn->valuestring, exact)) {
      cJSON* vu = cJSON_GetObjectItemCaseSensitive(it, "browser_download_url");
      cJSON* vs = cJSON_GetObjectItemCaseSensitive(it, "size");
      picked_name = vn->valuestring;
      picked_url = cJSON_IsString(vu) ? vu->valuestring : NULL;
      picked_size = cJSON_IsNumber(vs) ? vs->valuedouble : 0;
      break;
    }
  }
  if (picked_name == NULL) {
    cJSON_ArrayForEach(it, assets) {
      cJSON* vn;
      if (!cJSON_IsObject(it)) continue;
      vn = cJSON_GetObjectItemCaseSensitive(it, "name");
      if (cJSON_IsString(vn) && updater_asset_matches(vn->valuestring, latest, platform)) {
        cJSON* vu = cJSON_GetObjectItemCaseSensitive(it, "browser_download_url");
        cJSON* vs = cJSON_GetObjectItemCaseSensitive(it, "size");
        picked_name = vn->valuestring;
        picked_url = cJSON_IsString(vu) ? vu->valuestring : NULL;
        picked_size = cJSON_IsNumber(vs) ? vs->valuedouble : 0;
        break;
      }
    }
  }
  if (picked_name == NULL || picked_url == NULL || picked_url[0] == '\0') {
    if (err != NULL) *err = xstrdup(TR("No update package found for this platform."));
    return FALSE;
  }
  if (strchr(picked_name, '/') != NULL || strchr(picked_name, '\\') != NULL ||
      strstr(picked_name, "..") != NULL) {
    if (err != NULL) *err = xstrdup(TR("Release asset name is invalid."));
    return FALSE;
  }
  if (out_name != NULL) *out_name = xstrdup(picked_name);
  if (out_url != NULL) *out_url = xstrdup(picked_url);
  if (out_size != NULL) *out_size = (int64_t)picked_size;
  return TRUE;
}

static bool_t worker_download(const char* curl, const char* url, const char* path, int64_t total,
                              char** err) {
  char* dl_log = path_join(s_updates_dir, "curl-download.log");
  tk_process_t* proc = tk_process_create();
  char* perr = NULL;
  int32_t code = -1;
  bool_t ok = FALSE;
  if (err != NULL) *err = NULL;
  if (proc == NULL) {
    TKMEM_FREE(dl_log);
    if (err != NULL) *err = xstrdup(TR("Out of memory."));
    return FALSE;
  }
  fs_remove_file(os_fs(), path);
  {
    char* argv[] = {(char*)curl,   (char*)"-fsSL", (char*)"--connect-timeout", (char*)"10",
                    (char*)"--max-time", (char*)"900", (char*)"-o", (char*)path,
                    (char*)url,     NULL};
    if (tk_process_start(proc, NULL, argv, NULL, dl_log, &perr) != RET_OK) {
      if (err != NULL) *err = xstrdupf(TR("Failed to start download: %s"), perr == NULL ? "?" : perr);
      TKMEM_FREE(perr);
      tk_process_destroy(proc);
      TKMEM_FREE(dl_log);
      return FALSE;
    }
  }
  while (tk_process_is_alive(proc)) {
    fs_stat_info_t st;
    if (fs_stat(os_fs(), path, &st) == RET_OK && st.is_reg_file) {
      updater_set_download_progress((int64_t)st.size, total);
    }
    if (s_cancel) {
      tk_process_terminate(proc);
      break;
    }
    sleep_ms(120);
  }
  tk_process_wait_exit(proc, 1000);
  tk_process_get_exit_code(proc, &code);
  tk_process_destroy(proc);
  if (s_cancel) {
    if (err != NULL) *err = xstrdup(TR("Update cancelled."));
    TKMEM_FREE(dl_log);
    return FALSE;
  }
  if (code == 0) {
    fs_stat_info_t st;
    if (fs_stat(os_fs(), path, &st) == RET_OK && st.size > 0) {
      ok = TRUE;
    } else if (err != NULL) {
      *err = xstrdup(TR("Downloaded update package is empty."));
    }
  } else if (err != NULL) {
    *err = xstrdupf(TR("Failed to download update package (curl exit code %d)."), (int)code);
  }
  TKMEM_FREE(dl_log);
  return ok;
}

static bool_t worker_extract(const char* archive, const char* staging, char** err) {
  char* log_path = path_join(s_updates_dir, "extract.log");
  int32_t code = -1;
  bool_t ok = FALSE;
  if (err != NULL) *err = NULL;
  fs_remove_dir_r(os_fs(), staging);
  path_ensure_dir(staging);
#ifdef _WIN32
  {
    char* ps = platform_find_in_path("pwsh");
    char* zq;
    char* sq;
    char* cmd;
    if (ps == NULL) ps = platform_find_in_path("powershell");
    if (ps == NULL) ps = xstrdup("powershell");
    zq = ps_single_quote(archive);
    sq = ps_single_quote(staging);
    cmd = xstrdupf("Expand-Archive -LiteralPath '%s' -DestinationPath '%s' -Force", zq, sq);
    {
      char* argv[] = {ps, "-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", cmd, NULL};
      ok = updater_run_proc(argv, log_path, 120000, &code);
    }
    if (!ok || code != 0) {
      ok = FALSE;
      if (err != NULL) *err = xstrdup(TR("Failed to extract update package."));
    } else {
      ok = TRUE;
    }
    TKMEM_FREE(cmd);
    TKMEM_FREE(zq);
    TKMEM_FREE(sq);
    TKMEM_FREE(ps);
  }
#else
  {
    char* tar = platform_find_in_path("tar");
    if (tar == NULL) tar = xstrdup("tar");
    {
      char* argv[] = {tar, "-xzf", (char*)archive, "-C", (char*)staging, NULL};
      ok = updater_run_proc(argv, log_path, 120000, &code);
    }
    if (!ok || code != 0) {
      ok = FALSE;
      if (err != NULL) *err = xstrdup(TR("Failed to extract update package."));
    } else {
      ok = TRUE;
    }
    TKMEM_FREE(tar);
  }
#endif
  TKMEM_FREE(log_path);
  return ok;
}

/* 只负责把错误写进状态；err 由 worker 末尾统一释放（这里不能 free，否则 double free 崩溃） */
static void worker_error_cleanup(const char* err) {
  if (s_cancel) {
    updater_set_state(UPDATER_IDLE);
  } else {
    updater_set_error("%s", err == NULL ? TR("Unknown error.") : err);
  }
}

static bool_t worker_fetch_redirect_version(const char* curl, const char* updates_dir,
                                             char* out_version, size_t cap, char** err) {
  char* headers = path_join(updates_dir, "latest-headers.txt");
  char* body = path_join(updates_dir, "latest-body.txt");
  char* log_path = path_join(updates_dir, "curl-redirect.log");
  char* htext = NULL;
  int32_t code = -1;
  bool_t ok = FALSE;
  if (err != NULL) *err = NULL;
  if (out_version != NULL && cap > 0) out_version[0] = '\0';
  if (headers == NULL || body == NULL) goto done;
  fs_remove_file(os_fs(), headers);
  {
    char* argv[] = {(char*)curl,
                    (char*)"-fsSI",
                    (char*)"-L",
                    (char*)"--connect-timeout",
                    (char*)"10",
                    (char*)"--max-time",
                    (char*)"20",
                    (char*)"-H",
                    (char*)"User-Agent: piGui-updater",
                    (char*)"-D",
                    headers,
                    (char*)"-o",
                    body,
                    (char*)"https://github.com/MasterLivens/PiAwtkUI/releases/latest",
                    NULL};
    if (!updater_run_proc(argv, log_path, 30000, &code) || code != 0) {
      if (err != NULL) {
        *err = xstrdupf(TR("Failed to fetch GitHub release info (curl exit code %d)."),
                        (int)code);
      }
      goto done;
    }
  }
  htext = read_file_all(headers, NULL);
  if (htext != NULL) {
    const char* p = htext;
    const char* last = NULL;
    while ((p = strstr(p, "/releases/tag/")) != NULL) {
      last = p + strlen("/releases/tag/");
      p = last;
    }
    if (last != NULL) {
      char tag[64];
      size_t n = 0;
      while (last[n] != '\0' && last[n] != '\r' && last[n] != '\n' && last[n] != ' ' &&
             last[n] != '\t' && last[n] != '?' && last[n] != '#' && n + 1 < sizeof(tag)) {
        tag[n] = last[n];
        n++;
      }
      tag[n] = '\0';
      if (tag[0] == 'v' || tag[0] == 'V') memmove(tag, tag + 1, strlen(tag));
      if (tag[0] != '\0' && out_version != NULL && cap > 0) {
        tk_strncpy(out_version, tag, cap - 1);
        ok = TRUE;
      }
    }
  }
  if (!ok && err != NULL) *err = xstrdup(TR("Failed to fetch GitHub release info."));
done:
  TKMEM_FREE(htext);
  TKMEM_FREE(headers);
  TKMEM_FREE(body);
  TKMEM_FREE(log_path);
  return ok;
}

static void* updater_worker(void* args) {
  char* state_dir = NULL;
  char* updates_dir = NULL;
  char* curl = NULL;
  char* api_url = NULL;
  char* text = NULL;
  char* err = NULL;
  char* asset_name = NULL;
  char* asset_url = NULL;
  char* dl_path = NULL;
  char* staging = NULL;
  char* payload = NULL;
  char* env_api = NULL;
  cJSON* root = NULL;
  bool_t ok = FALSE;
  bool_t fallback = FALSE;
  char latest[64];
  (void)args;
  latest[0] = '\0';
  state_dir = app_state_dir();
  updates_dir = path_join(state_dir, "updates");
  if (updates_dir == NULL) {
    updater_set_error("%s", TR("Cannot determine application data folder."));
    goto done;
  }
  path_ensure_dir(updates_dir);
  tk_strncpy(s_updates_dir, updates_dir, sizeof(s_updates_dir) - 1);
  curl = platform_find_in_path("curl");
  if (curl == NULL) {
    err = xstrdup(TR("curl is required for upgrades but was not found."));
    worker_error_cleanup(err);
    goto done;
  }
  env_api = platform_get_env("PIGUI_UPDATE_API_URL");
  if (env_api != NULL && env_api[0] != '\0') {
    api_url = xstrdup(env_api);
  } else {
    api_url = xstrdup(UPDATER_DEFAULT_API);
  }
  if (!worker_fetch_release_json(curl, api_url, updates_dir, &text, &err)) {
    if (env_api != NULL && env_api[0] != '\0') {
      worker_error_cleanup(err);
      goto done;
    }
    /* api.github.com 可能被限流/连不上：回退到 github.com/releases/latest 的重定向拿版本号 */
    TKMEM_FREE(err);
    err = NULL;
    app_logf("步骤：GitHub API 获取失败，尝试 releases/latest 跳转兜底");
    if (!worker_fetch_redirect_version(curl, updates_dir, latest, sizeof(latest), &err)) {
      worker_error_cleanup(err);
      goto done;
    }
    fallback = TRUE;
  } else {
    root = cJSON_Parse(text);
    if (root == NULL) {
      err = xstrdup(TR("GitHub returned invalid release JSON."));
      worker_error_cleanup(err);
      goto done;
    }
    {
      cJSON* vt = cJSON_GetObjectItemCaseSensitive(root, "tag_name");
      const char* tag = cJSON_IsString(vt) ? vt->valuestring : NULL;
      if (tag == NULL || tag[0] == '\0') {
        err = xstrdup(TR("Release has no version tag."));
        worker_error_cleanup(err);
        goto done;
      }
      while (*tag == ' ' || *tag == '\t' || *tag == 'v' || *tag == 'V') tag++;
      tk_strncpy(latest, tag, sizeof(latest) - 1);
    }
  }
  updater_lock();
  tk_strncpy(s_status.latest_version, latest, sizeof(s_status.latest_version) - 1);
  s_status.has_update = FALSE;
  updater_unlock();
  if (updater_compare_versions(latest, PIGUI_VERSION) <= 0) {
    updater_lock();
    s_status.state = UPDATER_UP_TO_DATE;
    s_status.progress = 0;
    s_status.message[0] = '\0';
    updater_unlock();
    goto done;
  }
  {
    int64_t asset_size = 0;
    if (fallback) {
      char exact[512];
      tk_snprintf(exact, sizeof(exact), "piGui-%s-%s", latest,
                  updater_platform_suffix(updater_platform()));
      asset_name = xstrdup(exact);
      asset_url = xstrdupf(
          "https://github.com/MasterLivens/PiAwtkUI/releases/download/v%s/%s", latest, exact);
      asset_size = 0;
    } else if (!worker_pick_asset(root, latest, &asset_name, &asset_url, &asset_size, &err)) {
      worker_error_cleanup(err);
      goto done;
    }
    updater_lock();
    s_status.has_update = TRUE;
    s_status.state = UPDATER_DOWNLOADING;
    s_status.progress = (asset_size > 0) ? 0 : -1;
    s_status.downloaded = 0;
    s_status.total_size = asset_size;
    s_status.message[0] = '\0';
    tk_strncpy(s_status.asset_name, asset_name, sizeof(s_status.asset_name) - 1);
    updater_unlock();
  }
  dl_path = path_join(updates_dir, asset_name);
  updater_lock();
  tk_strncpy(s_status.download_path, dl_path == NULL ? "" : dl_path,
             sizeof(s_status.download_path) - 1);
  updater_unlock();
  if (!worker_download(curl, asset_url, dl_path, s_status.total_size, &err)) {
    worker_error_cleanup(err);
    goto done;
  }
  updater_lock();
  s_status.downloaded = s_status.total_size;
  if (s_status.total_size <= 0) {
    fs_stat_info_t st;
    if (fs_stat(os_fs(), dl_path, &st) == RET_OK) s_status.downloaded = (int64_t)st.size;
  }
  s_status.progress = 100;
  s_status.state = UPDATER_PREPARING;
  updater_unlock();

  staging = path_join(updates_dir, "staging");
  if (staging == NULL) {
    err = xstrdup(TR("Out of memory."));
    worker_error_cleanup(err);
    goto done;
  }
  if (!worker_extract(dl_path, staging, &err)) {
    worker_error_cleanup(err);
    goto done;
  }
  {
    char exe_path[MAX_PATH + 1] = {0};
    const char* base;
    char* slash;
    if (path_exe(exe_path) != RET_OK) {
      err = xstrdup(TR("Cannot locate current executable."));
      worker_error_cleanup(err);
      goto done;
    }
    base = strrchr(exe_path, '/');
    slash = strrchr(exe_path, '\\');
    if (slash != NULL && (base == NULL || slash > base)) base = slash;
    base = base == NULL ? exe_path : base + 1;
    tk_strncpy(s_exe_name, base, sizeof(s_exe_name) - 1);
    {
      char* install = path_parent(exe_path);
      if (install == NULL) {
        err = xstrdup(TR("Cannot locate install folder."));
        worker_error_cleanup(err);
        goto done;
      }
      tk_strncpy(s_install_dir, install, sizeof(s_install_dir) - 1);
      TKMEM_FREE(install);
    }
  }
  payload = find_payload_dir(staging, s_exe_name);
  if (payload == NULL) payload = find_payload_dir(staging, updater_package_exe_name());
  if (payload == NULL) {
    err = xstrdup(TR("Update package does not contain piGui."));
    worker_error_cleanup(err);
    goto done;
  }
  if (!updater_prepare_payload_exe(payload, s_exe_name, &err)) {
    if (err == NULL) err = xstrdup(TR("Update package does not contain piGui."));
    worker_error_cleanup(err);
    goto done;
  }
  if (!updater_check_dir_writable(s_install_dir)) {
    char msg[512];
    tk_snprintf(msg, sizeof(msg), TR("Install folder is not writable: %s"), s_install_dir);
    err = xstrdup(msg);
    worker_error_cleanup(err);
    goto done;
  }
  tk_strncpy(s_payload_dir, payload, sizeof(s_payload_dir) - 1);
  updater_lock();
  s_status.state = UPDATER_READY;
  s_status.progress = 0;
  s_status.message[0] = '\0';
  s_status.has_update = TRUE;
  updater_unlock();
  app_logf("步骤：升级包已准备：%s -> %s", payload, s_install_dir);
  ok = TRUE;

done:
  if (!ok && s_status.state != UPDATER_ERROR && s_status.state != UPDATER_UP_TO_DATE &&
      s_status.state != UPDATER_IDLE && !s_cancel) {
    updater_set_error("%s", TR("Update failed."));
  }
  cJSON_Delete(root);
  TKMEM_FREE(payload);
  TKMEM_FREE(staging);
  TKMEM_FREE(dl_path);
  TKMEM_FREE(asset_url);
  TKMEM_FREE(asset_name);
  TKMEM_FREE(err);
  TKMEM_FREE(text);
  TKMEM_FREE(env_api);
  TKMEM_FREE(api_url);
  TKMEM_FREE(curl);
  TKMEM_FREE(updates_dir);
  TKMEM_FREE(state_dir);
  return NULL;
}

/* ==================== 对外接口 ==================== */

void updater_init(void) {
  if (s_inited) return;
  s_lock = tk_mutex_create();
  memset(&s_status, 0, sizeof(s_status));
  s_status.state = UPDATER_IDLE;
  s_status.progress = 0;
  tk_strncpy(s_status.current_version, PIGUI_VERSION, sizeof(s_status.current_version) - 1);
  s_cancel = FALSE;
  s_payload_dir[0] = '\0';
  s_install_dir[0] = '\0';
  s_exe_name[0] = '\0';
  s_updates_dir[0] = '\0';
  s_inited = TRUE;
}

void updater_shutdown(void) {
  if (!s_inited) return;
  s_cancel = TRUE;
  if (s_thread != NULL) {
    tk_thread_join(s_thread);
    tk_thread_destroy(s_thread);
    s_thread = NULL;
  }
  if (s_lock != NULL) {
    tk_mutex_destroy(s_lock);
    s_lock = NULL;
  }
  s_inited = FALSE;
}

void updater_get_status(updater_status_t* out) {
  if (out == NULL) return;
  memset(out, 0, sizeof(*out));
  if (!s_inited) {
    out->state = UPDATER_IDLE;
    tk_strncpy(out->current_version, PIGUI_VERSION, sizeof(out->current_version) - 1);
    return;
  }
  updater_lock();
  *out = s_status;
  updater_unlock();
}

bool_t updater_is_busy(void) {
  updater_state_t st;
  if (!s_inited) return FALSE;
  updater_lock();
  st = s_status.state;
  updater_unlock();
  return (st == UPDATER_CHECKING || st == UPDATER_DOWNLOADING || st == UPDATER_PREPARING ||
          st == UPDATER_APPLYING)
             ? TRUE
             : FALSE;
}

bool_t updater_start_check(void) {
  if (!s_inited) return FALSE;
  updater_lock();
  if (s_status.state == UPDATER_CHECKING || s_status.state == UPDATER_DOWNLOADING ||
      s_status.state == UPDATER_PREPARING || s_status.state == UPDATER_APPLYING) {
    updater_unlock();
    return FALSE;
  }
  s_status.state = UPDATER_CHECKING;
  s_status.has_update = FALSE;
  s_status.latest_version[0] = '\0';
  s_status.asset_name[0] = '\0';
  s_status.message[0] = '\0';
  s_status.progress = 0;
  s_status.downloaded = 0;
  s_status.total_size = 0;
  s_status.download_path[0] = '\0';
  updater_unlock();
  if (s_thread != NULL) {
    tk_thread_join(s_thread);
    tk_thread_destroy(s_thread);
    s_thread = NULL;
  }
  s_cancel = FALSE;
  s_payload_dir[0] = '\0';
  s_thread = tk_thread_create(updater_worker, NULL);
  if (s_thread == NULL) {
    updater_set_error("%s", TR("Failed to start update thread."));
    return FALSE;
  }
  tk_thread_set_name(s_thread, "updater");
  if (tk_thread_start(s_thread) != RET_OK) {
    tk_thread_destroy(s_thread);
    s_thread = NULL;
    updater_set_error("%s", TR("Failed to start update thread."));
    return FALSE;
  }
  return TRUE;
}

int32_t updater_count_other_instances(void) {
  char exe_path[MAX_PATH + 1] = {0};
  char* out_text = NULL;
  int32_t count = 0;
  if (path_exe(exe_path) != RET_OK) return 0;
#ifdef _WIN32
  {
    char* ps = platform_find_in_path("pwsh");
    char* qpath;
    char* cmd;
    char* argv[8];
    str_t out;
    int32_t code = -1;
    if (ps == NULL) ps = platform_find_in_path("powershell");
    if (ps == NULL) {
      TKMEM_FREE(ps);
      return 0;
    }
    qpath = ps_single_quote(exe_path);
    cmd = xstrdupf(
        "$p='%s';$n=[IO.Path]::GetFileNameWithoutExtension($p);"
        "@(Get-Process -Name $n -ErrorAction SilentlyContinue | Where-Object { $_.Path -ieq $p -and $_.Id -ne %d }).Count",
        qpath, (int)_getpid());
    TKMEM_FREE(qpath);
    argv[0] = ps;
    argv[1] = (char*)"-NoProfile";
    argv[2] = (char*)"-Command";
    argv[3] = cmd;
    argv[4] = NULL;
    str_init(&out, 32);
    if (tk_process_run(NULL, argv, NULL, 0, &out, 5000, &code) == RET_OK && code == 0 &&
        out.str != NULL) {
      count = atoi(out.str);
    }
    str_reset(&out);
    TKMEM_FREE(cmd);
    TKMEM_FREE(ps);
    return count > 0 ? count : 0;
  }
#else
  {
    char* argv[] = {(char*)"ps", (char*)"-axo", (char*)"pid=,args=", NULL};
    str_t out;
    int32_t code = -1;
    char* line;
    char* save = NULL;
    int32_t self = (int32_t)getpid();
    str_init(&out, 256);
    if (tk_process_run(NULL, argv, NULL, 0, &out, 5000, &code) != RET_OK || code != 0 ||
        out.str == NULL) {
      str_reset(&out);
      return 0;
    }
    for (line = strtok_r(out.str, "\n", &save); line != NULL;
         line = strtok_r(NULL, "\n", &save)) {
      int32_t pid;
      char* p = line;
      while (*p == ' ' || *p == '\t') p++;
      pid = atoi(p);
      if (pid <= 0 || pid == self) continue;
      if (strstr(line, exe_path) != NULL) count++;
    }
    str_reset(&out);
    return count;
  }
#endif
}

static bool_t updater_launch_apply_helper(void) {
  char* script_path = path_join(s_updates_dir, "apply-update.ps1");
#ifndef _WIN32
  char* sh_path = path_join(s_updates_dir, "apply-update.sh");
#endif
  char pidbuf[32];
  bool_t ok = FALSE;
  if (script_path == NULL) return FALSE;
#ifdef _WIN32
  {
    const char* ps_txt =
        "param([int]$ParentPid,[string]$Src,[string]$Dst,[string]$ExeName)\r\n"
        "$ErrorActionPreference = 'Stop'\r\n"
        "$log = Join-Path $PSScriptRoot 'apply.log'\r\n"
        "$exePath = Join-Path $Dst $ExeName\r\n"
        "$procName = [IO.Path]::GetFileNameWithoutExtension($ExeName)\r\n"
        "function Copy-Tree([string]$From,[string]$To) {\r\n"
        "  $item = Get-Item -LiteralPath $From -Force\r\n"
        "  if ($item.PSIsContainer) {\r\n"
        "    if (-not (Test-Path -LiteralPath $To)) { New-Item -ItemType Directory -Path $To -Force | Out-Null }\r\n"
        "    Get-ChildItem -LiteralPath $From -Force | ForEach-Object { Copy-Tree $_.FullName (Join-Path $To $_.Name) }\r\n"
        "  } else {\r\n"
        "    Copy-Item -LiteralPath $From -Destination $To -Force\r\n"
        "  }\r\n"
        "}\r\n"
        "try {\r\n"
        "  for ($i = 0; $i -lt 150; $i++) {\r\n"
        "    if (-not (Get-Process -Id $ParentPid -ErrorAction SilentlyContinue)) { break }\r\n"
        "    Start-Sleep -Milliseconds 200\r\n"
        "  }\r\n"
        "  Start-Sleep -Milliseconds 300\r\n"
        "  # 同一目录还有其他 piGui 实例时等它们退出（最多 20 秒），避免 exe/dll 仍被占用\r\n"
        "  for ($w = 0; $w -lt 100; $w++) {\r\n"
        "    $others = @(Get-Process -Name $procName -ErrorAction SilentlyContinue | Where-Object { $_.Path -ieq $exePath -and $_.Id -ne $PID })\r\n"
        "    if ($others.Count -eq 0) { break }\r\n"
        "    Start-Sleep -Milliseconds 200\r\n"
        "  }\r\n"
        "  $copied = $false\r\n"
        "  for ($i = 0; $i -lt 25; $i++) {\r\n"
        "    try {\r\n"
        "      Get-ChildItem -LiteralPath $Src -Force | Where-Object { $_.Name -ne $ExeName } | ForEach-Object { Copy-Tree $_.FullName (Join-Path $Dst $_.Name) }\r\n"
        "      Copy-Item -LiteralPath (Join-Path $Src $ExeName) -Destination $exePath -Force\r\n"
        "      $copied = $true\r\n"
        "      break\r\n"
        "    } catch {\r\n"
        "      if ($i -eq 24) { throw }\r\n"
        "      Start-Sleep -Milliseconds 350\r\n"
        "    }\r\n"
        "  }\r\n"
        "  if (-not $copied) { throw 'copy failed' }\r\n"
        "  Start-Process -FilePath $exePath -WorkingDirectory $Dst\r\n"
        "} catch {\r\n"
        "  $_ | Out-File -FilePath $log -Append -Encoding utf8\r\n"
        "  try { Start-Process -FilePath $exePath -WorkingDirectory $Dst } catch {}\r\n"
        "  try {\r\n"
        "    Add-Type -AssemblyName System.Windows.Forms -ErrorAction SilentlyContinue\r\n"
        "    [System.Windows.Forms.MessageBox]::Show(\"piGui upgrade failed. The old version was restarted.`nLog: $log\", \"piGui Upgrade\") | Out-Null\r\n"
        "  } catch {}\r\n"
        "  exit 1\r\n"
        "}\r\n";
    char* ps;
    char* argv[16];
    int32_t n = 0;
    tk_process_t* proc;
    char* err = NULL;
    char* helper_log = path_join(s_updates_dir, "apply-stderr.log");
    if (!write_file_all(script_path, ps_txt, strlen(ps_txt))) {
      TKMEM_FREE(script_path);
      return FALSE;
    }
    ps = platform_find_in_path("pwsh");
    if (ps == NULL) ps = platform_find_in_path("powershell");
    if (ps == NULL) ps = xstrdup("powershell");
    tk_snprintf(pidbuf, sizeof(pidbuf), "%d", (int)_getpid());
    argv[n++] = ps;
    argv[n++] = (char*)"-NoProfile";
    argv[n++] = (char*)"-ExecutionPolicy";
    argv[n++] = (char*)"Bypass";
    argv[n++] = (char*)"-File";
    argv[n++] = script_path;
    argv[n++] = (char*)"-ParentPid";
    argv[n++] = pidbuf;
    argv[n++] = (char*)"-Src";
    argv[n++] = s_payload_dir;
    argv[n++] = (char*)"-Dst";
    argv[n++] = s_install_dir;
    argv[n++] = (char*)"-ExeName";
    argv[n++] = s_exe_name;
    argv[n] = NULL;
    proc = tk_process_create();
    if (proc != NULL && tk_process_start(proc, NULL, argv, NULL, helper_log, &err) == RET_OK) {
      tk_process_detach(proc);
      ok = TRUE;
    } else {
      if (proc != NULL) tk_process_destroy(proc);
      TKMEM_FREE(err);
    }
    TKMEM_FREE(helper_log);
    TKMEM_FREE(ps);
    TKMEM_FREE(script_path);
  }
#else
  {
    const char* sh_txt =
        "#!/bin/sh\n"
        "PARENT=\"$1\"; SRC=\"$2\"; DST=\"$3\"; EXE=\"$4\"\n"
        "while kill -0 \"$PARENT\" 2>/dev/null; do sleep 0.2; done\n"
        "sleep 0.3\n"
        "i=0; copied=0\n"
        "while [ $i -lt 20 ]; do\n"
        "  ok=1\n"
        "  for f in \"$SRC\"/*; do\n"
        "    bn=$(basename \"$f\")\n"
        "    [ \"$bn\" = \"$EXE\" ] && continue\n"
        "    cp -R \"$f\" \"$DST\"/ 2>>\"$0.log\" || { ok=0; break; }\n"
        "  done\n"
        "  if [ $ok -eq 1 ]; then\n"
        "    if cp \"$SRC/$EXE\" \"$DST/$EXE\" 2>>\"$0.log\"; then copied=1; break; fi\n"
        "  fi\n"
        "  i=$((i+1))\n"
        "  sleep 0.35\n"
        "done\n"
        "if [ $copied -ne 1 ]; then\n"
        "  echo 'upgrade failed; restarting old version' >> \"$0.log\"\n"
        "  cd \"$DST\" && \"./$EXE\" >/dev/null 2>&1 </dev/null &\n"
        "  exit 1\n"
        "fi\n"
        "chmod +x \"$DST/$EXE\" 2>/dev/null\n"
        "cd \"$DST\" && \"./$EXE\" >/dev/null 2>&1 </dev/null &\n";
    char* argv[8];
    int32_t n = 0;
    tk_process_t* proc;
    char* err = NULL;
    char* helper_log = path_join(s_updates_dir, "apply-stderr.log");
    if (!write_file_all(sh_path, sh_txt, strlen(sh_txt))) {
      TKMEM_FREE(sh_path);
      TKMEM_FREE(script_path);
      return FALSE;
    }
    tk_snprintf(pidbuf, sizeof(pidbuf), "%d", (int)getpid());
    argv[n++] = (char*)"/bin/sh";
    argv[n++] = sh_path;
    argv[n++] = pidbuf;
    argv[n++] = s_payload_dir;
    argv[n++] = s_install_dir;
    argv[n++] = s_exe_name;
    argv[n] = NULL;
    proc = tk_process_create();
    if (proc != NULL && tk_process_start(proc, NULL, argv, NULL, helper_log, &err) == RET_OK) {
      tk_process_detach(proc);
      ok = TRUE;
    } else {
      if (proc != NULL) tk_process_destroy(proc);
      TKMEM_FREE(err);
    }
    TKMEM_FREE(helper_log);
    TKMEM_FREE(sh_path);
    TKMEM_FREE(script_path);
  }
#endif
  return ok;
}

bool_t updater_start_apply(void) {
  bool_t ok;
  if (!s_inited) return FALSE;
  updater_lock();
  if (s_status.state != UPDATER_READY || s_payload_dir[0] == '\0' || s_install_dir[0] == '\0' ||
      s_exe_name[0] == '\0' || s_updates_dir[0] == '\0') {
    updater_unlock();
    return FALSE;
  }
  s_status.state = UPDATER_APPLYING;
  updater_unlock();
  ok = updater_launch_apply_helper();
  if (!ok) {
    updater_set_error("%s", TR("Failed to launch upgrade helper."));
  }
  return ok;
}

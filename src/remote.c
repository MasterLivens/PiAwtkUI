/**
 * \file remote.c
 * \brief 跨机器与本机 Hub 会话：基于 AWTK tk_websocket_t 的 PIGUI2 加密层、Session Hub 协议与 hosts.json。
 */
#include "remote.h"
#include "imgview.h"
#include "util.h"
#include "app_log.h"
#include <cJSON.h>
#include "tkc/log.h"
#include "tkc/crypto.h"
#include "tkc/mutex.h"
#include "tkc/websocket.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef PIGUI_WEB_CLIENT
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET rsock_t;
#define RSOCK_INVALID INVALID_SOCKET
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
typedef int rsock_t;
#define RSOCK_INVALID (-1)
#endif
#endif /* PIGUI_WEB_CLIENT */

#define REMOTE_CONNECT_TIMEOUT_MS 3000
#define REMOTE_LINE_TIMEOUT_MS 8000
#define REMOTE_SECURE_MAX_FRAME (16u * 1024u * 1024u)
#define REMOTE_SECURE_CHUNK_SIZE (4u * 1024u * 1024u)

struct _remote_conn_t {
  tk_websocket_t* ws;
  tk_mutex_t* send_lock;
  /* 解密后的明文行缓冲 */
  char* plain_buf;
  size_t plain_len;
  size_t plain_cap;
  /* Hub 解包后供上层 pi.c 消费的输出缓冲 */
  char* out_buf;
  size_t out_len;
  size_t out_cap;
  bool_t closed;
  bool_t secure;
  bool_t hub_mode;
  uint8_t send_key[32];
  uint8_t recv_key[32];
  uint64_t send_seq;
  uint64_t recv_seq;
  char client_id[64];
  int64_t hub_seq;
  bool_t need_resync;
};

/* ==================== hosts.json ==================== */

static remote_host_t* s_hosts = NULL;
static int32_t s_hosts_n = 0;
static bool_t s_hosts_loaded = FALSE;

static void host_free(remote_host_t* h) {
  if (h == NULL) return;
  TKMEM_FREE(h->name);
  TKMEM_FREE(h->host);
  TKMEM_FREE(h->token);
  memset(h, 0, sizeof(*h));
}

static char* remote_hosts_config_path(void) {
#ifdef PIGUI_WEB_CLIENT
  return NULL;
#else
  char* env = platform_get_env("PIGUI_REMOTE_HOSTS");
  char* base = NULL;
  char* path = NULL;
  if (env != NULL && env[0] != '\0') return env;
  TKMEM_FREE(env);
  base = app_state_dir();
  if (base != NULL) {
    path = path_join(base, "hosts.json");
    TKMEM_FREE(base);
  }
  return path;
#endif
}

void remote_hosts_reload(void) {
  int32_t i;
  for (i = 0; i < s_hosts_n; i++) host_free(&s_hosts[i]);
  TKMEM_FREE(s_hosts);
  s_hosts = NULL;
  s_hosts_n = 0;
  s_hosts_loaded = TRUE;
  {
    char* path = remote_hosts_config_path();
    char* text = NULL;
    cJSON* root = NULL;
    cJSON* arr = NULL;
    if (path != NULL) text = read_file_all(path, NULL);
    TKMEM_FREE(path);
    if (text == NULL) return;
    root = cJSON_Parse(text);
    TKMEM_FREE(text);
    if (root == NULL) return;
    arr = cJSON_IsArray(root) ? root : cJSON_GetObjectItemCaseSensitive(root, "hosts");
    if (cJSON_IsArray(arr)) {
      cJSON* it = NULL;
      int32_t n = cJSON_GetArraySize(arr);
      s_hosts = (remote_host_t*)TKMEM_ZALLOCN(remote_host_t, n > 0 ? n : 1);
      cJSON_ArrayForEach(it, arr) {
        cJSON* v;
        const char* host;
        if (s_hosts == NULL) break;
        if (!cJSON_IsObject(it)) continue;
        v = cJSON_GetObjectItemCaseSensitive(it, "host");
        host = cJSON_IsString(v) ? v->valuestring : NULL;
        if (host == NULL || host[0] == '\0') continue;
        {
          remote_host_t* h = &s_hosts[s_hosts_n];
          const char* name;
          double port;
          v = cJSON_GetObjectItemCaseSensitive(it, "name");
          name = cJSON_IsString(v) ? v->valuestring : NULL;
          h->name = xstrdup((name != NULL && name[0] != '\0') ? name : host);
          h->host = xstrdup(host);
          v = cJSON_GetObjectItemCaseSensitive(it, "port");
          port = cJSON_IsNumber(v) ? v->valuedouble : REMOTE_DEFAULT_PORT;
          h->port = (int32_t)port > 0 ? (int32_t)port : REMOTE_DEFAULT_PORT;
          v = cJSON_GetObjectItemCaseSensitive(it, "token");
          h->token = cJSON_IsString(v) ? xstrdup(v->valuestring) : NULL;
          s_hosts_n++;
        }
      }
    }
    cJSON_Delete(root);
  }
}

static void remote_hosts_ensure(void) {
  if (!s_hosts_loaded) remote_hosts_reload();
}

void remote_global_init(void) {
  tk_websocket_global_init();
  remote_hosts_reload();
}

void remote_global_shutdown(void) {
  int32_t i;
  for (i = 0; i < s_hosts_n; i++) host_free(&s_hosts[i]);
  TKMEM_FREE(s_hosts);
  s_hosts = NULL;
  s_hosts_n = 0;
  s_hosts_loaded = FALSE;
  tk_websocket_global_deinit();
}

int32_t remote_hosts_count(void) {
  remote_hosts_ensure();
  return s_hosts_n;
}

const remote_host_t* remote_host_at(int32_t i) {
  remote_hosts_ensure();
  if (i < 0 || i >= s_hosts_n) return NULL;
  return &s_hosts[i];
}

const remote_host_t* remote_host_find(const char* name) {
  int32_t i;
  if (name == NULL || name[0] == '\0') return NULL;
  remote_hosts_ensure();
  for (i = 0; i < s_hosts_n; i++) {
    if (tk_str_eq(s_hosts[i].name, name)) return &s_hosts[i];
  }
  return NULL;
}

/* ==================== 连接与缓冲辅助 ==================== */

/* host 字段允许写成 user@host（给 SSH 启动服务用）；WebSocket 连接用 @ 后面的地址 */
static const char* host_net_addr(const char* host) {
  const char* at = host == NULL ? NULL : strrchr(host, '@');
  return (at != NULL && at[1] != '\0') ? at + 1 : host;
}

static bool_t buf_append_ch(char** buf, size_t* len, size_t* cap, const char* data, size_t n) {
  if (n == 0) return TRUE;
  if (*len + n > *cap) {
    size_t ncap = (*cap == 0) ? 4096u : *cap;
    char* nb;
    while (ncap < *len + n) ncap *= 2u;
    nb = (char*)TKMEM_REALLOC(*buf, ncap);
    if (nb == NULL) return FALSE;
    *buf = nb;
    *cap = ncap;
  }
  memcpy(*buf + *len, data, n);
  *len += n;
  return TRUE;
}

static remote_conn_t* conn_create(tk_websocket_t* ws) {
  remote_conn_t* c = TKMEM_ZALLOC(remote_conn_t);
  if (c == NULL) {
    tk_websocket_close(ws);
    return NULL;
  }
  c->ws = ws;
  c->send_lock = tk_mutex_create();
  if (c->send_lock == NULL) {
    tk_websocket_close(ws);
    TKMEM_FREE(c);
    return NULL;
  }
  return c;
}

/* ==================== PIGUI2 AES-256-GCM 安全层（运行在 tk_websocket_t 之上） ==================== */

static void conn_seq_nonce(uint64_t seq, uint8_t nonce[12]) {
  int32_t i;
  memset(nonce, 0, 4);
  for (i = 0; i < 8; i++) {
    nonce[4 + i] = (uint8_t)((seq >> (56 - 8 * i)) & 0xFFu);
  }
}

static bool_t conn_send_secure_chunk_unlocked(remote_conn_t* c, const uint8_t* plain,
                                              uint32_t plen) {
  uint32_t clen;
  uint8_t hdr[4];
  uint8_t nonce[12];
  uint8_t tag[16];
  uint8_t* frame;
  ret_t r;
  if (plen > REMOTE_SECURE_MAX_FRAME - 16u) return FALSE;
  clen = plen + 16u;
  hdr[0] = (uint8_t)(clen >> 24);
  hdr[1] = (uint8_t)(clen >> 16);
  hdr[2] = (uint8_t)(clen >> 8);
  hdr[3] = (uint8_t)(clen & 0xFFu);
  frame = (uint8_t*)TKMEM_ALLOC(4u + clen);
  if (frame == NULL) return FALSE;
  memcpy(frame, hdr, 4);
  conn_seq_nonce(c->send_seq++, nonce);
  if (tk_crypto_aes_gcm_encrypt(c->send_key, nonce, hdr, 4, plain, plen, frame + 4, tag) !=
      RET_OK) {
    TKMEM_FREE(frame);
    return FALSE;
  }
  memcpy(frame + 4 + plen, tag, 16);
  r = tk_websocket_send_binary(c->ws, frame, 4u + clen);
  TKMEM_FREE(frame);
  return r == RET_OK ? TRUE : FALSE;
}

static bool_t conn_send_secure(remote_conn_t* c, const uint8_t* plain, size_t plen) {
  bool_t ok = TRUE;
  if (c == NULL || !c->secure || c->closed || c->ws == NULL || c->send_lock == NULL) return FALSE;
  tk_mutex_lock(c->send_lock);
  if (plen <= (size_t)(REMOTE_SECURE_MAX_FRAME - 16u)) {
    ok = conn_send_secure_chunk_unlocked(c, plain, (uint32_t)plen);
  } else {
    size_t off = 0;
    while (off < plen) {
      size_t n = plen - off;
      if (n > REMOTE_SECURE_CHUNK_SIZE) n = REMOTE_SECURE_CHUNK_SIZE;
      if (!conn_send_secure_chunk_unlocked(c, plain + off, (uint32_t)n)) {
        ok = FALSE;
        break;
      }
      off += n;
    }
  }
  tk_mutex_unlock(c->send_lock);
  return ok;
}

static bool_t conn_recv_secure_frame(remote_conn_t* c, int32_t timeout_ms, char** err_msg) {
  uint8_t opcode = 0;
  uint8_t* msg = NULL;
  uint32_t mlen = 0;
  uint32_t clen, plen;
  uint8_t* plain = NULL;
  uint8_t nonce[12];
  bool_t ok = FALSE;
  ret_t r = tk_websocket_recv(c->ws, timeout_ms, &opcode, &msg, &mlen, err_msg);
  if (r != RET_OK) {
    if (r == RET_EOS || tk_websocket_is_closed(c->ws)) c->closed = TRUE;
    return FALSE;
  }
  if (opcode != TK_WS_OP_BINARY) {
    TKMEM_FREE(msg);
    if (err_msg != NULL) *err_msg = xstrdup("握手后收到非加密明文帧");
    c->closed = TRUE;
    return FALSE;
  }
  if (mlen < 4u) {
    TKMEM_FREE(msg);
    if (err_msg != NULL) *err_msg = xstrdup("远程加密帧过短");
    c->closed = TRUE;
    return FALSE;
  }
  clen = ((uint32_t)msg[0] << 24) | ((uint32_t)msg[1] << 16) | ((uint32_t)msg[2] << 8) | msg[3];
  if (clen < 16u || clen > REMOTE_SECURE_MAX_FRAME || mlen != 4u + clen) {
    TKMEM_FREE(msg);
    if (err_msg != NULL) *err_msg = xstrdup("远程加密帧长度非法");
    c->closed = TRUE;
    return FALSE;
  }
  plen = clen - 16u;
  plain = (uint8_t*)TKMEM_ALLOC(plen > 0 ? plen : 1u);
  if (plain == NULL) {
    TKMEM_FREE(msg);
    if (err_msg != NULL) *err_msg = xstrdup("内存不足");
    return FALSE;
  }
  conn_seq_nonce(c->recv_seq++, nonce);
  if (tk_crypto_aes_gcm_decrypt(c->recv_key, nonce, msg, 4, msg + 4, plen, msg + 4 + plen, plain) !=
      RET_OK) {
    if (err_msg != NULL) *err_msg = xstrdup("远程数据校验失败（加密密钥不一致或数据被篡改）");
    TKMEM_FREE(plain);
    TKMEM_FREE(msg);
    c->closed = TRUE;
    return FALSE;
  }
  ok = buf_append_ch(&(c->plain_buf), &(c->plain_len), &(c->plain_cap), (const char*)plain, plen);
  TKMEM_FREE(plain);
  TKMEM_FREE(msg);
  return ok;
}

static char* conn_pop_plain_line(remote_conn_t* c) {
  size_t i;
  for (i = 0; i < c->plain_len; i++) {
    if (c->plain_buf[i] == '\n') {
      size_t l = i;
      char* line;
      size_t rest;
      if (l > 0 && c->plain_buf[l - 1] == '\r') l--;
      line = xstrndup(c->plain_buf, l);
      rest = c->plain_len - (i + 1);
      if (rest > 0) memmove(c->plain_buf, c->plain_buf + i + 1, rest);
      c->plain_len = rest;
      return line;
    }
  }
  return NULL;
}

static char* conn_read_plain_line(remote_conn_t* c, int32_t timeout_ms, char** err_msg) {
  if (err_msg != NULL) *err_msg = NULL;
  for (;;) {
    char* line = conn_pop_plain_line(c);
    if (line != NULL) return line;
    if (!conn_recv_secure_frame(c, timeout_ms, err_msg)) return NULL;
  }
}

/* ==================== Hub 消息封装与解包 ==================== */

char* remote_hub_wrap_input(const char* client_id, const char* pi_json_line) {
  cJSON* payload;
  cJSON* root;
  char* printed;
  char* out;
  if (pi_json_line == NULL) return NULL;
  payload = cJSON_Parse(pi_json_line);
  if (payload == NULL) return NULL;
  root = cJSON_CreateObject();
  if (root == NULL) {
    cJSON_Delete(payload);
    return NULL;
  }
  cJSON_AddStringToObject(root, "type", "__hub");
  cJSON_AddStringToObject(root, "op", "input");
  if (client_id != NULL && client_id[0] != '\0') {
    cJSON_AddStringToObject(root, "clientId", client_id);
  }
  cJSON_AddItemToObject(root, "payload", payload);
  printed = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  if (printed == NULL) return NULL;
  out = xstrdup(printed);
  cJSON_free(printed);
  return out;
}

bool_t remote_hub_unwrap_line(const char* hub_json_line, int64_t* io_seq, bool_t* out_need_resync,
                              char** out_pi_json) {
  cJSON* root;
  cJSON* tv;
  cJSON* opv;
  const char* op;
  if (out_need_resync != NULL) *out_need_resync = FALSE;
  if (out_pi_json != NULL) *out_pi_json = NULL;
  if (hub_json_line == NULL || hub_json_line[0] == '\0') return FALSE;
  root = cJSON_Parse(hub_json_line);
  if (root == NULL) return FALSE;
  tv = cJSON_GetObjectItemCaseSensitive(root, "type");
  if (!cJSON_IsString(tv) || !tk_str_eq(tv->valuestring, "__hub")) {
    cJSON_Delete(root);
    return FALSE;
  }
  opv = cJSON_GetObjectItemCaseSensitive(root, "op");
  op = cJSON_IsString(opv) ? opv->valuestring : NULL;
  if (op == NULL) {
    cJSON_Delete(root);
    return TRUE;
  }
  if (tk_str_eq(op, "event")) {
    cJSON* sv = cJSON_GetObjectItemCaseSensitive(root, "seq");
    cJSON* ev = cJSON_GetObjectItemCaseSensitive(root, "event");
    if (io_seq != NULL && cJSON_IsNumber(sv)) *io_seq = (int64_t)sv->valuedouble;
    if (ev != NULL && out_pi_json != NULL) {
      char* printed = cJSON_PrintUnformatted(ev);
      if (printed != NULL) {
        *out_pi_json = xstrdup(printed);
        cJSON_free(printed);
      }
    }
  } else if (tk_str_eq(op, "reply")) {
    cJSON* pv = cJSON_GetObjectItemCaseSensitive(root, "payload");
    if (pv != NULL && out_pi_json != NULL) {
      char* printed = cJSON_PrintUnformatted(pv);
      if (printed != NULL) {
        *out_pi_json = xstrdup(printed);
        cJSON_free(printed);
      }
    }
  } else if (tk_str_eq(op, "hello")) {
    cJSON* sv = cJSON_GetObjectItemCaseSensitive(root, "seq");
    cJSON* rv = cJSON_GetObjectItemCaseSensitive(root, "needResync");
    if (io_seq != NULL && cJSON_IsNumber(sv)) *io_seq = (int64_t)sv->valuedouble;
    if (cJSON_IsTrue(rv)) {
      if (out_need_resync != NULL) *out_need_resync = TRUE;
      if (out_pi_json != NULL) *out_pi_json = xstrdup("{\"type\":\"__hub_resync\"}");
    }
  } else if (tk_str_eq(op, "approval_request")) {
    cJSON* ap = cJSON_GetObjectItemCaseSensitive(root, "approval");
    if (ap != NULL && out_pi_json != NULL) {
      cJSON* ev = cJSON_CreateObject();
      cJSON* idv = cJSON_GetObjectItemCaseSensitive(ap, "approvalId");
      cJSON* pathv = cJSON_GetObjectItemCaseSensitive(ap, "requestedPath");
      cJSON* opv2 = cJSON_GetObjectItemCaseSensitive(ap, "op");
      cJSON_AddStringToObject(ev, "type", "__approval_request");
      if (cJSON_IsString(idv)) cJSON_AddStringToObject(ev, "approvalId", idv->valuestring);
      if (cJSON_IsString(pathv)) cJSON_AddStringToObject(ev, "requestedPath", pathv->valuestring);
      if (cJSON_IsString(opv2)) cJSON_AddStringToObject(ev, "op", opv2->valuestring);
      {
        char* printed = cJSON_PrintUnformatted(ev);
        if (printed != NULL) {
          *out_pi_json = xstrdup(printed);
          cJSON_free(printed);
        }
      }
      cJSON_Delete(ev);
    }
  } else {
    log_warn("piGui: 忽略未知 __hub op=%s\n", op);
  }
  cJSON_Delete(root);
  return TRUE;
}

static bool_t conn_drain_hub_lines(remote_conn_t* c) {
  char* line;
  while ((line = conn_pop_plain_line(c)) != NULL) {
    char* pi_json = NULL;
    bool_t resync = FALSE;
    if (line[0] != '\0') {
      if (remote_hub_unwrap_line(line, &(c->hub_seq), &resync, &pi_json)) {
        if (resync) c->need_resync = TRUE;
        if (pi_json != NULL) {
          size_t plen = strlen(pi_json);
          if (!buf_append_ch(&(c->out_buf), &(c->out_len), &(c->out_cap), pi_json, plen) ||
              !buf_append_ch(&(c->out_buf), &(c->out_len), &(c->out_cap), "\n", 1)) {
            TKMEM_FREE(pi_json);
            TKMEM_FREE(line);
            return FALSE;
          }
          TKMEM_FREE(pi_json);
        }
      } else {
        log_warn("piGui: Hub 收到非 __hub 行：%.120s\n", line);
      }
    }
    TKMEM_FREE(line);
  }
  return TRUE;
}

int32_t remote_conn_read(remote_conn_t* c, char* buf, int32_t cap) {
  if (c == NULL || buf == NULL || cap <= 0) return -1;
  if (c->hub_mode) {
    if (!conn_drain_hub_lines(c)) return -1;
    while (c->out_len == 0 && !c->closed) {
      if (!conn_recv_secure_frame(c, -1, NULL)) return c->closed ? 0 : -1;
      if (!conn_drain_hub_lines(c)) return -1;
    }
    if (c->out_len > 0) {
      size_t n = c->out_len < (size_t)cap ? c->out_len : (size_t)cap;
      memcpy(buf, c->out_buf, n);
      if (n < c->out_len) memmove(c->out_buf, c->out_buf + n, c->out_len - n);
      c->out_len -= n;
      return (int32_t)n;
    }
    return 0;
  }
  if (c->plain_len == 0 && !c->closed) {
    while (c->plain_len == 0 && !c->closed) {
      if (!conn_recv_secure_frame(c, -1, NULL)) return c->closed ? 0 : -1;
    }
  }
  if (c->plain_len > 0) {
    size_t n = c->plain_len < (size_t)cap ? c->plain_len : (size_t)cap;
    memcpy(buf, c->plain_buf, n);
    if (n < c->plain_len) memmove(c->plain_buf, c->plain_buf + n, c->plain_len - n);
    c->plain_len -= n;
    return (int32_t)n;
  }
  return 0;
}

bool_t remote_conn_write_line(remote_conn_t* c, const char* line, int32_t len) {
  if (c == NULL || line == NULL || len < 0 || c->closed || !c->secure) return FALSE;
  if (c->hub_mode) {
    char* copy = xstrndup(line, (size_t)len);
    char* wrapped;
    size_t wlen;
    char* buf;
    bool_t ok;
    if (copy == NULL) return FALSE;
    wrapped = remote_hub_wrap_input(c->client_id, copy);
    TKMEM_FREE(copy);
    if (wrapped == NULL) return FALSE;
    wlen = strlen(wrapped);
    buf = (char*)TKMEM_ALLOC(wlen + 2u);
    if (buf == NULL) {
      TKMEM_FREE(wrapped);
      return FALSE;
    }
    memcpy(buf, wrapped, wlen);
    buf[wlen] = '\n';
    buf[wlen + 1] = '\0';
    TKMEM_FREE(wrapped);
    ok = conn_send_secure(c, (const uint8_t*)buf, wlen + 1u);
    TKMEM_FREE(buf);
    return ok;
  }
  {
    size_t total = (size_t)len + 1u;
    char* buf = (char*)TKMEM_ALLOC(total + 1u);
    bool_t ok;
    if (buf == NULL) return FALSE;
    memcpy(buf, line, (size_t)len);
    buf[len] = '\n';
    buf[len + 1] = '\0';
    ok = conn_send_secure(c, (const uint8_t*)buf, total);
    TKMEM_FREE(buf);
    return ok;
  }
}

int64_t remote_conn_hub_seq(const remote_conn_t* c) {
  return c == NULL ? 0 : c->hub_seq;
}

bool_t remote_conn_need_resync(const remote_conn_t* c) {
  return c == NULL ? FALSE : c->need_resync;
}

void remote_conn_shutdown(remote_conn_t* c) {
  if (c == NULL || c->ws == NULL) return;
  tk_websocket_shutdown(c->ws);
}

void remote_conn_close(remote_conn_t* c) {
  if (c == NULL) return;
  if (c->ws != NULL) {
    tk_websocket_close(c->ws);
    c->ws = NULL;
  }
  if (c->send_lock != NULL) {
    tk_mutex_destroy(c->send_lock);
    c->send_lock = NULL;
  }
  TKMEM_FREE(c->plain_buf);
  TKMEM_FREE(c->out_buf);
  c->plain_buf = NULL;
  c->out_buf = NULL;
  TKMEM_FREE(c);
}

static void conn_hex_encode(const uint8_t* data, size_t n, char* out) {
  static const char* hex = "0123456789abcdef";
  size_t i;
  for (i = 0; i < n; i++) {
    out[i * 2] = hex[(data[i] >> 4) & 0xF];
    out[i * 2 + 1] = hex[data[i] & 0xF];
  }
  out[n * 2] = '\0';
}

static int32_t conn_hex_nibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static bool_t conn_hex_decode(const char* s, uint8_t* out, size_t n) {
  size_t i;
  for (i = 0; i < n; i++) {
    int32_t hi = conn_hex_nibble(s[i * 2]);
    int32_t lo = conn_hex_nibble(s[i * 2 + 1]);
    if (hi < 0 || lo < 0) return FALSE;
    out[i] = (uint8_t)((hi << 4) | lo);
  }
  return TRUE;
}

static void conn_master_key(const char* token, uint8_t out[32]) {
  const char* label = "piGui-agent-v2";
  const char* t = token == NULL ? "" : token;
  tk_crypto_hmac_sha256((const uint8_t*)label, (uint32_t)strlen(label), (const uint8_t*)t,
                        (uint32_t)strlen(t), out);
}

static void conn_derive_key(const uint8_t master[32], const char* label, const char* cnonce_hex,
                            const char* snonce_hex, uint8_t out[32]) {
  char data[256];
  tk_snprintf(data, sizeof(data), "%s|%s|%s", label, cnonce_hex, snonce_hex);
  tk_crypto_hmac_sha256(master, 32, (const uint8_t*)data, (uint32_t)strlen(data), out);
}

static bool_t conn_copy_proof(const uint8_t master[32], const char* label, const char* cnonce_hex,
                              const char* snonce_hex, char* out_hex) {
  uint8_t mac[32];
  conn_derive_key(master, label, cnonce_hex, snonce_hex, mac);
  conn_hex_encode(mac, 32, out_hex);
  return TRUE;
}

static bool_t conn_secure_handshake(remote_conn_t* c, const char* token, char** err_msg) {
  uint8_t cnonce[16], snonce[16], master[32], expected[32], got[32];
  char chex[33], shex[33], proof_hex[65];
  char line[256];
  uint8_t opcode = 0;
  uint8_t* resp_raw = NULL;
  uint32_t resp_len = 0;
  char* resp = NULL;
  const char* rest;
  const char* sp;
  if (tk_crypto_random(cnonce, sizeof(cnonce)) != RET_OK) {
    if (err_msg != NULL) *err_msg = xstrdup("无法生成随机数");
    return FALSE;
  }
  conn_hex_encode(cnonce, sizeof(cnonce), chex);
  conn_master_key(token, master);
  tk_snprintf(line, sizeof(line), "PIGUI2 %s", chex);
  if (tk_websocket_send_text(c->ws, line, (uint32_t)strlen(line)) != RET_OK) {
    if (err_msg != NULL) *err_msg = xstrdup("发送加密握手失败");
    return FALSE;
  }
  if (tk_websocket_recv(c->ws, REMOTE_LINE_TIMEOUT_MS, &opcode, &resp_raw, &resp_len, err_msg) !=
      RET_OK) {
    if (err_msg != NULL) {
      TKMEM_FREE(*err_msg);
      *err_msg = xstrdup("远程 agent 未完成加密握手（请确认远端运行新版 pigui-agent.js、端口可达）");
    }
    return FALSE;
  }
  if (opcode != TK_WS_OP_TEXT) {
    TKMEM_FREE(resp_raw);
    if (err_msg != NULL) *err_msg = xstrdup("远程加密握手帧类型错误");
    return FALSE;
  }
  while (resp_len > 0 && (resp_raw[resp_len - 1] == '\n' || resp_raw[resp_len - 1] == '\r' ||
                          resp_raw[resp_len - 1] == ' ')) {
    resp_len--;
  }
  resp = xstrndup((const char*)resp_raw, resp_len);
  TKMEM_FREE(resp_raw);
  if (resp == NULL) return FALSE;
  if (strncmp(resp, "PIGUI2-OK ", 10) != 0) {
    if (err_msg != NULL) *err_msg = xstrdup("远程 agent 不支持加密连接（版本过旧？）");
    TKMEM_FREE(resp);
    return FALSE;
  }
  rest = resp + 10;
  sp = strchr(rest, ' ');
  if (sp == NULL || (sp - rest) != 32 || strlen(sp + 1) != 64) {
    if (err_msg != NULL) *err_msg = xstrdup("远程加密握手响应格式错误");
    TKMEM_FREE(resp);
    return FALSE;
  }
  memcpy(shex, rest, 32);
  shex[32] = '\0';
  if (!conn_hex_decode(shex, snonce, sizeof(snonce)) ||
      !conn_hex_decode(sp + 1, got, sizeof(got))) {
    if (err_msg != NULL) *err_msg = xstrdup("远程加密握手响应格式错误");
    TKMEM_FREE(resp);
    return FALSE;
  }
  conn_derive_key(master, "piGui-v2-server", chex, shex, expected);
  if (memcmp(expected, got, sizeof(got)) != 0) {
    if (err_msg != NULL) *err_msg = xstrdup("远程 agent 身份校验失败（令牌不匹配或被中间人篡改）");
    TKMEM_FREE(resp);
    return FALSE;
  }
  TKMEM_FREE(resp);
  resp = NULL;
  conn_copy_proof(master, "piGui-v2-client", chex, shex, proof_hex);
  tk_snprintf(line, sizeof(line), "PIGUI2-AUTH %s", proof_hex);
  if (tk_websocket_send_text(c->ws, line, (uint32_t)strlen(line)) != RET_OK) {
    if (err_msg != NULL) *err_msg = xstrdup("发送加密握手认证失败");
    return FALSE;
  }
  conn_derive_key(master, "piGui-v2-c", chex, shex, c->send_key);
  conn_derive_key(master, "piGui-v2-s", chex, shex, c->recv_key);
  c->secure = TRUE;
  c->send_seq = 0;
  c->recv_seq = 0;
  return TRUE;
}

static remote_conn_t* remote_conn_connect_secure(const char* host, int32_t port,
                                                 const char* token, char** err_msg) {
  char url[384];
  tk_websocket_t* ws;
  remote_conn_t* c;
  if (host == NULL || host[0] == '\0') return NULL;
  if (token == NULL || token[0] == '\0') {
    if (err_msg != NULL) *err_msg = xstrdup("配对 token 不能为空（连接必须经过 PIGUI2 认证与加密）");
    return NULL;
  }
  if (strchr(host, ':') != NULL) {
    tk_snprintf(url, sizeof(url), "ws://[%s]:%d/", host, (int)port);
  } else {
    tk_snprintf(url, sizeof(url), "ws://%s:%d/", host, (int)port);
  }
  ws = tk_websocket_connect(url, REMOTE_CONNECT_TIMEOUT_MS, REMOTE_LINE_TIMEOUT_MS, err_msg);
  if (ws == NULL) return NULL;
  c = conn_create(ws);
  if (c == NULL) return NULL;
  if (!conn_secure_handshake(c, token, err_msg)) {
    remote_conn_close(c);
    return NULL;
  }
  return c;
}

/* ==================== 异步加密连接（单线程 WASM / 事件驱动客户端共用） ==================== */

struct _remote_async_t {
  tk_websocket_t* ws;
  remote_async_cbs_t cbs;
  uint8_t master[32];
  char cnonce_hex[33];
  uint8_t send_key[32];
  uint8_t recv_key[32];
  uint64_t send_seq;
  uint64_t recv_seq;
  char* plain_buf;
  size_t plain_len;
  size_t plain_cap;
  bool_t ready;
  bool_t closed;
};

static void async_fail(remote_async_t* c, const char* reason) {
  if (c == NULL || c->closed) return;
  c->closed = TRUE;
  c->ready = FALSE;
  if (c->ws != NULL) tk_websocket_shutdown(c->ws);
  if (c->cbs.on_close != NULL) c->cbs.on_close(c->cbs.ctx, c, reason == NULL ? "closed" : reason);
}

static void async_on_open(void* ctx, tk_websocket_t* ws) {
  remote_async_t* c = (remote_async_t*)ctx;
  uint8_t cnonce[16];
  char line[128];
  if (c == NULL || c->closed) return;
  if (tk_crypto_random(cnonce, sizeof(cnonce)) != RET_OK) {
    async_fail(c, "random failed");
    return;
  }
  conn_hex_encode(cnonce, sizeof(cnonce), c->cnonce_hex);
  tk_snprintf(line, sizeof(line), "PIGUI2 %s", c->cnonce_hex);
  if (tk_websocket_send_text(ws, line, (uint32_t)strlen(line)) != RET_OK) {
    async_fail(c, "send hello failed");
  }
}

static void async_on_message(void* ctx, tk_websocket_t* ws, uint8_t opcode, const uint8_t* data,
                             uint32_t len) {
  remote_async_t* c = (remote_async_t*)ctx;
  if (c == NULL || c->closed) return;
  if (!c->ready) {
    char* resp;
    const char* rest;
    const char* sp;
    char shex[33], proof_hex[65], line[128];
    uint8_t snonce[16], expected[32], got[32];
    if (opcode != TK_WS_OP_TEXT) {
      async_fail(c, "unexpected binary during handshake");
      return;
    }
    while (len > 0 && (data[len - 1] == '\n' || data[len - 1] == '\r' || data[len - 1] == ' ')) {
      len--;
    }
    resp = xstrndup((const char*)data, len);
    if (resp == NULL) {
      async_fail(c, "oom");
      return;
    }
    if (strncmp(resp, "PIGUI2-OK ", 10) != 0) {
      TKMEM_FREE(resp);
      async_fail(c, "handshake rejected");
      return;
    }
    rest = resp + 10;
    sp = strchr(rest, ' ');
    if (sp == NULL || (sp - rest) != 32 || strlen(sp + 1) != 64) {
      TKMEM_FREE(resp);
      async_fail(c, "malformed handshake response");
      return;
    }
    memcpy(shex, rest, 32);
    shex[32] = '\0';
    if (!conn_hex_decode(shex, snonce, sizeof(snonce)) ||
        !conn_hex_decode(sp + 1, got, sizeof(got))) {
      TKMEM_FREE(resp);
      async_fail(c, "bad hex in handshake");
      return;
    }
    TKMEM_FREE(resp);
    conn_derive_key(c->master, "piGui-v2-server", c->cnonce_hex, shex, expected);
    if (memcmp(expected, got, sizeof(got)) != 0) {
      async_fail(c, "token mismatch");
      return;
    }
    conn_copy_proof(c->master, "piGui-v2-client", c->cnonce_hex, shex, proof_hex);
    tk_snprintf(line, sizeof(line), "PIGUI2-AUTH %s", proof_hex);
    if (tk_websocket_send_text(ws, line, (uint32_t)strlen(line)) != RET_OK) {
      async_fail(c, "send auth failed");
      return;
    }
    conn_derive_key(c->master, "piGui-v2-c", c->cnonce_hex, shex, c->send_key);
    conn_derive_key(c->master, "piGui-v2-s", c->cnonce_hex, shex, c->recv_key);
    c->send_seq = 0;
    c->recv_seq = 0;
    c->ready = TRUE;
    if (c->cbs.on_ready != NULL) c->cbs.on_ready(c->cbs.ctx, c);
    return;
  }

  if (opcode != TK_WS_OP_BINARY || len < 4u) {
    async_fail(c, "invalid encrypted frame");
    return;
  }
  {
    uint32_t clen = ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
                    ((uint32_t)data[2] << 8) | data[3];
    uint32_t plen;
    uint8_t* plain;
    uint8_t nonce[12];
    if (clen < 16u || clen > REMOTE_SECURE_MAX_FRAME || len != 4u + clen) {
      async_fail(c, "bad encrypted frame length");
      return;
    }
    plen = clen - 16u;
    plain = (uint8_t*)TKMEM_ALLOC(plen > 0 ? plen : 1u);
    if (plain == NULL) {
      async_fail(c, "oom");
      return;
    }
    conn_seq_nonce(c->recv_seq++, nonce);
    if (tk_crypto_aes_gcm_decrypt(c->recv_key, nonce, data, 4, data + 4, plen, data + 4 + plen,
                                  plain) != RET_OK) {
      TKMEM_FREE(plain);
      async_fail(c, "decrypt failed");
      return;
    }
    buf_append_ch(&(c->plain_buf), &(c->plain_len), &(c->plain_cap), (const char*)plain, plen);
    TKMEM_FREE(plain);
  }

  while (!c->closed) {
    size_t i;
    bool_t found = FALSE;
    for (i = 0; i < c->plain_len; i++) {
      if (c->plain_buf[i] == '\n') {
        size_t l = i;
        char* line;
        size_t rest;
        if (l > 0 && c->plain_buf[l - 1] == '\r') l--;
        line = xstrndup(c->plain_buf, l);
        rest = c->plain_len - (i + 1);
        if (rest > 0) memmove(c->plain_buf, c->plain_buf + i + 1, rest);
        c->plain_len = rest;
        found = TRUE;
        if (line != NULL) {
          if (line[0] != '\0' && c->cbs.on_json != NULL) c->cbs.on_json(c->cbs.ctx, c, line);
          TKMEM_FREE(line);
        }
        break;
      }
    }
    if (!found) break;
  }
}

static void async_on_close(void* ctx, tk_websocket_t* ws, int32_t code, const char* reason) {
  remote_async_t* c = (remote_async_t*)ctx;
  (void)ws;
  (void)code;
  async_fail(c, (reason != NULL && reason[0] != '\0') ? reason : "disconnected");
}

static void async_on_error(void* ctx, tk_websocket_t* ws, const char* err) {
  remote_async_t* c = (remote_async_t*)ctx;
  (void)ws;
  async_fail(c, err != NULL ? err : "websocket error");
}

remote_async_t* remote_async_connect(const char* url, const char* token,
                                     const remote_async_cbs_t* cbs, char** err_msg) {
  remote_async_t* c;
  tk_ws_callbacks_t wcbs;
  if (err_msg != NULL) *err_msg = NULL;
  if (url == NULL || url[0] == '\0') return NULL;
  if (token == NULL || token[0] == '\0') {
    if (err_msg != NULL) *err_msg = xstrdup("配对 token 不能为空（连接必须经过 PIGUI2 认证与加密）");
    return NULL;
  }
  c = TKMEM_ZALLOC(remote_async_t);
  if (c == NULL) return NULL;
  if (cbs != NULL) c->cbs = *cbs;
  conn_master_key(token, c->master);
  memset(&wcbs, 0, sizeof(wcbs));
  wcbs.on_open = async_on_open;
  wcbs.on_message = async_on_message;
  wcbs.on_close = async_on_close;
  wcbs.on_error = async_on_error;
  wcbs.ctx = c;
  c->ws = tk_websocket_connect_async(url, &wcbs, err_msg);
  if (c->ws == NULL) {
    TKMEM_FREE(c);
    return NULL;
  }
  return c;
}

bool_t remote_async_send_json(remote_async_t* c, const char* json_line) {
  size_t len, total;
  uint8_t* plain;
  size_t off = 0;
  if (c == NULL || json_line == NULL || !c->ready || c->closed || c->ws == NULL) return FALSE;
  len = strlen(json_line);
  total = len + 1u;
  plain = (uint8_t*)TKMEM_ALLOC(total);
  if (plain == NULL) return FALSE;
  memcpy(plain, json_line, len);
  plain[len] = '\n';
  while (off < total) {
    size_t n = total - off;
    uint32_t clen;
    uint8_t hdr[4], nonce[12], tag[16];
    uint8_t* frame;
    ret_t r;
    if (n > REMOTE_SECURE_CHUNK_SIZE) n = REMOTE_SECURE_CHUNK_SIZE;
    clen = (uint32_t)n + 16u;
    hdr[0] = (uint8_t)(clen >> 24);
    hdr[1] = (uint8_t)(clen >> 16);
    hdr[2] = (uint8_t)(clen >> 8);
    hdr[3] = (uint8_t)(clen & 0xFFu);
    frame = (uint8_t*)TKMEM_ALLOC(4u + clen);
    if (frame == NULL) {
      TKMEM_FREE(plain);
      return FALSE;
    }
    memcpy(frame, hdr, 4);
    conn_seq_nonce(c->send_seq++, nonce);
    if (tk_crypto_aes_gcm_encrypt(c->send_key, nonce, hdr, 4, plain + off, (uint32_t)n, frame + 4,
                                  tag) != RET_OK) {
      TKMEM_FREE(frame);
      TKMEM_FREE(plain);
      return FALSE;
    }
    memcpy(frame + 4 + n, tag, 16);
    r = tk_websocket_send_binary(c->ws, frame, 4u + clen);
    TKMEM_FREE(frame);
    if (r != RET_OK) {
      TKMEM_FREE(plain);
      return FALSE;
    }
    off += n;
  }
  TKMEM_FREE(plain);
  return TRUE;
}

void remote_async_poll(remote_async_t* c, int32_t timeout_ms) {
  if (c == NULL || c->ws == NULL || c->closed) return;
  tk_websocket_poll(c->ws, timeout_ms);
}

bool_t remote_async_is_ready(const remote_async_t* c) {
  return (c != NULL && c->ready && !c->closed) ? TRUE : FALSE;
}

void remote_async_close(remote_async_t* c) {
  if (c == NULL) return;
  c->closed = TRUE;
  c->ready = FALSE;
  if (c->ws != NULL) {
    tk_websocket_close(c->ws);
    c->ws = NULL;
  }
  TKMEM_FREE(c->plain_buf);
  c->plain_buf = NULL;
  TKMEM_FREE(c);
}

static bool_t remote_request_obj(const remote_host_t* h, const char* action, cJSON* extra,
                                 char** out_line, char** err_msg) {
  char* line = NULL;
  remote_conn_t* c;
  char* req = NULL;
  cJSON* root = cJSON_CreateObject();
  if (err_msg != NULL) *err_msg = NULL;
  if (out_line != NULL) *out_line = NULL;
  if (root == NULL) return FALSE;
  cJSON_AddStringToObject(root, "type", "__agent");
  cJSON_AddStringToObject(root, "action", action);
  if (extra != NULL) {
    cJSON* it = NULL;
    cJSON_ArrayForEach(it, extra) {
      char* key = it->string;
      if (key != NULL) {
        char* dup = cJSON_PrintUnformatted(it);
        cJSON* copy = dup != NULL ? cJSON_Parse(dup) : NULL;
        cJSON_free(dup);
        if (copy != NULL) {
          cJSON_DeleteItemFromObjectCaseSensitive(root, key);
          cJSON_AddItemToObject(root, key, copy);
        }
      }
    }
  }
  req = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  if (req == NULL) return FALSE;
  c = remote_conn_connect_secure(host_net_addr(h->host), h->port, h->token, err_msg);
  if (c == NULL) {
    cJSON_free(req);
    return FALSE;
  }
  if (!remote_conn_write_line(c, req, (int32_t)strlen(req))) {
    if (err_msg != NULL) *err_msg = xstrdup("发送远程请求失败");
    cJSON_free(req);
    remote_conn_close(c);
    return FALSE;
  }
  cJSON_free(req);
  line = conn_read_plain_line(c, REMOTE_LINE_TIMEOUT_MS, err_msg);
  remote_conn_close(c);
  if (line == NULL) return FALSE;
  if (out_line != NULL)
    *out_line = line;
  else
    TKMEM_FREE(line);
  return TRUE;
}

bool_t remote_local_action(int32_t port, const char* token, const char* action, cJSON* extra,
                           char** out_line, char** err_msg) {
  remote_host_t h;
  if (err_msg != NULL) *err_msg = NULL;
  if (out_line != NULL) *out_line = NULL;
  if (port <= 0 || port > 65535) {
    if (err_msg != NULL) *err_msg = xstrdup("invalid port");
    return FALSE;
  }
  memset(&h, 0, sizeof(h));
  h.name = "local-service";
  h.host = "127.0.0.1";
  h.port = port;
  h.token = (char*)(token == NULL ? "" : token);
  return remote_request_obj(&h, action == NULL ? "" : action, extra, out_line, err_msg);
}

bool_t remote_approval_respond_ex(const char* host, int32_t port, const char* token,
                                  const char* approval_id, bool_t allow, const char* ui_nonce,
                                  char** err_msg) {
  remote_host_t h;
  cJSON* extra = NULL;
  char* line = NULL;
  bool_t ok = FALSE;
  if (err_msg != NULL) *err_msg = NULL;
  if (port <= 0 || port > 65535 || approval_id == NULL || approval_id[0] == '\0') return FALSE;
  memset(&h, 0, sizeof(h));
  h.name = "local-service";
  h.host = (char*)((host == NULL || host[0] == '\0') ? "127.0.0.1" : host);
  h.port = port;
  h.token = (char*)(token == NULL ? "" : token);
  extra = cJSON_CreateObject();
  if (extra == NULL) return FALSE;
  cJSON_AddStringToObject(extra, "approvalId", approval_id);
  cJSON_AddBoolToObject(extra, "allow", allow ? 1 : 0);
  if (ui_nonce != NULL && ui_nonce[0] != '\0') {
    cJSON_AddStringToObject(extra, "uiNonce", ui_nonce);
  } else {
    /* 回退：读取文件形式的 UI nonce（外部启动的 agent） */
    char* base = app_state_dir();
    char* np = (base == NULL) ? NULL : xstrdupf("%s/agent-ui-nonce-%d", base, (int)port);
    char* txt = (np == NULL) ? NULL : read_file_all(np, NULL);
    TKMEM_FREE(base);
    TKMEM_FREE(np);
    if (txt != NULL) {
      size_t n = strlen(txt);
      while (n > 0 && (txt[n - 1] == '\n' || txt[n - 1] == '\r' || txt[n - 1] == ' ')) txt[--n] = '\0';
      if (n > 0) cJSON_AddStringToObject(extra, "uiNonce", txt);
      TKMEM_FREE(txt);
    }
  }
  if (remote_request_obj(&h, "approval_respond", extra, &line, err_msg)) {
    cJSON* resp = cJSON_Parse(line);
    if (resp != NULL) {
      cJSON* okv = cJSON_GetObjectItemCaseSensitive(resp, "ok");
      ok = cJSON_IsTrue(okv) ? TRUE : FALSE;
      if (!ok && err_msg != NULL) {
        cJSON* ev = cJSON_GetObjectItemCaseSensitive(resp, "error");
        *err_msg = xstrdup(cJSON_IsString(ev) ? ev->valuestring : "approval_respond failed");
      }
      cJSON_Delete(resp);
    } else if (err_msg != NULL) {
      *err_msg = xstrdup("invalid JSON from agent");
    }
    TKMEM_FREE(line);
  }
  cJSON_Delete(extra);
  return ok;
}

bool_t remote_approval_respond(const char* host, int32_t port, const char* token,
                               const char* approval_id, bool_t allow, char** err_msg) {
  return remote_approval_respond_ex(host, port, token, approval_id, allow, NULL, err_msg);
}

bool_t remote_list_approvals(int32_t port, const char* token, const char* ui_nonce,
                             char** out_json, char** err_msg) {
  remote_host_t h;
  cJSON* extra = NULL;
  char* line = NULL;
  bool_t ok = FALSE;
  if (err_msg != NULL) *err_msg = NULL;
  if (out_json != NULL) *out_json = NULL;
  if (port <= 0 || port > 65535) return FALSE;
  memset(&h, 0, sizeof(h));
  h.name = "local-service";
  h.host = (char*)"127.0.0.1";
  h.port = port;
  h.token = (char*)(token == NULL ? "" : token);
  extra = cJSON_CreateObject();
  if (extra == NULL) return FALSE;
  if (ui_nonce != NULL && ui_nonce[0] != '\0') {
    cJSON_AddStringToObject(extra, "uiNonce", ui_nonce);
  } else {
    /* 回退：读取 agent 写出的文件 nonce（外部启动的 agent） */
    char* base = app_state_dir();
    char* np = (base == NULL) ? NULL : xstrdupf("%s/agent-ui-nonce-%d", base, (int)port);
    char* txt = (np == NULL) ? NULL : read_file_all(np, NULL);
    TKMEM_FREE(base);
    TKMEM_FREE(np);
    if (txt != NULL) {
      size_t n = strlen(txt);
      while (n > 0 && (txt[n - 1] == '\n' || txt[n - 1] == '\r' || txt[n - 1] == ' ')) txt[--n] = '\0';
      if (n > 0) cJSON_AddStringToObject(extra, "uiNonce", txt);
      TKMEM_FREE(txt);
    }
  }
  if (remote_request_obj(&h, "list_approvals", extra, &line, err_msg)) {
    ok = TRUE;
    if (out_json != NULL) {
      *out_json = line;
      line = NULL;
    }
    TKMEM_FREE(line);
  }
  cJSON_Delete(extra);
  return ok;
}

bool_t remote_shutdown_local(int32_t port, const char* token, char** err_msg) {
  remote_host_t h;
  char* line = NULL;
  bool_t ok = FALSE;
  if (err_msg != NULL) *err_msg = NULL;
  if (port <= 0 || port > 65535) {
    if (err_msg != NULL) *err_msg = xstrdup("invalid port");
    return FALSE;
  }
  memset(&h, 0, sizeof(h));
  h.name = "local-service";
  h.host = "127.0.0.1";
  h.port = port;
  h.token = (char*)(token == NULL ? "" : token);
  if (remote_request_obj(&h, "shutdown", NULL, &line, err_msg)) {
    cJSON* resp = cJSON_Parse(line);
    if (resp != NULL) {
      cJSON* okv = cJSON_GetObjectItemCaseSensitive(resp, "ok");
      ok = cJSON_IsTrue(okv) ? TRUE : FALSE;
      if (!ok && err_msg != NULL) {
        cJSON* ev = cJSON_GetObjectItemCaseSensitive(resp, "error");
        *err_msg = xstrdup(cJSON_IsString(ev) && ev->valuestring != NULL
                               ? ev->valuestring
                               : "local agent rejected shutdown");
      }
      cJSON_Delete(resp);
    } else if (err_msg != NULL) {
      *err_msg = xstrdup("local agent returned invalid JSON");
    }
    TKMEM_FREE(line);
  }
  return ok;
}

bool_t remote_ping_info(const remote_host_t* h, char** out_info, char** err_msg) {
  char* line = NULL;
  bool_t ok = FALSE;
  if (out_info != NULL) *out_info = NULL;
  if (err_msg != NULL) *err_msg = NULL;
  if (h == NULL) return FALSE;
  if (remote_request_obj(h, "ping", NULL, &line, err_msg)) {
    cJSON* resp = cJSON_Parse(line);
    if (resp != NULL) {
      cJSON* v = cJSON_GetObjectItemCaseSensitive(resp, "ok");
      ok = cJSON_IsTrue(v) ? TRUE : FALSE;
      if (ok) {
        if (out_info != NULL) {
          cJSON* vv;
          cJSON* vo;
          cJSON* vh;
          cJSON* vu;
          cJSON* vr;
          const char* os = "?";
          const char* hn = "?";
          const char* un = "?";
          const char* root = "";
          int32_t ver = 0;
          vv = cJSON_GetObjectItemCaseSensitive(resp, "version");
          if (cJSON_IsNumber(vv)) ver = (int32_t)vv->valuedouble;
          vo = cJSON_GetObjectItemCaseSensitive(resp, "os");
          if (cJSON_IsString(vo)) os = vo->valuestring;
          vh = cJSON_GetObjectItemCaseSensitive(resp, "hostname");
          if (cJSON_IsString(vh)) hn = vh->valuestring;
          vu = cJSON_GetObjectItemCaseSensitive(resp, "user");
          if (cJSON_IsString(vu)) un = vu->valuestring;
          vr = cJSON_GetObjectItemCaseSensitive(resp, "session_root");
          if (cJSON_IsString(vr)) root = vr->valuestring;
          {
            sb_t ag;
            cJSON* runners = cJSON_GetObjectItemCaseSensitive(resp, "runners");
            sb_init(&ag);
            if (cJSON_IsArray(runners)) {
              cJSON* ri = NULL;
              cJSON_ArrayForEach(ri, runners) {
                cJSON* rk = cJSON_GetObjectItemCaseSensitive(ri, "kind");
                cJSON* ra = cJSON_GetObjectItemCaseSensitive(ri, "available");
                if (cJSON_IsString(rk) && cJSON_IsTrue(ra)) {
                  if (ag.len > 0) sb_append(&ag, " ");
                  sb_append(&ag, rk->valuestring);
                }
              }
            }
            if (ag.len > 0) {
              *out_info = xstrdupf("agent v%d · %s · %s@%s · %s\nsessions: %s", (int)ver, os, un, hn,
                                   sb_str(&ag), root);
            } else {
              *out_info = xstrdupf("agent v%d · %s · %s@%s\nsessions: %s", (int)ver, os, un, hn, root);
            }
            sb_free(&ag);
          }
        }
      } else if (err_msg != NULL) {
        cJSON* e = cJSON_GetObjectItemCaseSensitive(resp, "error");
        *err_msg = xstrdup(cJSON_IsString(e) ? e->valuestring : "远程 ping 失败");
      }
      cJSON_Delete(resp);
    } else if (err_msg != NULL) {
      *err_msg = xstrdup("远程返回的不是 JSON");
    }
  }
  TKMEM_FREE(line);
  return ok;
}

bool_t remote_ping(const remote_host_t* h, char** err_msg) {
  char* info = NULL;
  bool_t ok = remote_ping_info(h, &info, err_msg);
  TKMEM_FREE(info);
  return ok;
}

void remote_dirs_free(remote_dir_t* dirs, int32_t n) {
  int32_t i;
  if (dirs == NULL) return;
  for (i = 0; i < n; i++) {
    TKMEM_FREE(dirs[i].name);
    TKMEM_FREE(dirs[i].path);
  }
  TKMEM_FREE(dirs);
}

bool_t remote_list_dirs(const remote_host_t* h, const char* path, char** out_path,
                        char** out_parent, char** out_home, remote_dir_t** out_dirs,
                        int32_t* out_n, char** err_msg) {
  cJSON* extra = NULL;
  cJSON* resp = NULL;
  char* line = NULL;
  bool_t ok = FALSE;
  char* rpath = NULL;
  char* rparent = NULL;
  char* rhome = NULL;
  remote_dir_t* rdirs = NULL;
  int32_t rn = 0;
  if (out_path != NULL) *out_path = NULL;
  if (out_parent != NULL) *out_parent = NULL;
  if (out_home != NULL) *out_home = NULL;
  if (out_dirs != NULL) *out_dirs = NULL;
  if (out_n != NULL) *out_n = 0;
  if (err_msg != NULL) *err_msg = NULL;
  if (h == NULL) {
    if (err_msg != NULL) *err_msg = xstrdup("remote host is empty");
    return FALSE;
  }
  extra = cJSON_CreateObject();
  if (extra == NULL) {
    if (err_msg != NULL) *err_msg = xstrdup("out of memory");
    return FALSE;
  }
  if (path != NULL && path[0] != '\0') cJSON_AddStringToObject(extra, "path", path);
  if (!remote_request_obj(h, "list_dirs", extra, &line, err_msg)) goto done;
  resp = cJSON_Parse(line);
  if (resp == NULL) {
    if (err_msg != NULL) *err_msg = xstrdup("remote returned invalid JSON");
    goto done;
  }
  {
    cJSON* okv = cJSON_GetObjectItemCaseSensitive(resp, "ok");
    if (!cJSON_IsTrue(okv)) {
      cJSON* ev = cJSON_GetObjectItemCaseSensitive(resp, "error");
      if (err_msg != NULL)
        *err_msg = xstrdup(cJSON_IsString(ev) && ev->valuestring != NULL ? ev->valuestring
                                                                         : "remote list_dirs failed");
      goto done;
    }
  }
  {
    cJSON* v;
    cJSON* arr;
    v = cJSON_GetObjectItemCaseSensitive(resp, "path");
    if (cJSON_IsString(v) && v->valuestring != NULL) rpath = xstrdup(v->valuestring);
    v = cJSON_GetObjectItemCaseSensitive(resp, "parent");
    if (cJSON_IsString(v) && v->valuestring != NULL) rparent = xstrdup(v->valuestring);
    v = cJSON_GetObjectItemCaseSensitive(resp, "home");
    if (cJSON_IsString(v) && v->valuestring != NULL) rhome = xstrdup(v->valuestring);
    arr = cJSON_GetObjectItemCaseSensitive(resp, "dirs");
    if (cJSON_IsArray(arr)) {
      int32_t cap = cJSON_GetArraySize(arr);
      int32_t i = 0;
      cJSON* it = NULL;
      if (cap > 0) rdirs = (remote_dir_t*)TKMEM_ZALLOCN(remote_dir_t, cap);
      cJSON_ArrayForEach(it, arr) {
        cJSON* nv;
        cJSON* pv;
        if (rdirs == NULL || i >= cap || !cJSON_IsObject(it)) continue;
        nv = cJSON_GetObjectItemCaseSensitive(it, "name");
        pv = cJSON_GetObjectItemCaseSensitive(it, "path");
        if (!cJSON_IsString(nv) || nv->valuestring == NULL || nv->valuestring[0] == '\0') continue;
        if (!cJSON_IsString(pv) || pv->valuestring == NULL || pv->valuestring[0] == '\0') continue;
        rdirs[i].name = xstrdup(nv->valuestring);
        rdirs[i].path = xstrdup(pv->valuestring);
        i++;
      }
      rn = i;
    }
  }
  if (out_path != NULL) {
    *out_path = rpath;
    rpath = NULL;
  }
  if (out_parent != NULL) {
    *out_parent = rparent;
    rparent = NULL;
  }
  if (out_home != NULL) {
    *out_home = rhome;
    rhome = NULL;
  }
  if (out_dirs != NULL) {
    *out_dirs = rdirs;
    rdirs = NULL;
  } else {
    remote_dirs_free(rdirs, rn);
    rdirs = NULL;
  }
  if (out_n != NULL) *out_n = rn;
  ok = TRUE;

done:
  TKMEM_FREE(rpath);
  TKMEM_FREE(rparent);
  TKMEM_FREE(rhome);
  remote_dirs_free(rdirs, rn);
  TKMEM_FREE(line);
  cJSON_Delete(resp);
  cJSON_Delete(extra);
  return ok;
}

bool_t remote_mkdir(const remote_host_t* h, const char* parent, const char* name,
                    char** out_path, char** err_msg) {
  cJSON* extra = NULL;
  cJSON* resp = NULL;
  char* line = NULL;
  bool_t ok = FALSE;
  char* rpath = NULL;
  if (out_path != NULL) *out_path = NULL;
  if (err_msg != NULL) *err_msg = NULL;
  if (h == NULL) {
    if (err_msg != NULL) *err_msg = xstrdup("remote host is empty");
    return FALSE;
  }
  extra = cJSON_CreateObject();
  if (extra == NULL) {
    if (err_msg != NULL) *err_msg = xstrdup("out of memory");
    return FALSE;
  }
  cJSON_AddStringToObject(extra, "path", parent == NULL ? "" : parent);
  cJSON_AddStringToObject(extra, "name", name == NULL ? "" : name);
  if (!remote_request_obj(h, "mkdir", extra, &line, err_msg)) goto done;
  resp = cJSON_Parse(line);
  if (resp == NULL) {
    if (err_msg != NULL) *err_msg = xstrdup("remote returned invalid JSON");
    goto done;
  }
  {
    cJSON* okv = cJSON_GetObjectItemCaseSensitive(resp, "ok");
    if (!cJSON_IsTrue(okv)) {
      cJSON* ev = cJSON_GetObjectItemCaseSensitive(resp, "error");
      if (err_msg != NULL)
        *err_msg = xstrdup(cJSON_IsString(ev) && ev->valuestring != NULL ? ev->valuestring
                                                                         : "remote mkdir failed");
      goto done;
    }
  }
  {
    cJSON* v = cJSON_GetObjectItemCaseSensitive(resp, "path");
    if (cJSON_IsString(v) && v->valuestring != NULL) rpath = xstrdup(v->valuestring);
  }
  if (out_path != NULL) {
    *out_path = rpath;
    rpath = NULL;
  }
  ok = TRUE;

done:
  TKMEM_FREE(rpath);
  TKMEM_FREE(line);
  cJSON_Delete(resp);
  cJSON_Delete(extra);
  return ok;
}

bool_t remote_stop_session(const remote_host_t* h, const char* path, bool_t* out_stopped,
                           char** err_msg) {
  cJSON* extra = NULL;
  cJSON* resp = NULL;
  char* line = NULL;
  bool_t ok = FALSE;
  if (out_stopped != NULL) *out_stopped = FALSE;
  if (err_msg != NULL) *err_msg = NULL;
  if (h == NULL || path == NULL || path[0] == '\0') {
    if (err_msg != NULL) *err_msg = xstrdup("empty session path");
    return FALSE;
  }
  extra = cJSON_CreateObject();
  if (extra == NULL) {
    if (err_msg != NULL) *err_msg = xstrdup("out of memory");
    return FALSE;
  }
  cJSON_AddStringToObject(extra, "path", path);
  if (!remote_request_obj(h, "stop_session", extra, &line, err_msg)) goto done;
  resp = cJSON_Parse(line);
  if (resp == NULL) {
    if (err_msg != NULL) *err_msg = xstrdup("remote returned invalid JSON");
    goto done;
  }
  {
    cJSON* okv = cJSON_GetObjectItemCaseSensitive(resp, "ok");
    if (!cJSON_IsTrue(okv)) {
      cJSON* ev = cJSON_GetObjectItemCaseSensitive(resp, "error");
      if (err_msg != NULL)
        *err_msg = xstrdup(cJSON_IsString(ev) && ev->valuestring != NULL ? ev->valuestring
                                                                         : "remote stop_session failed");
      goto done;
    }
  }
  if (out_stopped != NULL) {
    cJSON* sv = cJSON_GetObjectItemCaseSensitive(resp, "stopped");
    *out_stopped = cJSON_IsTrue(sv) ? TRUE : FALSE;
  }
  ok = TRUE;

done:
  TKMEM_FREE(line);
  cJSON_Delete(resp);
  cJSON_Delete(extra);
  return ok;
}

bool_t remote_delete_session(const remote_host_t* h, const char* path, char** out_trash,
                             char** err_msg) {
  cJSON* extra = NULL;
  cJSON* resp = NULL;
  char* line = NULL;
  bool_t ok = FALSE;
  char* rpath = NULL;
  if (out_trash != NULL) *out_trash = NULL;
  if (err_msg != NULL) *err_msg = NULL;
  if (h == NULL || path == NULL || path[0] == '\0') {
    if (err_msg != NULL) *err_msg = xstrdup("empty session path");
    return FALSE;
  }
  extra = cJSON_CreateObject();
  if (extra == NULL) {
    if (err_msg != NULL) *err_msg = xstrdup("out of memory");
    return FALSE;
  }
  cJSON_AddStringToObject(extra, "path", path);
  if (!remote_request_obj(h, "delete_session", extra, &line, err_msg)) goto done;
  resp = cJSON_Parse(line);
  if (resp == NULL) {
    if (err_msg != NULL) *err_msg = xstrdup("remote returned invalid JSON");
    goto done;
  }
  {
    cJSON* okv = cJSON_GetObjectItemCaseSensitive(resp, "ok");
    if (!cJSON_IsTrue(okv)) {
      cJSON* ev = cJSON_GetObjectItemCaseSensitive(resp, "error");
      if (err_msg != NULL)
        *err_msg = xstrdup(cJSON_IsString(ev) && ev->valuestring != NULL ? ev->valuestring
                                                                         : "remote delete_session failed");
      goto done;
    }
  }
  {
    cJSON* v = cJSON_GetObjectItemCaseSensitive(resp, "path");
    if (cJSON_IsString(v) && v->valuestring != NULL) rpath = xstrdup(v->valuestring);
  }
  if (out_trash != NULL) {
    *out_trash = rpath;
    rpath = NULL;
  }
  ok = TRUE;

done:
  TKMEM_FREE(rpath);
  TKMEM_FREE(line);
  cJSON_Delete(resp);
  cJSON_Delete(extra);
  return ok;
}

bool_t remote_undelete_session(const remote_host_t* h, const char* trash_path,
                               const char* orig_path, char** out_path, char** err_msg) {
  cJSON* extra = NULL;
  cJSON* resp = NULL;
  char* line = NULL;
  bool_t ok = FALSE;
  char* rpath = NULL;
  if (out_path != NULL) *out_path = NULL;
  if (err_msg != NULL) *err_msg = NULL;
  if (h == NULL || trash_path == NULL || orig_path == NULL || trash_path[0] == '\0' ||
      orig_path[0] == '\0') {
    if (err_msg != NULL) *err_msg = xstrdup("empty restore path");
    return FALSE;
  }
  extra = cJSON_CreateObject();
  if (extra == NULL) {
    if (err_msg != NULL) *err_msg = xstrdup("out of memory");
    return FALSE;
  }
  cJSON_AddStringToObject(extra, "from", trash_path);
  cJSON_AddStringToObject(extra, "to", orig_path);
  if (!remote_request_obj(h, "undelete_session", extra, &line, err_msg)) goto done;
  resp = cJSON_Parse(line);
  if (resp == NULL) {
    if (err_msg != NULL) *err_msg = xstrdup("remote returned invalid JSON");
    goto done;
  }
  {
    cJSON* okv = cJSON_GetObjectItemCaseSensitive(resp, "ok");
    if (!cJSON_IsTrue(okv)) {
      cJSON* ev = cJSON_GetObjectItemCaseSensitive(resp, "error");
      if (err_msg != NULL)
        *err_msg = xstrdup(cJSON_IsString(ev) && ev->valuestring != NULL ? ev->valuestring
                                                                         : "remote undelete_session failed");
      goto done;
    }
  }
  {
    cJSON* v = cJSON_GetObjectItemCaseSensitive(resp, "path");
    if (cJSON_IsString(v) && v->valuestring != NULL) rpath = xstrdup(v->valuestring);
  }
  if (out_path != NULL) {
    *out_path = rpath;
    rpath = NULL;
  }
  ok = TRUE;

done:
  TKMEM_FREE(rpath);
  TKMEM_FREE(line);
  cJSON_Delete(resp);
  cJSON_Delete(extra);
  return ok;
}

bool_t remote_read_image(const remote_host_t* h, const char* cwd, const char* remote_path,
                         uint8_t** out_bytes, int32_t* out_len, char** out_mime, char** err_msg) {
  cJSON* extra = NULL;
  cJSON* resp = NULL;
  char* line = NULL;
  bool_t ok = FALSE;
  uint8_t* bytes = NULL;
  int32_t len = 0;
  char* mime = NULL;
  if (out_bytes != NULL) *out_bytes = NULL;
  if (out_len != NULL) *out_len = 0;
  if (out_mime != NULL) *out_mime = NULL;
  if (err_msg != NULL) *err_msg = NULL;
  if (h == NULL || remote_path == NULL || remote_path[0] == '\0') {
    if (err_msg != NULL) *err_msg = xstrdup("empty image path");
    return FALSE;
  }
  extra = cJSON_CreateObject();
  if (extra == NULL) {
    if (err_msg != NULL) *err_msg = xstrdup("out of memory");
    return FALSE;
  }
  cJSON_AddStringToObject(extra, "path", remote_path);
  if (cwd != NULL && cwd[0] != '\0') cJSON_AddStringToObject(extra, "cwd", cwd);
  if (!remote_request_obj(h, "read_image", extra, &line, err_msg)) goto done;
  resp = cJSON_Parse(line);
  if (resp == NULL) {
    if (err_msg != NULL) *err_msg = xstrdup("remote returned invalid JSON");
    goto done;
  }
  {
    cJSON* okv = cJSON_GetObjectItemCaseSensitive(resp, "ok");
    if (!cJSON_IsTrue(okv)) {
      cJSON* ev = cJSON_GetObjectItemCaseSensitive(resp, "error");
      if (err_msg != NULL)
        *err_msg = xstrdup(cJSON_IsString(ev) && ev->valuestring != NULL ? ev->valuestring
                                                                         : "read_image failed");
      goto done;
    }
  }
  {
    cJSON* dv = cJSON_GetObjectItemCaseSensitive(resp, "data");
    cJSON* mv = cJSON_GetObjectItemCaseSensitive(resp, "mimeType");
    if (!cJSON_IsString(dv) || dv->valuestring == NULL || dv->valuestring[0] == '\0') {
      if (err_msg != NULL) *err_msg = xstrdup("empty image data");
      goto done;
    }
    bytes = img_base64_decode(dv->valuestring, &len);
    if (bytes == NULL || len <= 0) {
      if (err_msg != NULL) *err_msg = xstrdup("invalid base64 image data");
      goto done;
    }
    if (cJSON_IsString(mv) && mv->valuestring != NULL && mv->valuestring[0] != '\0') {
      mime = xstrdup(mv->valuestring);
    } else {
      mime = xstrdup("image/png");
    }
  }
  if (out_bytes != NULL) {
    *out_bytes = bytes;
    bytes = NULL;
  }
  if (out_len != NULL) *out_len = len;
  if (out_mime != NULL) {
    *out_mime = mime;
    mime = NULL;
  }
  ok = TRUE;

done:
  TKMEM_FREE(bytes);
  TKMEM_FREE(mime);
  TKMEM_FREE(line);
  cJSON_Delete(resp);
  cJSON_Delete(extra);
  return ok;
}

void remote_files_free(remote_file_item_t* items, int32_t n) {
  int32_t i;
  if (items == NULL) return;
  for (i = 0; i < n; i++) TKMEM_FREE(items[i].path);
  TKMEM_FREE(items);
}

bool_t remote_list_files(const remote_host_t* h, const char* cwd, int32_t max_items,
                         remote_file_item_t** out_items, int32_t* out_n, bool_t* out_truncated,
                         char** err_msg) {
  cJSON* extra = NULL;
  cJSON* resp = NULL;
  char* line = NULL;
  bool_t ok = FALSE;
  remote_file_item_t* items = NULL;
  int32_t count = 0;
  if (out_items != NULL) *out_items = NULL;
  if (out_n != NULL) *out_n = 0;
  if (out_truncated != NULL) *out_truncated = FALSE;
  if (err_msg != NULL) *err_msg = NULL;
  if (h == NULL || cwd == NULL || cwd[0] == '\0') {
    if (err_msg != NULL) *err_msg = xstrdup("empty cwd");
    return FALSE;
  }
  extra = cJSON_CreateObject();
  if (extra == NULL) return FALSE;
  cJSON_AddStringToObject(extra, "cwd", cwd);
  if (max_items > 0) cJSON_AddNumberToObject(extra, "maxItems", (double)max_items);
  if (!remote_request_obj(h, "list_files", extra, &line, err_msg)) goto done;
  resp = cJSON_Parse(line);
  if (resp == NULL) {
    if (err_msg != NULL) *err_msg = xstrdup("remote returned invalid JSON");
    goto done;
  }
  if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(resp, "ok"))) {
    cJSON* ev = cJSON_GetObjectItemCaseSensitive(resp, "error");
    if (err_msg != NULL)
      *err_msg = xstrdup(cJSON_IsString(ev) && ev->valuestring != NULL ? ev->valuestring
                                                                       : "list_files failed");
    goto done;
  }
  if (out_truncated != NULL &&
      cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(resp, "truncated"))) {
    *out_truncated = TRUE;
  }
  {
    cJSON* arr = cJSON_GetObjectItemCaseSensitive(resp, "items");
    int32_t total = cJSON_IsArray(arr) ? cJSON_GetArraySize(arr) : 0;
    if (total > 0) {
      cJSON* it = NULL;
      items = (remote_file_item_t*)TKMEM_ZALLOCN(remote_file_item_t, total);
      if (items == NULL) goto done;
      cJSON_ArrayForEach(it, arr) {
        cJSON* pv = cJSON_GetObjectItemCaseSensitive(it, "p");
        cJSON* dv = cJSON_GetObjectItemCaseSensitive(it, "d");
        if (!cJSON_IsString(pv) || pv->valuestring == NULL || pv->valuestring[0] == '\0') continue;
        items[count].path = xstrdup(pv->valuestring);
        items[count].is_dir = (cJSON_IsNumber(dv) && dv->valuedouble != 0) || cJSON_IsTrue(dv);
        if (items[count].path != NULL) count++;
      }
    }
  }
  if (out_items != NULL) {
    *out_items = items;
    items = NULL;
  }
  if (out_n != NULL) *out_n = count;
  ok = TRUE;

done:
  remote_files_free(items, count);
  TKMEM_FREE(line);
  cJSON_Delete(resp);
  cJSON_Delete(extra);
  return ok;
}

static char* remote_base64_encode(const uint8_t* data, size_t len) {
  static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  size_t out_len;
  char* out;
  size_t i = 0, o = 0;
  if (data == NULL || len == 0) return NULL;
  out_len = ((len + 2) / 3) * 4;
  out = (char*)TKMEM_ALLOC(out_len + 1);
  if (out == NULL) return NULL;
  while (i < len) {
    uint32_t a = data[i++];
    uint32_t b = (i < len) ? data[i++] : 0;
    uint32_t c = (i < len) ? data[i++] : 0;
    uint32_t triple = (a << 16) | (b << 8) | c;
    out[o++] = tbl[(triple >> 18) & 0x3F];
    out[o++] = tbl[(triple >> 12) & 0x3F];
    out[o++] = tbl[(triple >> 6) & 0x3F];
    out[o++] = tbl[triple & 0x3F];
  }
  if (len % 3 == 1) {
    out[out_len - 1] = '=';
    out[out_len - 2] = '=';
  } else if (len % 3 == 2) {
    out[out_len - 1] = '=';
  }
  out[out_len] = '\0';
  return out;
}

bool_t remote_upload_attachment(const remote_host_t* h, const char* cwd, const char* session_path,
                                const char* local_path, char** out_remote_path, char** err_msg) {
  size_t raw_len = 0;
  char* raw = NULL;
  char* b64 = NULL;
  cJSON* extra = NULL;
  cJSON* resp = NULL;
  char* line = NULL;
  bool_t ok = FALSE;
  if (out_remote_path != NULL) *out_remote_path = NULL;
  if (err_msg != NULL) *err_msg = NULL;
  if (h == NULL || local_path == NULL || local_path[0] == '\0') {
    if (err_msg != NULL) *err_msg = xstrdup("empty attachment path");
    return FALSE;
  }
  raw = read_file_all(local_path, &raw_len);
  if (raw == NULL || raw_len == 0) {
    if (err_msg != NULL) *err_msg = xstrdupf("cannot read local attachment: %s", local_path);
    goto done;
  }
  if (raw_len > 12u * 1024u * 1024u) {
    if (err_msg != NULL) *err_msg = xstrdup("attachment exceeds 12MB limit");
    goto done;
  }
  b64 = remote_base64_encode((const uint8_t*)raw, raw_len);
  TKMEM_FREE(raw);
  raw = NULL;
  if (b64 == NULL) {
    if (err_msg != NULL) *err_msg = xstrdup("out of memory");
    goto done;
  }
  extra = cJSON_CreateObject();
  if (extra == NULL) goto done;
  cJSON_AddStringToObject(extra, "name", dir_basename(local_path));
  cJSON_AddStringToObject(extra, "data", b64);
  if (cwd != NULL && cwd[0] != '\0') cJSON_AddStringToObject(extra, "cwd", cwd);
  if (session_path != NULL && session_path[0] != '\0') {
    cJSON_AddStringToObject(extra, "sessionPath", session_path);
  }
  TKMEM_FREE(b64);
  b64 = NULL;
  if (!remote_request_obj(h, "upload_attachment", extra, &line, err_msg)) goto done;
  resp = cJSON_Parse(line);
  if (resp == NULL) {
    if (err_msg != NULL) *err_msg = xstrdup("remote returned invalid JSON");
    goto done;
  }
  if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(resp, "ok"))) {
    cJSON* ev = cJSON_GetObjectItemCaseSensitive(resp, "error");
    if (err_msg != NULL)
      *err_msg = xstrdup(cJSON_IsString(ev) && ev->valuestring != NULL ? ev->valuestring
                                                                       : "upload_attachment failed");
    goto done;
  }
  {
    cJSON* pv = cJSON_GetObjectItemCaseSensitive(resp, "path");
    if (!cJSON_IsString(pv) || pv->valuestring == NULL || pv->valuestring[0] == '\0') {
      if (err_msg != NULL) *err_msg = xstrdup("remote did not return uploaded path");
      goto done;
    }
    if (out_remote_path != NULL) *out_remote_path = xstrdup(pv->valuestring);
  }
  ok = TRUE;

done:
  TKMEM_FREE(raw);
  TKMEM_FREE(b64);
  TKMEM_FREE(line);
  cJSON_Delete(resp);
  cJSON_Delete(extra);
  return ok;
}

bool_t remote_hosts_save(char** err_msg) {
  char* path;
  char* parent;
  cJSON* arr;
  char* text;
  bool_t ok;
  int32_t i;
  if (err_msg != NULL) *err_msg = NULL;
  path = remote_hosts_config_path();
  if (path == NULL) {
    if (err_msg != NULL) *err_msg = xstrdup("无法确定 hosts.json 路径");
    return FALSE;
  }
  parent = path_parent(path);
  if (parent != NULL) {
    path_ensure_dir(parent);
    TKMEM_FREE(parent);
  }
  arr = cJSON_CreateArray();
  if (arr == NULL) {
    TKMEM_FREE(path);
    return FALSE;
  }
  for (i = 0; i < s_hosts_n; i++) {
    cJSON* o = cJSON_CreateObject();
    if (o == NULL) continue;
    cJSON_AddStringToObject(o, "name", s_hosts[i].name == NULL ? "" : s_hosts[i].name);
    cJSON_AddStringToObject(o, "host", s_hosts[i].host == NULL ? "" : s_hosts[i].host);
    cJSON_AddNumberToObject(o, "port", s_hosts[i].port > 0 ? s_hosts[i].port : REMOTE_DEFAULT_PORT);
    if (s_hosts[i].token != NULL && s_hosts[i].token[0] != '\0')
      cJSON_AddStringToObject(o, "token", s_hosts[i].token);
    cJSON_AddItemToArray(arr, o);
  }
  text = cJSON_Print(arr);
  cJSON_Delete(arr);
  if (text == NULL) {
    TKMEM_FREE(path);
    return FALSE;
  }
  ok = write_file_all(path, text, strlen(text));
  if (!ok && err_msg != NULL) *err_msg = xstrdupf("写入配置失败：%s", path);
  cJSON_free(text);
  TKMEM_FREE(path);
  return ok;
}

bool_t remote_host_upsert(const char* old_name, const char* name, const char* host, int32_t port,
                          const char* token, char** err_msg) {
  int32_t i, found = -1;
  remote_host_t* h = NULL;
  if (err_msg != NULL) *err_msg = NULL;
  if (name == NULL || name[0] == '\0' || host == NULL || host[0] == '\0') {
    if (err_msg != NULL) *err_msg = xstrdup("主机名和地址不能为空");
    return FALSE;
  }
  remote_hosts_ensure();
  for (i = 0; i < s_hosts_n; i++) {
    if (old_name != NULL && old_name[0] != '\0' && tk_str_eq(s_hosts[i].name, old_name)) found = i;
    if (!tk_str_eq(s_hosts[i].name, name)) continue;
    if (found != i) {
      if (err_msg != NULL) *err_msg = xstrdupf("主机名已存在：%s", name);
      return FALSE;
    }
  }
  if (found >= 0) {
    h = &s_hosts[found];
    TKMEM_FREE(h->name);
    TKMEM_FREE(h->host);
    TKMEM_FREE(h->token);
  } else {
    remote_host_t* nh = (remote_host_t*)TKMEM_REALLOC(
        s_hosts, sizeof(remote_host_t) * (size_t)(s_hosts_n + 1));
    if (nh == NULL) return FALSE;
    s_hosts = nh;
    h = &s_hosts[s_hosts_n++];
    memset(h, 0, sizeof(*h));
  }
  h->name = xstrdup(name);
  h->host = xstrdup(host);
  h->port = port > 0 ? port : REMOTE_DEFAULT_PORT;
  h->token = (token != NULL && token[0] != '\0') ? xstrdup(token) : NULL;
  if (!remote_hosts_save(err_msg)) return FALSE;
  return TRUE;
}

bool_t remote_host_remove(const char* name, char** err_msg) {
  int32_t i, idx = -1;
  if (err_msg != NULL) *err_msg = NULL;
  if (name == NULL) return FALSE;
  remote_hosts_ensure();
  for (i = 0; i < s_hosts_n; i++) {
    if (tk_str_eq(s_hosts[i].name, name)) {
      idx = i;
      break;
    }
  }
  if (idx < 0) return TRUE;
  host_free(&s_hosts[idx]);
  for (i = idx; i + 1 < s_hosts_n; i++) s_hosts[i] = s_hosts[i + 1];
  s_hosts_n--;
  memset(&s_hosts[s_hosts_n], 0, sizeof(remote_host_t));
  return remote_hosts_save(err_msg);
}

#ifndef PIGUI_WEB_CLIENT
bool_t remote_merge_catalog_host(catalog_t* c, const remote_host_t* h) {
  char* line = NULL;
  char* err = NULL;
  cJSON* resp;
  cJSON* okv;
  cJSON* projects;
  bool_t any = FALSE;
  if (c == NULL || h == NULL) return FALSE;
  if (!remote_request_obj(h, "list_sessions", NULL, &line, &err)) {
    log_warn("piGui: 远程主机 %s 不可用：%s\n", h->name == NULL ? "?" : h->name,
             err == NULL ? "?" : err);
    TKMEM_FREE(err);
    TKMEM_FREE(line);
    return FALSE;
  }
  resp = cJSON_Parse(line);
  TKMEM_FREE(line);
  if (resp == NULL) return FALSE;
  okv = cJSON_GetObjectItemCaseSensitive(resp, "ok");
  projects = cJSON_GetObjectItemCaseSensitive(resp, "projects");
  if (!cJSON_IsTrue(okv) || !cJSON_IsArray(projects)) {
    cJSON_Delete(resp);
    return FALSE;
  }
  any = TRUE;
  {
    cJSON* pj = NULL;
    cJSON_ArrayForEach(pj, projects) {
      const char* dir = NULL;
      cJSON* v = cJSON_GetObjectItemCaseSensitive(pj, "dir");
      if (cJSON_IsString(v)) dir = v->valuestring;
      if (dir == NULL || dir[0] == '\0') continue;
      {
        project_t* proj = catalog_add_project_host(c, dir, h->name);
        cJSON* ss = cJSON_GetObjectItemCaseSensitive(pj, "sessions");
        cJSON* si = NULL;
        if (proj == NULL) continue;
        cJSON_ArrayForEach(si, ss) {
          const char* p = NULL;
          const char* id = NULL;
          const char* cwd = NULL;
          const char* title = NULL;
          const char* agent_kind = NULL;
          int64_t mtime = 0;
          bool_t damaged = FALSE;
          if (!cJSON_IsObject(si)) continue;
          v = cJSON_GetObjectItemCaseSensitive(si, "path");
          if (cJSON_IsString(v)) p = v->valuestring;
          v = cJSON_GetObjectItemCaseSensitive(si, "id");
          if (cJSON_IsString(v)) id = v->valuestring;
          v = cJSON_GetObjectItemCaseSensitive(si, "cwd");
          if (cJSON_IsString(v)) cwd = v->valuestring;
          v = cJSON_GetObjectItemCaseSensitive(si, "title");
          if (cJSON_IsString(v)) title = v->valuestring;
          v = cJSON_GetObjectItemCaseSensitive(si, "mtime_ms");
          if (cJSON_IsNumber(v)) mtime = (int64_t)v->valuedouble;
          v = cJSON_GetObjectItemCaseSensitive(si, "damaged");
          if (cJSON_IsTrue(v)) damaged = TRUE;
          v = cJSON_GetObjectItemCaseSensitive(si, "agent_kind");
          if (cJSON_IsString(v)) agent_kind = v->valuestring;
          if (p != NULL && p[0] != '\0') {
            catalog_add_remote_session_ex2(proj, p, id, cwd == NULL ? dir : cwd, title, mtime,
                                           damaged, agent_kind);
          }
        }
      }
    }
  }
  cJSON_Delete(resp);
  return any;
}

bool_t remote_merge_catalog(catalog_t* c) {
  int32_t hi, nhosts;
  bool_t any = FALSE;
  if (c == NULL) return FALSE;
  remote_hosts_ensure();
  nhosts = s_hosts_n;
  for (hi = 0; hi < nhosts; hi++) {
    if (remote_merge_catalog_host(c, &s_hosts[hi])) any = TRUE;
  }
  if (any) {
    int32_t i, j, total = 0;
    for (i = 0; i < c->n; i++) {
      for (j = 0; j < c->v[i]->n; j++) total++;
    }
    c->total = total;
  }
  return any;
}
#endif /* PIGUI_WEB_CLIENT */

/* ==================== LAN discovery (mDNS) ==================== */

#ifdef PIGUI_WEB_CLIENT
int32_t remote_discover_lan(int32_t timeout_ms, remote_disc_t** out_list) {
  (void)timeout_ms;
  if (out_list != NULL) *out_list = NULL;
  return 0;
}

void remote_disc_list_free(remote_disc_t* list, int32_t n) {
  (void)list;
  (void)n;
}

bool_t remote_disc_is_local(const remote_disc_t* d) {
  (void)d;
  return FALSE;
}

bool_t remote_local_lan_ip(char* out, size_t cap) {
  if (out != NULL && cap > 0) tk_strncpy(out, "127.0.0.1", cap - 1);
  return FALSE;
}
#else
static void rsock_close(rsock_t fd) {
  if (fd == RSOCK_INVALID) return;
#ifdef _WIN32
  closesocket(fd);
#else
  close(fd);
#endif
}

#define REMOTE_MDNS_GROUP 0xE00000FBUL
#define REMOTE_MDNS_PORT 5353
#define REMOTE_MDNS_SERVICE "_pigui-agent._tcp.local"
#define REMOTE_MDNS_MAX_RECS 32
#define REMOTE_MDNS_MAX_ADDRS 64

typedef struct _mdns_rec_t {
  char instance[256];
  char target[256];
  char name[128];
  char ip[64];
  int32_t port;
} mdns_rec_t;

typedef struct _mdns_addr_t {
  char target[256];
  char ip[64];
} mdns_addr_t;

static bool_t mdns_str_endswith_ci(const char* s, const char* suffix) {
  size_t ls, lf;
  if (s == NULL || suffix == NULL) return FALSE;
  ls = strlen(s);
  lf = strlen(suffix);
  if (ls < lf) return FALSE;
  return tk_str_ieq(s + ls - lf, suffix) ? TRUE : FALSE;
}

static int32_t mdns_env_port(void) {
  char* e = platform_get_env("PIGUI_MDNS_PORT");
  int32_t p;
  if (e == NULL) return REMOTE_MDNS_PORT;
  p = atoi(e);
  TKMEM_FREE(e);
  return (p > 0 && p <= 65535) ? p : REMOTE_MDNS_PORT;
}

static int32_t mdns_put_name(unsigned char* buf, int32_t cap, int32_t off, const char* name) {
  const char* p = name;
  if (buf == NULL || name == NULL) return -1;
  while (*p != '\0') {
    const char* dot = strchr(p, '.');
    int32_t n = dot == NULL ? (int32_t)strlen(p) : (int32_t)(dot - p);
    if (n > 0) {
      if (n > 63 || off + 1 + n >= cap) return -1;
      buf[off++] = (unsigned char)n;
      memcpy(buf + off, p, (size_t)n);
      off += n;
    }
    if (dot == NULL) break;
    p = dot + 1;
  }
  if (off + 1 > cap) return -1;
  buf[off++] = 0;
  return off;
}

static bool_t mdns_read_name(const unsigned char* buf, int32_t len, int32_t* off, char* out,
                             int32_t cap) {
  int32_t pos = off == NULL ? 0 : *off;
  int32_t next = pos;
  int32_t outlen = 0;
  int32_t guard = 0;
  bool_t jumped = FALSE;
  if (buf == NULL || off == NULL) return FALSE;
  while (pos < len && guard++ < 128) {
    unsigned char c = buf[pos];
    if (c == 0) {
      if (!jumped) next = pos + 1;
      if (out != NULL && cap > 0) out[outlen] = '\0';
      *off = next;
      return TRUE;
    }
    if ((c & 0xC0) == 0xC0) {
      int32_t ptr;
      if (pos + 1 >= len) return FALSE;
      ptr = ((int32_t)(c & 0x3F) << 8) | (int32_t)buf[pos + 1];
      if (ptr >= len) return FALSE;
      if (!jumped) {
        next = pos + 2;
        jumped = TRUE;
      }
      pos = ptr;
      continue;
    }
    if (c & 0xC0) return FALSE;
    pos++;
    if (pos + (int32_t)c > len) return FALSE;
    if (out != NULL && cap > 0) {
      int32_t add = outlen > 0 ? 1 : 0;
      if (outlen + add + (int32_t)c + 1 < cap) {
        if (add) out[outlen++] = '.';
        memcpy(out + outlen, buf + pos, c);
        outlen += (int32_t)c;
      }
    }
    pos += (int32_t)c;
  }
  return FALSE;
}

static mdns_rec_t* mdns_find_or_add(mdns_rec_t* recs, int32_t* n, const char* instance) {
  int32_t i;
  if (instance == NULL || instance[0] == '\0') return NULL;
  for (i = 0; i < *n; i++) {
    if (tk_str_ieq(recs[i].instance, instance)) return &recs[i];
  }
  if (*n >= REMOTE_MDNS_MAX_RECS) return NULL;
  memset(&recs[*n], 0, sizeof(recs[*n]));
  tk_strncpy(recs[*n].instance, instance, sizeof(recs[*n].instance) - 1);
  (*n)++;
  return &recs[*n - 1];
}

static void mdns_add_addr(mdns_addr_t* addrs, int32_t* n, const char* target, const char* ip) {
  int32_t i;
  if (target == NULL || target[0] == '\0' || ip == NULL || ip[0] == '\0') return;
  for (i = 0; i < *n; i++) {
    if (tk_str_ieq(addrs[i].target, target) && tk_str_eq(addrs[i].ip, ip)) return;
  }
  if (*n >= REMOTE_MDNS_MAX_ADDRS) return;
  memset(&addrs[*n], 0, sizeof(addrs[*n]));
  tk_strncpy(addrs[*n].target, target, sizeof(addrs[*n].target) - 1);
  tk_strncpy(addrs[*n].ip, ip, sizeof(addrs[*n].ip) - 1);
  (*n)++;
}

static void mdns_parse_txt(mdns_rec_t* rec, const unsigned char* buf, int32_t len) {
  int32_t off = 0;
  while (off < len) {
    int32_t slen = (int32_t)buf[off++];
    const char* s;
    if (slen <= 0 || off + slen > len) break;
    s = (const char*)(buf + off);
    if (slen > 5 && strncmp(s, "name=", 5) == 0) {
      int32_t n = slen - 5;
      if (n >= (int32_t)sizeof(rec->name)) n = (int32_t)sizeof(rec->name) - 1;
      memcpy(rec->name, s + 5, (size_t)n);
      rec->name[n] = '\0';
    }
    off += slen;
  }
}

static void mdns_parse_packet(const unsigned char* buf, int32_t len, mdns_rec_t* recs,
                              int32_t* rec_n, mdns_addr_t* addrs, int32_t* addr_n) {
  int32_t qd, an, ns, ar, total, i, off = 12;
  if (buf == NULL || len < 12) return;
  qd = ((int32_t)buf[4] << 8) | buf[5];
  an = ((int32_t)buf[6] << 8) | buf[7];
  ns = ((int32_t)buf[8] << 8) | buf[9];
  ar = ((int32_t)buf[10] << 8) | buf[11];
  for (i = 0; i < qd; i++) {
    if (!mdns_read_name(buf, len, &off, NULL, 0)) return;
    if (off + 4 > len) return;
    off += 4;
  }
  total = an + ns + ar;
  for (i = 0; i < total; i++) {
    char owner[256];
    int32_t type, cls, rdlen, rd;
    if (!mdns_read_name(buf, len, &off, owner, sizeof(owner))) return;
    if (off + 10 > len) return;
    type = ((int32_t)buf[off] << 8) | buf[off + 1];
    cls = ((int32_t)buf[off + 2] << 8) | buf[off + 3];
    rdlen = ((int32_t)buf[off + 8] << 8) | buf[off + 9];
    (void)cls;
    off += 10;
    if (rdlen < 0 || off + rdlen > len) return;
    rd = off;
    if (type == 12) {
      char instance[256];
      int32_t p = rd;
      if (mdns_read_name(buf, len, &p, instance, sizeof(instance)) &&
          mdns_str_endswith_ci(instance, "." REMOTE_MDNS_SERVICE)) {
        mdns_find_or_add(recs, rec_n, instance);
      }
    } else if (type == 33) {
      mdns_rec_t* rec;
      if (rdlen >= 6) {
        int32_t port = ((int32_t)buf[rd + 4] << 8) | buf[rd + 5];
        int32_t p = rd + 6;
        char target[256];
        if (mdns_read_name(buf, len, &p, target, sizeof(target))) {
          rec = mdns_find_or_add(recs, rec_n, owner);
          if (rec != NULL) {
            rec->port = port;
            tk_strncpy(rec->target, target, sizeof(rec->target) - 1);
          }
        }
      }
    } else if (type == 16) {
      mdns_rec_t* rec = mdns_find_or_add(recs, rec_n, owner);
      if (rec != NULL) mdns_parse_txt(rec, buf + rd, rdlen);
    } else if (type == 1 && rdlen == 4) {
      char ip[64];
      tk_snprintf(ip, sizeof(ip), "%u.%u.%u.%u", (unsigned)buf[rd], (unsigned)buf[rd + 1],
                  (unsigned)buf[rd + 2], (unsigned)buf[rd + 3]);
      mdns_add_addr(addrs, addr_n, owner, ip);
    }
    off = rd + rdlen;
  }
}

static int32_t mdns_query_packet(unsigned char* out, int32_t cap) {
  int32_t off = 12;
  if (out == NULL || cap < 64) return 0;
  memset(out, 0, 12);
  out[5] = 1; /* qdcount=1 */
  off = mdns_put_name(out, cap, off, REMOTE_MDNS_SERVICE);
  if (off < 0 || off + 4 > cap) return 0;
  out[off++] = 0;
  out[off++] = 12; /* PTR */
  out[off++] = 0x80;
  out[off++] = 0x01; /* class IN + QU */
  return off;
}

int32_t remote_discover_lan(int32_t timeout_ms, remote_disc_t** out_list) {
  rsock_t fd;
  struct sockaddr_in dst;
  struct sockaddr_in local;
  unsigned char query[256];
  int32_t qlen;
  mdns_rec_t recs[REMOTE_MDNS_MAX_RECS];
  mdns_addr_t addrs[REMOTE_MDNS_MAX_ADDRS];
  int32_t rec_n = 0, addr_n = 0, out_n = 0, i;
  int64_t start;
  bool_t sent_again = FALSE;
  int32_t port;
  if (out_list != NULL) *out_list = NULL;
  if (timeout_ms <= 0) timeout_ms = 800;
  if (timeout_ms > 5000) timeout_ms = 5000;
  port = mdns_env_port();
  memset(recs, 0, sizeof(recs));
  memset(addrs, 0, sizeof(addrs));
  qlen = mdns_query_packet(query, sizeof(query));
  if (qlen <= 0) return 0;
  fd = socket(AF_INET, SOCK_DGRAM, 0);
  if (fd == RSOCK_INVALID) return 0;
  memset(&local, 0, sizeof(local));
  local.sin_family = AF_INET;
  local.sin_addr.s_addr = htonl(INADDR_ANY);
  local.sin_port = 0;
  if (bind(fd, (struct sockaddr*)&local, sizeof(local)) != 0) {
    rsock_close(fd);
    return 0;
  }
  {
    int ttl = 255;
    int loop = 1;
#ifdef _WIN32
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, (const char*)&ttl, sizeof(ttl));
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_LOOP, (const char*)&loop, sizeof(loop));
#else
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop));
#endif
  }
  memset(&dst, 0, sizeof(dst));
  dst.sin_family = AF_INET;
  dst.sin_addr.s_addr = htonl(REMOTE_MDNS_GROUP);
  dst.sin_port = htons((unsigned short)port);
  sendto(fd, (const char*)query, qlen, 0, (struct sockaddr*)&dst, sizeof(dst));
  /* 同机也能发现：额外给回环地址单播一份，避免某些环境禁多播时本机测试/自发现失败 */
  {
    struct sockaddr_in loop;
    memset(&loop, 0, sizeof(loop));
    loop.sin_family = AF_INET;
    loop.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    loop.sin_port = htons((unsigned short)port);
    sendto(fd, (const char*)query, qlen, 0, (struct sockaddr*)&loop, sizeof(loop));
  }
  start = now_ms();
  while (now_ms() - start < timeout_ms) {
    int32_t elapsed = (int32_t)(now_ms() - start);
    int32_t wait_ms = timeout_ms - elapsed;
    fd_set rfds;
    struct timeval tv;
    int r;
    if (wait_ms > 100) wait_ms = 100;
    FD_ZERO(&rfds);
    FD_SET(fd, &rfds);
    tv.tv_sec = wait_ms / 1000;
    tv.tv_usec = (wait_ms % 1000) * 1000;
    r = select((int)fd + 1, &rfds, NULL, NULL, &tv);
    if (r > 0) {
      unsigned char pkt[4096];
      struct sockaddr_in from;
#ifdef _WIN32
      int fromlen = (int)sizeof(from);
#else
      socklen_t fromlen = sizeof(from);
#endif
      int n = (int)recvfrom(fd, (char*)pkt, (int)sizeof(pkt), 0, (struct sockaddr*)&from,
                            &fromlen);
      if (n > 0) mdns_parse_packet(pkt, (int32_t)n, recs, &rec_n, addrs, &addr_n);
    }
    if (!sent_again && now_ms() - start >= 250) {
      struct sockaddr_in loop;
      sendto(fd, (const char*)query, qlen, 0, (struct sockaddr*)&dst, sizeof(dst));
      memset(&loop, 0, sizeof(loop));
      loop.sin_family = AF_INET;
      loop.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      loop.sin_port = htons((unsigned short)port);
      sendto(fd, (const char*)query, qlen, 0, (struct sockaddr*)&loop, sizeof(loop));
      sent_again = TRUE;
    }
  }
  rsock_close(fd);
  if (rec_n > 0) {
    remote_disc_t* list = (remote_disc_t*)TKMEM_ZALLOCN(remote_disc_t, rec_n);
    if (list != NULL) {
      for (i = 0; i < rec_n; i++) {
        const char* ip = NULL;
        int32_t j;
        if (recs[i].port <= 0 || recs[i].target[0] == '\0') continue;
        for (j = 0; j < addr_n; j++) {
          if (tk_str_ieq(addrs[j].target, recs[i].target)) {
            if (ip == NULL) ip = addrs[j].ip;
            if (strncmp(addrs[j].ip, "127.", 4) != 0) {
              ip = addrs[j].ip;
              break;
            }
          }
        }
        if (ip == NULL) continue;
        {
          const char* nm = recs[i].name[0] != '\0' ? recs[i].name : recs[i].instance;
          char first[128];
          const char* dot = strchr(nm, '.');
          int32_t nlen = (int32_t)(dot == NULL ? strlen(nm) : (size_t)(dot - nm));
          if (nlen >= (int32_t)sizeof(first)) nlen = (int32_t)sizeof(first) - 1;
          memcpy(first, nm, (size_t)nlen);
          first[nlen] = '\0';
          list[out_n].name = xstrdup(first);
          list[out_n].host = xstrdup(ip);
          list[out_n].port = recs[i].port;
          out_n++;
        }
      }
      if (out_n == 0) {
        TKMEM_FREE(list);
        list = NULL;
      } else if (out_list != NULL) {
        *out_list = list;
      } else {
        remote_disc_list_free(list, out_n);
      }
    }
  }
  return out_n;
}

void remote_disc_list_free(remote_disc_t* list, int32_t n) {
  int32_t i;
  if (list == NULL) return;
  for (i = 0; i < n; i++) {
    TKMEM_FREE(list[i].name);
    TKMEM_FREE(list[i].host);
  }
  TKMEM_FREE(list);
}

static bool_t remote_is_loopback_host(const char* host) {
  if (host == NULL) return FALSE;
  if (strncmp(host, "127.", 4) == 0) return TRUE;
  if (tk_str_ieq(host, "localhost") || tk_str_eq(host, "::1")) return TRUE;
  return FALSE;
}

static bool_t remote_local_hostname(char* out, int32_t cap) {
  char buf[256];
  if (out == NULL || cap <= 0) return FALSE;
  out[0] = '\0';
#ifdef _WIN32
  if (gethostname(buf, (int)sizeof(buf)) != 0) return FALSE;
#else
  if (gethostname(buf, sizeof(buf)) != 0) return FALSE;
#endif
  buf[sizeof(buf) - 1] = '\0';
  tk_strncpy(out, buf, (size_t)cap - 1);
  return TRUE;
}

static bool_t remote_is_local_ip(const char* ip) {
  char hn[256];
  struct addrinfo hints;
  struct addrinfo* res = NULL;
  struct addrinfo* ai;
  bool_t found = FALSE;
  if (ip == NULL || ip[0] == '\0') return FALSE;
  if (!remote_local_hostname(hn, sizeof(hn))) return FALSE;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  if (getaddrinfo(hn, NULL, &hints, &res) != 0 || res == NULL) return FALSE;
  for (ai = res; ai != NULL; ai = ai->ai_next) {
    char hostbuf[128];
#ifdef _WIN32
    if (getnameinfo(ai->ai_addr, (int)ai->ai_addrlen, hostbuf, sizeof(hostbuf), NULL, 0,
                    NI_NUMERICHOST) == 0 &&
        tk_str_eq(hostbuf, ip)) {
#else
    if (getnameinfo(ai->ai_addr, ai->ai_addrlen, hostbuf, sizeof(hostbuf), NULL, 0,
                    NI_NUMERICHOST) == 0 &&
        tk_str_eq(hostbuf, ip)) {
#endif
      found = TRUE;
      break;
    }
  }
  freeaddrinfo(res);
  return found;
}

bool_t remote_disc_is_local(const remote_disc_t* d) {
  char hn[256];
  if (d == NULL) return FALSE;
  if (remote_is_loopback_host(d->host)) return TRUE;
  if (remote_local_hostname(hn, sizeof(hn))) {
    if (d->name != NULL && d->name[0] != '\0' && tk_str_ieq(d->name, hn)) return TRUE;
  }
  if (remote_is_local_ip(d->host)) return TRUE;
  return FALSE;
}

static int32_t remote_lan_ip_score(const char* ip) {
  int a = 0, b = 0, c = 0, d = 0;
  if (ip == NULL || ip[0] == '\0') return -1;
  if (sscanf(ip, "%d.%d.%d.%d", &a, &b, &c, &d) != 4) return -1;
  if (a == 0 || a == 127) return -1;
  if (a == 169 && b == 254) return -1;       /* APIPA link-local */
  if (a == 198 && (b == 18 || b == 19)) return -1; /* RFC 2544 / VPN TUN (Clash/Mihomo 等) */
  if (a == 192 && b == 168) return 4;
  if (a == 10) return 3;
  if (a == 172 && b >= 16 && b <= 31) return 2;
  if (a == 100 && b >= 64 && b <= 127) return 1; /* CGNAT / Tailscale */
  return 1;
}

bool_t remote_local_lan_ip(char* out, size_t cap) {
  char best[64];
  int32_t best_score = -1;
  if (out == NULL || cap == 0) return FALSE;
  tk_strncpy(out, "127.0.0.1", cap - 1);
  best[0] = '\0';
  tk_websocket_global_init();

  /* 1. 优先用 UDP 路由查询（不发包）拿默认出口网卡 IP；若命中的是物理局域网（192.168/10）直接返回，
   *    否则记作候选并与主机网卡列表择优（避免 VPN/Clash TUN 198.18.x.x 或虚拟网卡覆盖真实 Wi-Fi IP）。 */
  {
    rsock_t fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd != RSOCK_INVALID) {
      struct sockaddr_in dst;
      struct sockaddr_in local;
#ifdef _WIN32
      int llen = (int)sizeof(local);
#else
      socklen_t llen = (socklen_t)sizeof(local);
#endif
      memset(&dst, 0, sizeof(dst));
      dst.sin_family = AF_INET;
      dst.sin_port = htons(53);
      dst.sin_addr.s_addr = htonl(0x08080808UL); /* 8.8.8.8 仅用于查内核路由表 */
      if (connect(fd, (struct sockaddr*)&dst, sizeof(dst)) == 0 &&
          getsockname(fd, (struct sockaddr*)&local, &llen) == 0) {
        char hostbuf[64];
        if (getnameinfo((struct sockaddr*)&local, llen, hostbuf, sizeof(hostbuf), NULL, 0,
                        NI_NUMERICHOST) == 0) {
          int32_t sc = remote_lan_ip_score(hostbuf);
          if (sc >= 3) {
            rsock_close(fd);
            tk_strncpy(out, hostbuf, cap - 1);
            return TRUE;
          }
          if (sc > best_score) {
            best_score = sc;
            tk_strncpy(best, hostbuf, sizeof(best) - 1);
          }
        }
      }
      rsock_close(fd);
    }
  }

  /* 2. 回退：枚举本机主机名对应的 IPv4 地址，优先选私有局域网网段 */
  {
    char hn[256];
    struct addrinfo hints;
    struct addrinfo* res = NULL;
    struct addrinfo* ai;
    if (remote_local_hostname(hn, sizeof(hn))) {
      memset(&hints, 0, sizeof(hints));
      hints.ai_family = AF_INET;
      hints.ai_socktype = SOCK_STREAM;
      if (getaddrinfo(hn, NULL, &hints, &res) == 0 && res != NULL) {
        for (ai = res; ai != NULL; ai = ai->ai_next) {
          char hostbuf[64];
          int32_t sc;
#ifdef _WIN32
          if (getnameinfo(ai->ai_addr, (int)ai->ai_addrlen, hostbuf, sizeof(hostbuf), NULL, 0,
                          NI_NUMERICHOST) != 0)
            continue;
#else
          if (getnameinfo(ai->ai_addr, ai->ai_addrlen, hostbuf, sizeof(hostbuf), NULL, 0,
                          NI_NUMERICHOST) != 0)
            continue;
#endif
          sc = remote_lan_ip_score(hostbuf);
          if (sc > best_score) {
            best_score = sc;
            tk_strncpy(best, hostbuf, sizeof(best) - 1);
          }
        }
        freeaddrinfo(res);
      }
    }
  }

  if (best_score > 0 && best[0] != '\0') {
    tk_strncpy(out, best, cap - 1);
    return TRUE;
  }
  return FALSE;
}
#endif /* PIGUI_WEB_CLIENT */

remote_conn_t* remote_connect_subscribe(const remote_host_t* h, const char* cwd,
                                        const char* session_path, int64_t from_seq,
                                        const char* client_id, char** err_msg) {
  remote_conn_t* c;
  cJSON* root;
  char* req;
  char* line;
  cJSON* resp;
  cJSON* tv;
  cJSON* opv;
  cJSON* okv;
  if (err_msg != NULL) *err_msg = NULL;
  if (h == NULL) return NULL;
  c = remote_conn_connect_secure(host_net_addr(h->host), h->port, h->token, err_msg);
  if (c == NULL) return NULL;

  if (client_id != NULL && client_id[0] != '\0') {
    tk_strncpy(c->client_id, client_id, sizeof(c->client_id) - 1);
  } else {
    uint8_t rnd[8];
    char hex[17];
    if (tk_crypto_random(rnd, sizeof(rnd)) == RET_OK) {
      conn_hex_encode(rnd, sizeof(rnd), hex);
      tk_snprintf(c->client_id, sizeof(c->client_id), "desktop-%s", hex);
    } else {
      tk_snprintf(c->client_id, sizeof(c->client_id), "desktop-%llu",
                  (unsigned long long)now_epoch_ms());
    }
  }

  root = cJSON_CreateObject();
  if (root == NULL) {
    remote_conn_close(c);
    return NULL;
  }
  cJSON_AddStringToObject(root, "type", "__agent");
  cJSON_AddStringToObject(root, "action", "subscribe");
  cJSON_AddStringToObject(root, "cwd", cwd == NULL ? "" : cwd);
  if (session_path != NULL && session_path[0] != '\0') {
    cJSON_AddStringToObject(root, "sessionPath", session_path);
  }
  cJSON_AddNumberToObject(root, "fromSeq", (double)(from_seq > 0 ? from_seq : 0));
  cJSON_AddStringToObject(root, "clientId", c->client_id);
  req = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  if (req == NULL) {
    remote_conn_close(c);
    return NULL;
  }
  if (!remote_conn_write_line(c, req, (int32_t)strlen(req))) {
    if (err_msg != NULL) *err_msg = xstrdup("发送 Hub subscribe 请求失败");
    cJSON_free(req);
    remote_conn_close(c);
    return NULL;
  }
  cJSON_free(req);

  line = conn_read_plain_line(c, REMOTE_LINE_TIMEOUT_MS, err_msg);
  if (line == NULL) {
    remote_conn_close(c);
    return NULL;
  }
  resp = cJSON_Parse(line);
  TKMEM_FREE(line);
  if (resp == NULL) {
    if (err_msg != NULL) *err_msg = xstrdup("Hub 返回的不是 JSON");
    remote_conn_close(c);
    return NULL;
  }
  tv = cJSON_GetObjectItemCaseSensitive(resp, "type");
  opv = cJSON_GetObjectItemCaseSensitive(resp, "op");
  okv = cJSON_GetObjectItemCaseSensitive(resp, "ok");
  if (!cJSON_IsString(tv) || !tk_str_eq(tv->valuestring, "__hub") || !cJSON_IsString(opv) ||
      !tk_str_eq(opv->valuestring, "hello") || !cJSON_IsTrue(okv)) {
    cJSON* ev = cJSON_GetObjectItemCaseSensitive(resp, "error");
    if (err_msg != NULL) {
      *err_msg = xstrdup(cJSON_IsString(ev) && ev->valuestring != NULL ? ev->valuestring
                                                                       : "Hub subscribe 失败");
    }
    cJSON_Delete(resp);
    remote_conn_close(c);
    return NULL;
  }
  {
    cJSON* sv = cJSON_GetObjectItemCaseSensitive(resp, "seq");
    cJSON* rv = cJSON_GetObjectItemCaseSensitive(resp, "needResync");
    if (cJSON_IsNumber(sv)) c->hub_seq = (int64_t)sv->valuedouble;
    c->need_resync = cJSON_IsTrue(rv) ? TRUE : FALSE;
  }
  cJSON_Delete(resp);

  c->hub_mode = TRUE;
  if (from_seq > 0 && c->need_resync) {
    static const char* kResync = "{\"type\":\"__hub_resync\"}\n";
    buf_append_ch(&(c->out_buf), &(c->out_len), &(c->out_cap), kResync, strlen(kResync));
  }
  conn_drain_hub_lines(c);
  return c;
}

remote_conn_t* remote_connect_open(const remote_host_t* h, const char* cwd,
                                   const char* session_path, char** err_msg) {
  return remote_connect_subscribe(h, cwd, session_path, 0, NULL, err_msg);
}

/**
 * \file remote.c
 * \brief 跨机器会话：远程 pigui-agent TCP 客户端与 hosts.json 配置加载。
 */
#include "remote.h"
#include "util.h"
#include "app_log.h"
#include <cJSON.h>
#include "tkc/log.h"
#include "tkc/crypto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

#define REMOTE_CONNECT_TIMEOUT_MS 3000
#define REMOTE_LINE_TIMEOUT_MS 8000

struct _remote_conn_t {
  rsock_t fd;
  char* buf;
  size_t len;
  size_t cap;
  bool_t closed;
  bool_t secure;
  uint8_t send_key[32];
  uint8_t recv_key[32];
  uint64_t send_seq;
  uint64_t recv_seq;
};

#define REMOTE_SECURE_MAX_FRAME (16u * 1024u * 1024u)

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
#ifdef _WIN32
  WSADATA wd;
  WSAStartup(MAKEWORD(2, 2), &wd);
#endif
  remote_hosts_reload();
}

void remote_global_shutdown(void) {
  int32_t i;
  for (i = 0; i < s_hosts_n; i++) host_free(&s_hosts[i]);
  TKMEM_FREE(s_hosts);
  s_hosts = NULL;
  s_hosts_n = 0;
  s_hosts_loaded = FALSE;
#ifdef _WIN32
  WSACleanup();
#endif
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

/* ==================== socket helpers ==================== */

/* host 字段允许写成 user@host（给 SSH 启动服务用）；TCP/ping 连接用 @ 后面的地址 */
static const char* host_net_addr(const char* host) {
  const char* at = host == NULL ? NULL : strrchr(host, '@');
  return (at != NULL && at[1] != '\0') ? at + 1 : host;
}

static void rsock_close(rsock_t fd) {
  if (fd == RSOCK_INVALID) return;
#ifdef _WIN32
  closesocket(fd);
#else
  close(fd);
#endif
}

static bool_t rsock_set_nonblock(rsock_t fd, bool_t on) {
#ifdef _WIN32
  u_long v = on ? 1 : 0;
  return ioctlsocket(fd, FIONBIO, &v) == 0 ? TRUE : FALSE;
#else
  int flags = fcntl(fd, F_GETFL, 0);
  if (flags < 0) return FALSE;
  if (on)
    flags |= O_NONBLOCK;
  else
    flags &= ~O_NONBLOCK;
  return fcntl(fd, F_SETFL, flags) == 0 ? TRUE : FALSE;
#endif
}

static bool_t rsock_wait(rsock_t fd, bool_t for_write, int32_t timeout_ms) {
  fd_set fds;
  struct timeval tv;
  int r;
  FD_ZERO(&fds);
  FD_SET(fd, &fds);
  tv.tv_sec = timeout_ms / 1000;
  tv.tv_usec = (timeout_ms % 1000) * 1000;
  r = select((int)fd + 1, for_write ? NULL : &fds, for_write ? &fds : NULL, NULL, &tv);
  return r > 0 ? TRUE : FALSE;
}

static rsock_t rsock_connect(const char* host, int32_t port, int32_t timeout_ms, char** err_msg) {
  struct addrinfo hints;
  struct addrinfo* res = NULL;
  char portstr[16];
  rsock_t out = RSOCK_INVALID;
  if (err_msg != NULL) *err_msg = NULL;
  if (host == NULL || host[0] == '\0') return RSOCK_INVALID;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  tk_snprintf(portstr, sizeof(portstr), "%d", (int)port);
  if (getaddrinfo(host, portstr, &hints, &res) != 0 || res == NULL) {
    if (err_msg != NULL) *err_msg = xstrdupf("无法解析远程主机 %s", host);
    return RSOCK_INVALID;
  }
  {
    struct addrinfo* ai = res;
    for (; ai != NULL; ai = ai->ai_next) {
      rsock_t fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
      int soerr = 0;
      if (fd == RSOCK_INVALID) continue;
#ifdef _WIN32
      int slen = (int)sizeof(soerr);
#else
      socklen_t slen = sizeof(soerr);
#endif
      rsock_set_nonblock(fd, TRUE);
      if (connect(fd, ai->ai_addr, (int)ai->ai_addrlen) == 0) {
        rsock_set_nonblock(fd, FALSE);
        out = fd;
        break;
      }
      if (rsock_wait(fd, TRUE, timeout_ms)) {
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, (char*)&soerr, &slen) == 0 && soerr == 0) {
          rsock_set_nonblock(fd, FALSE);
          out = fd;
          break;
        }
      }
      rsock_close(fd);
    }
  }
  freeaddrinfo(res);
  if (out == RSOCK_INVALID && err_msg != NULL) {
    *err_msg = xstrdupf("连不上远程 agent %s:%d", host, (int)port);
  }
  return out;
}

static remote_conn_t* conn_create(rsock_t fd) {
  remote_conn_t* c = TKMEM_ZALLOC(remote_conn_t);
  if (c == NULL) {
    rsock_close(fd);
    return NULL;
  }
  c->fd = fd;
  c->cap = 4096;
  c->buf = (char*)TKMEM_ALLOC(c->cap);
  if (c->buf == NULL) {
    rsock_close(fd);
    TKMEM_FREE(c);
    return NULL;
  }
  return c;
}

static bool_t conn_buf_append(remote_conn_t* c, const char* data, size_t n) {
  if (c->len + n > c->cap) {
    size_t ncap = c->cap == 0 ? 4096 : c->cap;
    char* nb;
    while (ncap < c->len + n) ncap *= 2;
    nb = (char*)TKMEM_REALLOC(c->buf, ncap);
    if (nb == NULL) return FALSE;
    c->buf = nb;
    c->cap = ncap;
  }
  memcpy(c->buf + c->len, data, n);
  c->len += n;
  return TRUE;
}

static bool_t conn_send_raw(remote_conn_t* c, const void* data, size_t len) {
  const char* p = (const char*)data;
  size_t off = 0;
  while (off < len) {
    int n = (int)send(c->fd, p + off, (int)(len - off), 0);
    if (n <= 0) {
#ifdef _WIN32
      int e = WSAGetLastError();
      if (e == WSAEWOULDBLOCK) {
        rsock_wait(c->fd, TRUE, 2000);
        continue;
      }
      if (e == WSAEINTR) continue;
#else
      if (errno == EINTR) continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        if (!rsock_wait(c->fd, TRUE, 2000)) return FALSE;
        continue;
      }
#endif
      return FALSE;
    }
    off += (size_t)n;
  }
  return TRUE;
}

static bool_t conn_read_exact(remote_conn_t* c, uint8_t* buf, size_t len, int32_t timeout_ms,
                              char** err_msg) {
  size_t off = 0;
  int64_t deadline = timeout_ms >= 0 ? now_ms() + timeout_ms : 0;
  while (off < len) {
    int n;
    if (timeout_ms >= 0) {
      int32_t left = (int32_t)(deadline - now_ms());
      if (left < 0) left = 0;
      if (!rsock_wait(c->fd, FALSE, left)) {
        if (err_msg != NULL) *err_msg = xstrdup("等待远程 agent 响应超时");
        return FALSE;
      }
    }
    n = (int)recv(c->fd, (char*)buf + off, (int)(len - off), 0);
    if (n > 0) {
      off += (size_t)n;
      continue;
    }
    if (n == 0) {
      if (err_msg != NULL) *err_msg = xstrdup("远程 agent 连接已断开");
      c->closed = TRUE;
      return FALSE;
    }
#ifdef _WIN32
    {
      int e = WSAGetLastError();
      if (e == WSAEINTR) continue;
      if (e == WSAEWOULDBLOCK) continue;
    }
#else
    if (errno == EINTR) continue;
    if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
#endif
    if (err_msg != NULL) *err_msg = xstrdup("读取远程 agent 响应失败");
    c->closed = TRUE;
    return FALSE;
  }
  return TRUE;
}

static void conn_seq_nonce(uint64_t seq, uint8_t nonce[12]) {
  int32_t i;
  memset(nonce, 0, 4);
  for (i = 0; i < 8; i++) {
    nonce[4 + i] = (uint8_t)((seq >> (56 - 8 * i)) & 0xFFu);
  }
}

static bool_t conn_send_secure(remote_conn_t* c, const uint8_t* plain, uint32_t plen) {
  uint32_t clen;
  uint8_t hdr[4];
  uint8_t nonce[12];
  uint8_t tag[16];
  uint8_t* frame;
  bool_t ok;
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
  ok = conn_send_raw(c, frame, (size_t)4 + clen);
  TKMEM_FREE(frame);
  return ok;
}

static bool_t conn_recv_secure_frame(remote_conn_t* c, int32_t timeout_ms, char** err_msg) {
  uint8_t hdr[4];
  uint32_t clen, plen;
  uint8_t* body = NULL;
  uint8_t* plain = NULL;
  uint8_t nonce[12];
  bool_t ok = FALSE;
  if (!conn_read_exact(c, hdr, 4, timeout_ms, err_msg)) return FALSE;
  clen = ((uint32_t)hdr[0] << 24) | ((uint32_t)hdr[1] << 16) | ((uint32_t)hdr[2] << 8) | hdr[3];
  if (clen < 16u || clen > REMOTE_SECURE_MAX_FRAME) {
    if (err_msg != NULL) *err_msg = xstrdup("远程加密帧长度非法");
    return FALSE;
  }
  body = (uint8_t*)TKMEM_ALLOC(clen);
  if (body == NULL) {
    if (err_msg != NULL) *err_msg = xstrdup("内存不足");
    return FALSE;
  }
  if (!conn_read_exact(c, body, clen, timeout_ms, err_msg)) {
    TKMEM_FREE(body);
    return FALSE;
  }
  plen = clen - 16u;
  plain = (uint8_t*)TKMEM_ALLOC(plen > 0 ? plen : 1);
  if (plain == NULL) {
    TKMEM_FREE(body);
    if (err_msg != NULL) *err_msg = xstrdup("内存不足");
    return FALSE;
  }
  conn_seq_nonce(c->recv_seq++, nonce);
  if (tk_crypto_aes_gcm_decrypt(c->recv_key, nonce, hdr, 4, body, plen, body + plen, plain) !=
      RET_OK) {
    if (err_msg != NULL) *err_msg = xstrdup("远程数据校验失败（加密密钥不一致或数据被篡改）");
    TKMEM_FREE(plain);
    TKMEM_FREE(body);
    c->closed = TRUE;
    return FALSE;
  }
  ok = conn_buf_append(c, (const char*)plain, plen);
  TKMEM_FREE(plain);
  TKMEM_FREE(body);
  return ok;
}

int32_t remote_conn_read(remote_conn_t* c, char* buf, int32_t cap) {
  if (c == NULL || buf == NULL || cap <= 0) return -1;
  if (c->len == 0 && !c->closed && c->secure) {
    while (c->len == 0 && !c->closed) {
      if (!conn_recv_secure_frame(c, -1, NULL)) return c->closed ? 0 : -1;
    }
  }
  if (c->len > 0) {
    size_t n = c->len < (size_t)cap ? c->len : (size_t)cap;
    memcpy(buf, c->buf, n);
    if (n < c->len) memmove(c->buf, c->buf + n, c->len - n);
    c->len -= n;
    return (int32_t)n;
  }
  if (c->closed) return 0;
  {
    int r = (int)recv(c->fd, buf, cap, 0);
    if (r > 0) return (int32_t)r;
    if (r == 0) {
      c->closed = TRUE;
      return 0;
    }
#ifdef _WIN32
    {
      int e = WSAGetLastError();
      if (e == WSAEINTR || e == WSAEWOULDBLOCK) return 0;
    }
#else
    if (errno == EINTR) return 0;
#endif
    c->closed = TRUE;
    return -1;
  }
}

bool_t remote_conn_write_line(remote_conn_t* c, const char* line, int32_t len) {
  size_t total;
  char* buf;
  if (c == NULL || line == NULL || len < 0 || c->closed) return FALSE;
  total = (size_t)len + 1;
  buf = (char*)TKMEM_ALLOC(total + 1);
  if (buf == NULL) return FALSE;
  memcpy(buf, line, (size_t)len);
  buf[len] = '\n';
  buf[len + 1] = '\0';
  if (c->secure) {
    bool_t ok = conn_send_secure(c, (const uint8_t*)buf, (uint32_t)total);
    TKMEM_FREE(buf);
    return ok;
  }
  {
    bool_t ok = conn_send_raw(c, buf, total);
    TKMEM_FREE(buf);
    return ok;
  }
}

static char* conn_read_line(remote_conn_t* c, int32_t timeout_ms, char** err_msg) {
  char* line = NULL;
  if (err_msg != NULL) *err_msg = NULL;
  for (;;) {
    size_t i;
    for (i = 0; i < c->len; i++) {
      if (c->buf[i] == '\n') {
        size_t l = i;
        if (l > 0 && c->buf[l - 1] == '\r') l--;
        line = xstrndup(c->buf, l);
        {
          size_t rest = c->len - (i + 1);
          if (rest > 0) memmove(c->buf, c->buf + i + 1, rest);
          c->len = rest;
        }
        return line;
      }
    }
    if (c->secure) {
      if (!conn_recv_secure_frame(c, timeout_ms, err_msg)) return NULL;
    } else {
      if (timeout_ms >= 0 && !rsock_wait(c->fd, FALSE, timeout_ms)) {
        if (err_msg != NULL) *err_msg = xstrdup("等待远程 agent 响应超时");
        return NULL;
      }
      {
        char chunk[4096];
        int n = (int)recv(c->fd, chunk, (int)sizeof(chunk), 0);
        if (n <= 0) {
          if (err_msg != NULL) *err_msg = xstrdup("远程 agent 连接已断开");
          c->closed = TRUE;
          return NULL;
        }
        if (!conn_buf_append(c, chunk, (size_t)n)) {
          if (err_msg != NULL) *err_msg = xstrdup("内存不足");
          return NULL;
        }
      }
    }
  }
}

void remote_conn_shutdown(remote_conn_t* c) {
  if (c == NULL || c->fd == RSOCK_INVALID) return;
#ifdef _WIN32
  shutdown(c->fd, SD_BOTH);
#else
  shutdown(c->fd, SHUT_RDWR);
#endif
}

void remote_conn_close(remote_conn_t* c) {
  if (c == NULL) return;
  if (c->fd != RSOCK_INVALID) {
    remote_conn_shutdown(c);
    rsock_close(c->fd);
    c->fd = RSOCK_INVALID;
  }
  TKMEM_FREE(c->buf);
  c->buf = NULL;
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
  char* resp = NULL;
  const char* rest;
  const char* sp;
  if (tk_crypto_random(cnonce, sizeof(cnonce)) != RET_OK) {
    if (err_msg != NULL) *err_msg = xstrdup("无法生成随机数");
    return FALSE;
  }
  conn_hex_encode(cnonce, sizeof(cnonce), chex);
  conn_master_key(token, master);
  tk_snprintf(line, sizeof(line), "PIGUI2 %s\n", chex);
  if (!conn_send_raw(c, line, strlen(line))) {
    if (err_msg != NULL) *err_msg = xstrdup("发送加密握手失败");
    return FALSE;
  }
  resp = conn_read_line(c, REMOTE_LINE_TIMEOUT_MS, err_msg);
  if (resp == NULL) {
    if (err_msg != NULL) {
      TKMEM_FREE(*err_msg);
      *err_msg = xstrdup("远程 agent 未完成加密握手（请确认远端运行新版 pigui-agent.js、端口可达）");
    }
    return FALSE;
  }
  if (strncmp(resp, "PIGUI2-OK ", 10) != 0) {
    if (err_msg != NULL)
      *err_msg = xstrdup("远程 agent 不支持加密连接（版本过旧？）");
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
  tk_snprintf(line, sizeof(line), "PIGUI2-AUTH %s\n", proof_hex);
  if (!conn_send_raw(c, line, strlen(line))) {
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
  rsock_t fd = rsock_connect(host, port, REMOTE_CONNECT_TIMEOUT_MS, err_msg);
  remote_conn_t* c;
  if (fd == RSOCK_INVALID) return NULL;
  c = conn_create(fd);
  if (c == NULL) return NULL;
  if (!conn_secure_handshake(c, token, err_msg)) {
    remote_conn_close(c);
    return NULL;
  }
  return c;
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
  if (h->token != NULL && h->token[0] != '\0') cJSON_AddStringToObject(root, "token", h->token);
  if (extra != NULL) {
    cJSON* it = NULL;
    cJSON_ArrayForEach(it, extra) {
      char* key = it->string;
      if (key != NULL) {
        char* dup = cJSON_PrintUnformatted(it);
        cJSON* copy = dup != NULL ? cJSON_Parse(dup) : NULL;
        TKMEM_FREE(dup);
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
    TKMEM_FREE(req);
    return FALSE;
  }
  if (!remote_conn_write_line(c, req, (int32_t)strlen(req))) {
    if (err_msg != NULL) *err_msg = xstrdup("发送远程请求失败");
    TKMEM_FREE(req);
    remote_conn_close(c);
    return FALSE;
  }
  TKMEM_FREE(req);
  line = conn_read_line(c, REMOTE_LINE_TIMEOUT_MS, err_msg);
  remote_conn_close(c);
  if (line == NULL) return FALSE;
  if (out_line != NULL)
    *out_line = line;
  else
    TKMEM_FREE(line);
  return TRUE;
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
          *out_info = xstrdupf("agent v%d · %s · %s@%s\nsessions: %s", (int)ver, os, un, hn, root);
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
          int64_t mtime = 0;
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
          if (p != NULL && p[0] != '\0') {
            catalog_add_remote_session(proj, p, id, cwd == NULL ? dir : cwd, title, mtime);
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

/* ==================== LAN discovery (mDNS) ==================== */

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

remote_conn_t* remote_connect_open(const remote_host_t* h, const char* cwd,
                                   const char* session_path, char** err_msg) {
  remote_conn_t* c;
  cJSON* root;
  char* req;
  char* line;
  cJSON* resp;
  cJSON* okv;
  if (err_msg != NULL) *err_msg = NULL;
  if (h == NULL) return NULL;
  c = remote_conn_connect_secure(host_net_addr(h->host), h->port, h->token, err_msg);
  if (c == NULL) return NULL;
  root = cJSON_CreateObject();
  if (root == NULL) {
    remote_conn_close(c);
    return NULL;
  }
  cJSON_AddStringToObject(root, "type", "__agent");
  cJSON_AddStringToObject(root, "action", "open");
  if (h->token != NULL && h->token[0] != '\0') cJSON_AddStringToObject(root, "token", h->token);
  cJSON_AddStringToObject(root, "cwd", cwd == NULL ? "" : cwd);
  if (session_path != NULL && session_path[0] != '\0')
    cJSON_AddStringToObject(root, "sessionPath", session_path);
  req = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  if (req == NULL) {
    remote_conn_close(c);
    return NULL;
  }
  if (!remote_conn_write_line(c, req, (int32_t)strlen(req))) {
    if (err_msg != NULL) *err_msg = xstrdup("发送远程 open 请求失败");
    TKMEM_FREE(req);
    remote_conn_close(c);
    return NULL;
  }
  TKMEM_FREE(req);
  line = conn_read_line(c, REMOTE_LINE_TIMEOUT_MS, err_msg);
  if (line == NULL) {
    remote_conn_close(c);
    return NULL;
  }
  resp = cJSON_Parse(line);
  TKMEM_FREE(line);
  if (resp == NULL) {
    if (err_msg != NULL) *err_msg = xstrdup("远程 agent 返回的不是 JSON");
    remote_conn_close(c);
    return NULL;
  }
  okv = cJSON_GetObjectItemCaseSensitive(resp, "ok");
  if (!cJSON_IsTrue(okv)) {
    cJSON* ev = cJSON_GetObjectItemCaseSensitive(resp, "error");
    if (err_msg != NULL)
      *err_msg = xstrdup(cJSON_IsString(ev) && ev->valuestring != NULL ? ev->valuestring
                                                                       : "远程 open 失败");
    cJSON_Delete(resp);
    remote_conn_close(c);
    return NULL;
  }
  cJSON_Delete(resp);
  return c;
}

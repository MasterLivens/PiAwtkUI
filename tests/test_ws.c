/**
 * \file test_ws.c
 * \brief WebSocket (RFC6455) / SHA-1 / Hub 协议编解码与 C 客户端集成测试。
 */
#include "test.h"
#include "remote.h"
#include "qrcode.h"
#include "pi_launch.h"
#include "tkc/crypto.h"
#include "tkc/process.h"
#include "tkc/websocket.h"
#include <cJSON.h>

static void hex_encode(const uint8_t* in, size_t len, char* out) {
  static const char* kHex = "0123456789abcdef";
  size_t i;
  for (i = 0; i < len; i++) {
    out[i * 2] = kHex[(in[i] >> 4) & 0xF];
    out[i * 2 + 1] = kHex[in[i] & 0xF];
  }
  out[len * 2] = '\0';
}

static void test_sha1_and_accept(void) {
  uint8_t digest[20];
  char hex[41];
  char* accept;

  TEST_ASSERT_INT_EQ(tk_crypto_sha1((const uint8_t*)"", 0, digest), RET_OK);
  hex_encode(digest, 20, hex);
  TEST_ASSERT_STR_EQ(hex, "da39a3ee5e6b4b0d3255bfef95601890afd80709");

  TEST_ASSERT_INT_EQ(tk_crypto_sha1((const uint8_t*)"abc", 3, digest), RET_OK);
  hex_encode(digest, 20, hex);
  TEST_ASSERT_STR_EQ(hex, "a9993e364706816aba3e25717850c26c9cd0d89d");

  {
    const char* s = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    TEST_ASSERT_INT_EQ(tk_crypto_sha1((const uint8_t*)s, (uint32_t)strlen(s), digest), RET_OK);
    hex_encode(digest, 20, hex);
    TEST_ASSERT_STR_EQ(hex, "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
  }

  /* RFC6455 1.3 官方示例向量 */
  accept = tk_websocket_accept_key("dGhlIHNhbXBsZSBub25jZQ==");
  TEST_ASSERT_NOT_NULL(accept);
  TEST_ASSERT_STR_EQ(accept, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
  TKMEM_FREE(accept);
}

static void test_ws_frames(void) {
  const uint8_t mask[4] = {0x37, 0xFA, 0x21, 0x3D};

  /* 1. 7-bit 长度，带 mask（RFC6455 文本帧） */
  {
    const char* msg = "Hello WebSocket";
    uint32_t flen = 0;
    uint8_t* frame = tk_websocket_encode_frame(TK_WS_OP_TEXT, TRUE, mask, (const uint8_t*)msg,
                                               (uint32_t)strlen(msg), &flen);
    uint8_t op = 0;
    bool_t fin = FALSE, masked = FALSE;
    uint8_t* pl = NULL;
    uint32_t plen = 0, consumed = 0;
    TEST_ASSERT_NOT_NULL(frame);
    TEST_ASSERT_INT_EQ(flen, 2 + 4 + strlen(msg));
    /* 半截帧应返回 0 */
    TEST_ASSERT_INT_EQ(tk_websocket_decode_frame(frame, flen - 1, &op, &fin, &masked, &pl, &plen,
                                                 &consumed),
                       0);
    TEST_ASSERT_INT_EQ(tk_websocket_decode_frame(frame, flen, &op, &fin, &masked, &pl, &plen,
                                                 &consumed),
                       1);
    TEST_ASSERT_INT_EQ(op, TK_WS_OP_TEXT);
    TEST_ASSERT_TRUE(fin);
    TEST_ASSERT_TRUE(masked);
    TEST_ASSERT_INT_EQ(plen, strlen(msg));
    TEST_ASSERT_INT_EQ(consumed, flen);
    TEST_ASSERT(memcmp(pl, msg, plen) == 0);
    TKMEM_FREE(pl);
    TKMEM_FREE(frame);
  }

  /* 2. 16-bit 长度（300 字节），带 mask */
  {
    uint8_t src[300];
    uint32_t i, flen = 0, plen = 0, consumed = 0;
    uint8_t* frame;
    uint8_t op = 0;
    bool_t fin = FALSE, masked = FALSE;
    uint8_t* pl = NULL;
    for (i = 0; i < sizeof(src); i++) src[i] = (uint8_t)(i & 0xFFu);
    frame = tk_websocket_encode_frame(TK_WS_OP_BINARY, FALSE, mask, src, (uint32_t)sizeof(src),
                                      &flen);
    TEST_ASSERT_NOT_NULL(frame);
    TEST_ASSERT_INT_EQ(flen, 4 + 4 + sizeof(src));
    TEST_ASSERT_INT_EQ(tk_websocket_decode_frame(frame, flen, &op, &fin, &masked, &pl, &plen,
                                                 &consumed),
                       1);
    TEST_ASSERT_INT_EQ(op, TK_WS_OP_BINARY);
    TEST_ASSERT_FALSE(fin);
    TEST_ASSERT_TRUE(masked);
    TEST_ASSERT_INT_EQ(plen, sizeof(src));
    TEST_ASSERT(memcmp(pl, src, sizeof(src)) == 0);
    TKMEM_FREE(pl);
    TKMEM_FREE(frame);
  }

  /* 3. 64-bit 长度（70000 字节），无 mask（服务端到客户端） */
  {
    uint32_t n = 70000;
    uint8_t* src = (uint8_t*)TKMEM_ALLOC(n);
    uint32_t i, flen = 0, plen = 0, consumed = 0;
    uint8_t* frame;
    uint8_t op = 0;
    bool_t fin = FALSE, masked = TRUE;
    uint8_t* pl = NULL;
    TEST_ASSERT_NOT_NULL(src);
    for (i = 0; i < n; i++) src[i] = (uint8_t)((i * 31u + 7u) & 0xFFu);
    frame = tk_websocket_encode_frame(TK_WS_OP_BINARY, TRUE, NULL, src, n, &flen);
    TEST_ASSERT_NOT_NULL(frame);
    TEST_ASSERT_INT_EQ(flen, 10 + n);
    TEST_ASSERT_INT_EQ(tk_websocket_decode_frame(frame, flen, &op, &fin, &masked, &pl, &plen,
                                                 &consumed),
                       1);
    TEST_ASSERT_INT_EQ(op, TK_WS_OP_BINARY);
    TEST_ASSERT_TRUE(fin);
    TEST_ASSERT_FALSE(masked);
    TEST_ASSERT_INT_EQ(plen, n);
    TEST_ASSERT(memcmp(pl, src, n) == 0);
    TKMEM_FREE(pl);
    TKMEM_FREE(frame);
    TKMEM_FREE(src);
  }

  /* 4. 非法帧检测：非零 RSV、分片控制帧、超长控制帧 */
  {
    uint8_t bad_rsv[2] = {0x91, 0x00};
    uint8_t bad_frag_ping[2] = {0x09, 0x00};
    uint8_t bad_long_ping[4] = {0x89, 126, 0x00, 0x80};
    TEST_ASSERT_INT_EQ(tk_websocket_decode_frame(bad_rsv, sizeof(bad_rsv), NULL, NULL, NULL, NULL,
                                                 NULL, NULL),
                       -1);
    TEST_ASSERT_INT_EQ(tk_websocket_decode_frame(bad_frag_ping, sizeof(bad_frag_ping), NULL, NULL,
                                                 NULL, NULL, NULL, NULL),
                       -1);
    TEST_ASSERT_INT_EQ(tk_websocket_decode_frame(bad_long_ping, sizeof(bad_long_ping), NULL, NULL,
                                                 NULL, NULL, NULL, NULL),
                       -1);
  }
}

static void test_hub_codec(void) {
  /* input 包装 */
  {
    char* wrapped = remote_hub_wrap_input("desktop-abc", "{\"type\":\"prompt\",\"id\":\"p1\",\"message\":\"hi\"}");
    cJSON* root;
    TEST_ASSERT_NOT_NULL(wrapped);
    root = cJSON_Parse(wrapped);
    TEST_ASSERT_NOT_NULL(root);
    TEST_ASSERT_STR_EQ(cJSON_GetObjectItemCaseSensitive(root, "type")->valuestring, "__hub");
    TEST_ASSERT_STR_EQ(cJSON_GetObjectItemCaseSensitive(root, "op")->valuestring, "input");
    TEST_ASSERT_STR_EQ(cJSON_GetObjectItemCaseSensitive(root, "clientId")->valuestring, "desktop-abc");
    {
      cJSON* pl = cJSON_GetObjectItemCaseSensitive(root, "payload");
      TEST_ASSERT_NOT_NULL(pl);
      TEST_ASSERT_STR_EQ(cJSON_GetObjectItemCaseSensitive(pl, "type")->valuestring, "prompt");
      TEST_ASSERT_STR_EQ(cJSON_GetObjectItemCaseSensitive(pl, "message")->valuestring, "hi");
    }
    cJSON_Delete(root);
    TKMEM_FREE(wrapped);
    TEST_ASSERT_NULL(remote_hub_wrap_input("desktop-abc", "{invalid json"));
  }

  /* event / reply / hello 解包 */
  {
    int64_t seq = 0;
    bool_t resync = FALSE;
    char* out = NULL;

    TEST_ASSERT_TRUE(remote_hub_unwrap_line(
        "{\"type\":\"__hub\",\"op\":\"event\",\"seq\":42,\"event\":{\"type\":\"agent_start\"}}",
        &seq, &resync, &out));
    TEST_ASSERT_INT_EQ(seq, 42);
    TEST_ASSERT_FALSE(resync);
    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_STR_CONTAINS(out, "\"agent_start\"");
    TKMEM_FREE(out);

    TEST_ASSERT_TRUE(remote_hub_unwrap_line(
        "{\"type\":\"__hub\",\"op\":\"reply\",\"requestId\":\"p1\",\"payload\":{\"type\":\"response\",\"id\":\"p1\",\"success\":true}}",
        &seq, &resync, &out));
    TEST_ASSERT_INT_EQ(seq, 42);
    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_STR_CONTAINS(out, "\"response\"");
    TKMEM_FREE(out);

    TEST_ASSERT_TRUE(remote_hub_unwrap_line(
        "{\"type\":\"__hub\",\"op\":\"hello\",\"seq\":99,\"needResync\":true}", &seq, &resync,
        &out));
    TEST_ASSERT_INT_EQ(seq, 99);
    TEST_ASSERT_TRUE(resync);
    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_STR_CONTAINS(out, "\"__hub_resync\"");
    TKMEM_FREE(out);

    TEST_ASSERT_FALSE(remote_hub_unwrap_line("{\"type\":\"other\"}", &seq, &resync, &out));
    TEST_ASSERT_NULL(out);
  }
}

static bool_t read_until_contains(remote_conn_t* c, const char* needle, sb_t* out) {
  int32_t tries;
  for (tries = 0; tries < 64; tries++) {
    char buf[4096];
    int32_t n;
    if (strstr(sb_str(out), needle) != NULL) return TRUE;
    if (strstr(sb_str(out), "\"__process_exit\"") != NULL) return FALSE;
    n = remote_conn_read(c, buf, (int32_t)sizeof(buf) - 1);
    if (n <= 0) break;
    buf[n] = '\0';
    sb_append_n(out, buf, (size_t)n);
    if (strstr(sb_str(out), needle) != NULL) return TRUE;
    if (strstr(sb_str(out), "\"__process_exit\"") != NULL) return FALSE;
  }
  return strstr(sb_str(out), needle) != NULL ? TRUE : FALSE;
}

static void test_c_client_live_hub(void) {
  char cwd[MAX_PATH + 1] = {0};
  char* agent_js = NULL;
  char* fake_js = NULL;
  char* node = pi_find_node_bin();
  int32_t port = 18750 + (int32_t)(now_epoch_ms() % 1000);
  const char* token = "c_hub_test_token_0123456789abcdef";
  char port_s[16];
  char* proj_dir = NULL;
  char* sess_dir = NULL;
  char* sess_path = NULL;
  char* fake_log = NULL;
  char* old_pi_cmd = NULL;
  char* old_fake_log = NULL;
  char* old_idle = NULL;
  char* pi_cmd_val = NULL;
  tk_process_t* proc = NULL;
  remote_host_t host;
  char* info = NULL;
  char* err = NULL;
  bool_t ready = FALSE;
  int32_t i;

  if (path_cwd(cwd) == RET_OK) {
    if (path_exists("res/assets/default/raw/agent/pigui-agent.js")) {
      agent_js = path_join(cwd, "res/assets/default/raw/agent/pigui-agent.js");
      fake_js = path_join(cwd, "tools/fakepi_hub.js");
    } else if (path_exists("../res/assets/default/raw/agent/pigui-agent.js")) {
      char* parent = path_parent(cwd);
      if (parent != NULL) {
        agent_js = path_join(parent, "res/assets/default/raw/agent/pigui-agent.js");
        fake_js = path_join(parent, "tools/fakepi_hub.js");
        TKMEM_FREE(parent);
      }
    }
  }
  if (node == NULL || agent_js == NULL || fake_js == NULL || !path_exists(fake_js)) {
    TKMEM_FREE(agent_js);
    TKMEM_FREE(fake_js);
    TKMEM_FREE(node);
    return;
  }

  remote_global_init();
  proj_dir = path_join(test_temp_dir(), "hub_proj");
  sess_dir = path_join(test_temp_dir(), "hub_sessions");
  path_ensure_dir(proj_dir);
  path_ensure_dir(sess_dir);
  sess_path = path_join(sess_dir, "sync1.jsonl");
  fake_log = path_join(test_temp_dir(), "c_hub_fakepi.log");
  {
    const char* seed = "{\"type\":\"session\",\"version\":3,\"id\":\"sync1\",\"cwd\":\"/tmp\"}\n";
    write_file_all(sess_path, seed, strlen(seed));
  }

  old_pi_cmd = test_env_take("PIGUI_PI_CMD");
  old_fake_log = test_env_take("FAKEPI_LOG");
  old_idle = test_env_take("PIGUI_AGENT_IDLE_MS");
  pi_cmd_val = xstrdupf("\"%s\" \"%s\"", node, fake_js);
  test_env_set("PIGUI_PI_CMD", pi_cmd_val);
  test_env_set("FAKEPI_LOG", fake_log);
  test_env_set("PIGUI_AGENT_IDLE_MS", "2000");

  tk_snprintf(port_s, sizeof(port_s), "%d", (int)port);
  proc = tk_process_create();
  TEST_ASSERT_NOT_NULL(proc);
  {
    char* argv[] = {node,         (char*)agent_js, (char*)"--port", port_s,
                    (char*)"--token", (char*)token, (char*)"--bind", (char*)"127.0.0.1",
                    (char*)"--no-mdns", NULL};
    TEST_ASSERT_INT_EQ(tk_process_start(proc, NULL, argv, NULL, NULL, &err), RET_OK);
    TKMEM_FREE(err);
    err = NULL;
  }

  memset(&host, 0, sizeof(host));
  host.name = (char*)"local-test";
  host.host = (char*)"127.0.0.1";
  host.port = port;
  host.token = (char*)token;

  for (i = 0; i < 20; i++) {
    if (remote_ping_info(&host, &info, &err)) {
      ready = TRUE;
      break;
    }
    TKMEM_FREE(err);
    err = NULL;
    sleep_ms(150);
  }
  TEST_ASSERT_TRUE(ready);
  TEST_ASSERT_NOT_NULL(info);
  if (info != NULL) TEST_ASSERT_STR_CONTAINS(info, "agent v1");
  TKMEM_FREE(info);
  TKMEM_FREE(err);
  info = NULL;
  err = NULL;

  /* 错 token 必须握手失败 */
  {
    remote_host_t bad = host;
    bad.token = (char*)"wrong_token";
    TEST_ASSERT_FALSE(remote_ping(&bad, &err));
    TKMEM_FREE(err);
    err = NULL;
  }

  if (ready) {
    remote_conn_t* c1 = remote_connect_subscribe(&host, proj_dir, sess_path, 0, "c-desktop", &err);
    remote_conn_t* c2 = remote_connect_subscribe(&host, proj_dir, sess_path, 0, "c-mobile", &err);
    TEST_ASSERT_NOT_NULL(c1);
    TEST_ASSERT_NOT_NULL(c2);
    TKMEM_FREE(err);
    err = NULL;

    if (c1 != NULL && c2 != NULL) {
      const char* prompt = "{\"type\":\"prompt\",\"id\":\"p-1\",\"message\":\"hello from C\"}";
      sb_t out1, out2;
      int64_t seq2 = 0;
      sb_init(&out1);
      sb_init(&out2);

      TEST_ASSERT_TRUE(remote_conn_write_line(c1, prompt, (int32_t)strlen(prompt)));
      TEST_ASSERT_TRUE(read_until_contains(c1, "\"agent_settled\"", &out1));
      TEST_ASSERT_TRUE(read_until_contains(c2, "\"agent_settled\"", &out2));

      /* 两端都收到用户消息与流式结果，且只有 c1 收到 prompt 的 response */
      TEST_ASSERT_STR_CONTAINS(sb_str(&out1), "hello from C");
      TEST_ASSERT_STR_CONTAINS(sb_str(&out2), "hello from C");
      TEST_ASSERT_STR_CONTAINS(sb_str(&out1), "\"response\"");
      TEST_ASSERT_NULL(strstr(sb_str(&out2), "\"response\""));
      TEST_ASSERT_STR_CONTAINS(sb_str(&out2), "echo:1:hello from C");

      /* 确认只启动了一个假 pi 进程 */
      {
        char* flog = read_file_all(fake_log, NULL);
        int32_t starts = 0;
        const char* p = flog;
        TEST_ASSERT_NOT_NULL(flog);
        while (p != NULL && (p = strstr(p, "start pid=")) != NULL) {
          starts++;
          p += 10;
        }
        TEST_ASSERT_INT_EQ(starts, 1);
        TKMEM_FREE(flog);
      }

      /* c2 断开，c1 发第二轮，c2 带 fromSeq 重连应补齐断线期间事件 */
      seq2 = remote_conn_hub_seq(c2);
      TEST_ASSERT(seq2 > 0);
      remote_conn_close(c2);
      c2 = NULL;

      {
        const char* p2 = "{\"type\":\"prompt\",\"id\":\"p-2\",\"message\":\"missed while away\"}";
        sb_clear(&out1);
        TEST_ASSERT_TRUE(remote_conn_write_line(c1, p2, (int32_t)strlen(p2)));
        TEST_ASSERT_TRUE(read_until_contains(c1, "\"agent_settled\"", &out1));
      }

      c2 = remote_connect_subscribe(&host, proj_dir, sess_path, seq2, "c-mobile", &err);
      TEST_ASSERT_NOT_NULL(c2);
      TEST_ASSERT_FALSE(remote_conn_need_resync(c2));
      TKMEM_FREE(err);
      err = NULL;
      if (c2 != NULL) {
        sb_clear(&out2);
        TEST_ASSERT_TRUE(read_until_contains(c2, "\"agent_settled\"", &out2));
        TEST_ASSERT_STR_CONTAINS(sb_str(&out2), "missed while away");
        TEST_ASSERT_STR_CONTAINS(sb_str(&out2), "echo:2:missed while away");
      }

      sb_free(&out1);
      sb_free(&out2);
    }
    remote_conn_close(c1);
    remote_conn_close(c2);

    /* 测试加密读取远端图片（remote_read_image） */
    {
      static const uint8_t kPng1x1[67] = {
          0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48,
          0x44, 0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x02, 0x00, 0x00,
          0x00, 0x90, 0x77, 0x53, 0xDE, 0x00, 0x00, 0x00, 0x0C, 0x49, 0x44, 0x41, 0x54, 0x78,
          0x9C, 0x63, 0xF8, 0xCF, 0xC0, 0x00, 0x00, 0x03, 0x01, 0x01, 0x00, 0x18, 0xDD, 0x8D,
          0xB0, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42};
      char* img_path = path_join(proj_dir, "tiny.png");
      char* txt_path = path_join(proj_dir, "note.txt");
      uint8_t* got = NULL;
      int32_t got_len = 0;
      char* mime = NULL;
      char* rerr = NULL;
      TEST_ASSERT_TRUE(write_file_all(img_path, (const char*)kPng1x1, sizeof(kPng1x1)));
      TEST_ASSERT_TRUE(write_file_all(txt_path, "hello", 5));

      TEST_ASSERT_TRUE(
          remote_read_image(&host, proj_dir, img_path, &got, &got_len, &mime, &rerr));
      TEST_ASSERT_INT_EQ(got_len, (int32_t)sizeof(kPng1x1));
      TEST_ASSERT(memcmp(got, kPng1x1, sizeof(kPng1x1)) == 0);
      TEST_ASSERT_STR_EQ(mime, "image/png");
      TKMEM_FREE(got);
      TKMEM_FREE(mime);
      TKMEM_FREE(rerr);

      /* 非图片扩展名必须拒绝 */
      TEST_ASSERT_FALSE(
          remote_read_image(&host, proj_dir, txt_path, &got, &got_len, &mime, &rerr));
      TKMEM_FREE(got);
      TKMEM_FREE(mime);
      TKMEM_FREE(rerr);
      TKMEM_FREE(img_path);
      TKMEM_FREE(txt_path);
    }
  }

  if (proc != NULL) {
    tk_process_terminate(proc);
    tk_process_destroy(proc);
  }
  remote_global_shutdown();
  test_env_restore("PIGUI_PI_CMD", old_pi_cmd);
  test_env_restore("FAKEPI_LOG", old_fake_log);
  test_env_restore("PIGUI_AGENT_IDLE_MS", old_idle);
  TKMEM_FREE(pi_cmd_val);
  TKMEM_FREE(proj_dir);
  TKMEM_FREE(sess_dir);
  TKMEM_FREE(sess_path);
  TKMEM_FREE(fake_log);
  TKMEM_FREE(agent_js);
  TKMEM_FREE(fake_js);
  TKMEM_FREE(node);
}

static void test_qrcode_and_lan_ip(void) {
  pigui_qr_t qr;
  const char* url = "http://192.168.1.100:8765/?token=a1b2c3d4e5f6g7h8i9j0k1l2m3n4o5p6";
  char ip[64];
  int32_t dark = 0, x, y;

  TEST_ASSERT_FALSE(pigui_qr_encode(NULL, &qr));
  TEST_ASSERT_FALSE(pigui_qr_encode("", &qr));
  TEST_ASSERT_TRUE(pigui_qr_encode(url, &qr));
  TEST_ASSERT(qr.size >= 29 && qr.size <= PIGUI_QR_MAX_SIZE);
  /* 三个 7x7 定位符外框均为黑点、中心 (3,3) 为黑点、内环 (1,1) 为白点 */
  TEST_ASSERT_TRUE(pigui_qr_get(&qr, 0, 0));
  TEST_ASSERT_TRUE(pigui_qr_get(&qr, 3, 3));
  TEST_ASSERT_FALSE(pigui_qr_get(&qr, 1, 1));
  TEST_ASSERT_TRUE(pigui_qr_get(&qr, qr.size - 1, 0));
  TEST_ASSERT_TRUE(pigui_qr_get(&qr, 0, qr.size - 1));
  TEST_ASSERT_FALSE(pigui_qr_get(&qr, -1, 0));
  TEST_ASSERT_FALSE(pigui_qr_get(&qr, qr.size, 0));
  for (y = 0; y < qr.size; y++) {
    for (x = 0; x < qr.size; x++) {
      if (pigui_qr_get(&qr, x, y)) dark++;
    }
  }
  TEST_ASSERT(dark > (qr.size * qr.size) / 4);
  TEST_ASSERT(dark < (qr.size * qr.size) * 3 / 4);

  /* LAN IP helper 应总是输出合法 IPv4 字符串 */
  ip[0] = '\0';
  remote_local_lan_ip(ip, sizeof(ip));
  TEST_ASSERT(strlen(ip) >= 7);
  TEST_ASSERT(strchr(ip, '.') != NULL);
}

void test_ws(void) {
  test_sha1_and_accept();
  test_ws_frames();
  test_hub_codec();
  test_qrcode_and_lan_ip();
  test_c_client_live_hub();
}

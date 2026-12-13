/**
 * \file i18n.c
 * \brief 界面语言：**代码里的英文文案就是 key**，译文放 res/i18n/<代码>.txt。
 *
 * 为什么不用 AWTK 自带的 locale_info：那套要有人把全局 locale_info() 装起来
 * （本项目这份 AWTK 里没装，widget_get_locale_info 返回 NULL，tr 等于原样返回），
 * 而且它的 strings.xml 是树形格式、改一条要重编资源。这里就是一行一条的文本表：
 * 加一门语言 = 加一个 txt 文件（tools/gen_i18n.py 生成），不用重编 exe；
 * 缺哪条就显示英文原文，不会出现空白或乱码。
 */
#include "i18n.h"
#include "util.h"
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif

typedef struct _tr_entry {
  char* key;
  char* val;
} tr_entry_t;

/* 常用语言：native 用该语言自己的写法（选择列表里显示这个），english 是括号里的提示。
   注意 native 里不能有非 ASCII 之外的转义麻烦：这里一律写成 \x 转义的 UTF-8，
   免得不同编辑器的源文件编码把表搞坏（表本身在 res/i18n/*.txt 里，是 UTF-8）。 */
static const lang_info_t s_langs[] = {
    {"zh", "\xe7\xae\x80\xe4\xbd\x93\xe4\xb8\xad\xe6\x96\x87", "Chinese"}, /* 简体中文 */
    {"en", "English", "English"},
    {"ja", "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e", "Japanese"}, /* 日本語 */
    {"ko", "\xed\x95\x9c\xea\xb5\xad\xec\x96\xb4", "Korean"}, /* 한국어 */
    {"de", "Deutsch", "German"},
    {"fr", "Fran\xc3\xa7" "ais", "French"}, /* Français */
    {"es", "Espa\xc3\xb1" "ol", "Spanish"}, /* Español */
    {"ru", "\xd0\xa0\xd1\x83\xd1\x81\xd1\x81\xd0\xba\xd0\xb8\xd0\xb9", "Russian"}, /* Русский */
    {"vi", "Ti\xe1\xba\xbf" "ng Vi\xe1\xbb\x87" "t", "Vietnamese"}, /* Tiếng Việt */
};

static tr_entry_t* s_entries = NULL;
static int32_t s_entries_n = 0;
static int32_t s_entries_cap = 0;
static char s_lang[16] = "en";
static char s_res_root[1024] = "";

static int32_t entry_cmp(const void* a, const void* b) {
  const tr_entry_t* ea = (const tr_entry_t*)a;
  const tr_entry_t* eb = (const tr_entry_t*)b;
  return strcmp(ea->key, eb->key);
}

static void entries_clear(void) {
  int32_t i;
  for (i = 0; i < s_entries_n; i++) {
    TKMEM_FREE(s_entries[i].key);
    TKMEM_FREE(s_entries[i].val);
  }
  s_entries_n = 0;
}

/* 译文/key 里的 \n \t \= \\ 还原成真字符（表是一行一条，换行只能写 \n）。 */
static char* unescape_line(const char* s) {
  size_t n = strlen(s);
  char* out = (char*)TKMEM_ALLOC(n + 1);
  char* p;
  if (out == NULL) return NULL;
  p = out;
  while (*s != '\0') {
    if (*s == '\\' && s[1] != '\0') {
      s++;
      switch (*s) {
        case 'n':
          *p++ = '\n';
          break;
        case 't':
          *p++ = '\t';
          break;
        case '=':
          *p++ = '=';
          break;
        default:
          *p++ = *s;
          break;
      }
      s++;
    } else {
      *p++ = *s++;
    }
  }
  *p = '\0';
  return out;
}

/* 译文里的转换符必须和 key 一模一样（%d/%s/%lld...）：
 * 调用方把 TR() 的结果直接当 snprintf 格式串用，译文里多/少/错一个 %
 * 就是崩溃或读栈内存。对不上就丢这条翻译，退回英文原文（安）。 */
static bool_t next_spec(const char** pp, char* out, int32_t cap) {
  const char* p = *pp;
  int32_t i = 0;
  while (*p != '\0') {
    if (*p == '%') {
      if (p[1] == '%') { p += 2; continue; }
      out[i++] = *p++;
      /* flags */
      while (*p != '\0' && (strchr("-+ #0", *p) != NULL)) {
        if (i < cap - 3) out[i++] = *p;
        p++;
      }
      /* 宽度：数字或 * （以前把 0 归到上面 flags 里，%0*d 这类就错了） */
      for (;;) {
        if (*p == '*') { if (i < cap - 3) out[i++] = *p; p++; break; }
        if (*p >= '1' && *p <= '9') { if (i < cap - 3) out[i++] = *p; p++; continue; }
        break;
      }
      /* 精度 */
      if (*p == '.') {
        if (i < cap - 3) out[i++] = *p;
        p++;
        for (;;) {
          if (*p == '*') { if (i < cap - 3) out[i++] = *p; p++; break; }
          if (*p >= '0' && *p <= '9') { if (i < cap - 3) out[i++] = *p; p++; continue; }
          break;
        }
      }
      /* 长度修饰符：以前没跳，%lld 在第一个 l 就被当成结尾 → 译文写成 %ln 也能过关 */
      if (strncmp(p, "I64", 3) == 0) {
        int32_t k;
        for (k = 0; k < 3; k++) {
          if (i < cap - 2) out[i++] = *p;
          p++;
        }
      } else if ((p[0] == 'h' && p[1] == 'h') || (p[0] == 'l' && p[1] == 'l')) {
        if (i < cap - 2) out[i++] = *p;
        p++;
        if (i < cap - 2) out[i++] = *p;
        p++;
      } else if (strchr("hlLzjt", *p) != NULL) {
        if (i < cap - 2) out[i++] = *p;
        p++;
      }
      /* 转换字符 */
      if (*p != '\0') {
        if (i < cap - 1) out[i++] = *p;
        p++;
      }
      out[i] = '\0';
      *pp = p;
      return TRUE;
    }
    p++;
  }
  *pp = p;
  return FALSE;
}

static bool_t fmt_spec_eq(const char* key, const char* val) {
  char ka[32], va[32];
  const char* kp = key;
  const char* vp = val;
  for (;;) {
    bool_t hk = next_spec(&kp, ka, sizeof(ka));
    bool_t hv = next_spec(&vp, va, sizeof(va));
    if (!hk && !hv) return TRUE;
    if (hk != hv) return FALSE;
    if (strcmp(ka, va) != 0) return FALSE;
  }
}

static bool_t entry_add(const char* key, const char* val) {
  tr_entry_t* e;
  if (s_entries_n >= s_entries_cap) {
    int32_t cap = s_entries_cap == 0 ? 128 : s_entries_cap * 2;
    tr_entry_t* na = (tr_entry_t*)TKMEM_REALLOC(s_entries, sizeof(tr_entry_t) * (size_t)cap);
    if (na == NULL) return FALSE;
    s_entries = na;
    s_entries_cap = cap;
  }
  e = s_entries + s_entries_n;
  e->key = unescape_line(key);
  e->val = unescape_line(val);
  if (e->key == NULL || e->val == NULL) {
    TKMEM_FREE(e->key);
    TKMEM_FREE(e->val);
    return FALSE;
  }
  if (!fmt_spec_eq(e->key, e->val)) {
    /* 占位符对不上：这条翻译不能用，丢它退英文（见上） */
    log_warn("piGui: 翻译占位符不匹配，忽略：%s\n", e->key);
    TKMEM_FREE(e->key);
    TKMEM_FREE(e->val);
    return FALSE;
  }
  s_entries_n++;
  return TRUE;
}

/* 找分隔符：第一个**没转义**的 =（key 里可能带 =，生成时写成 \=）。 */
static char* find_sep(char* line) {
  char* p = line;
  while (*p != '\0') {
    if (*p == '\\' && p[1] != '\0') {
      p += 2;
      continue;
    }
    if (*p == '=') return p;
    p++;
  }
  return NULL;
}

static bool_t load_table(const char* path) {
  char* text = read_file_all(path, NULL);
  char* line;
  int32_t loaded = 0;
  /* 先把旧表摘起来再装新表：以前一进来就 entries_clear()，
   * 语言文件坏了/空的时候当前语言的翻译整张变空，界面全退回英文。 */
  tr_entry_t* old = s_entries;
  int32_t old_n = s_entries_n;
  int32_t old_cap = s_entries_cap;

  if (text == NULL) return FALSE;
  s_entries = NULL;
  s_entries_n = 0;
  s_entries_cap = 0;
  line = text;
  /* 去掉 UTF-8 BOM（有些编辑器会加，加了第一条 key 就对不上） */
  if ((unsigned char)line[0] == 0xEF && (unsigned char)line[1] == 0xBB &&
      (unsigned char)line[2] == 0xBF) {
    line += 3;
  }
  while (line != NULL && *line != '\0') {
    char* next = strchr(line, '\n');
    if (next != NULL) *next++ = '\0';
    {
      char* eq = find_sep(line);
      if (*line != '#' && eq != NULL && eq != line) {
        char* key = line;
        char* val = eq + 1;
        char* tail;
        /* key 不 trim 前导空格：“  Enter sends ...” 这种行首缩进是文案的一部分 */
        *eq = '\0';
        tail = val + strlen(val);
        while (tail > val && (tail[-1] == '\r' || tail[-1] == ' ' || tail[-1] == '\t')) *--tail =
            '\0';
        if (*key != '\0' && *val != '\0') {
          /* 只数真正收进去的：以前被拒（占位符不对）也算 loaded，
           * 满文件都是坏条目时 loaded!=0，旧翻译表就被一张空表掉了。 */
          if (entry_add(key, val)) loaded++;
        }
      }
    }
    line = next;
  }
  TKMEM_FREE(text);
  if (loaded == 0) {
    /* 新表没装起来：把旧表原样接回去 */
    int32_t i;
    for (i = 0; i < s_entries_n; i++) {
      TKMEM_FREE(s_entries[i].key);
      TKMEM_FREE(s_entries[i].val);
    }
    TKMEM_FREE(s_entries);
    s_entries = old;
    s_entries_n = old_n;
    s_entries_cap = old_cap;
    log_debug("piGui: 语言表 %s：读到 0 条，保留原来的表\n", path);
    return FALSE;
  }
  if (old != NULL) {
    int32_t i;
    for (i = 0; i < old_n; i++) {
      TKMEM_FREE(old[i].key);
      TKMEM_FREE(old[i].val);
    }
    TKMEM_FREE(old);
  }
  if (s_entries_n > 1) qsort(s_entries, (size_t)s_entries_n, sizeof(tr_entry_t), entry_cmp);
  log_debug("piGui: 语言表 %s：读到 %d 条\n", path, loaded);
  return loaded > 0;
}

const lang_info_t* i18n_langs(int32_t* n) {
  if (n != NULL) *n = (int32_t)sizeof(s_langs) / sizeof(s_langs[0]);
  return s_langs;
}

const lang_info_t* i18n_lang_info(const char* code) {
  int32_t i;
  int32_t n = 0;
  const lang_info_t* langs = i18n_langs(&n);
  if (code == NULL) return NULL;
  for (i = 0; i < n; i++) {
    if (strcmp(langs[i].code, code) == 0) return langs + i;
  }
  return NULL;
}

const char* i18n_lang_label(const lang_info_t* l) {
  /* 每支笔用自己的缓冲：以前 current_label 和调用方手里上一次的结果共用一块，
   * 同一个表达式里用两个 label 会互相盖掉。 */
  static char buf[96];
  if (l == NULL) return "";
  tk_snprintf(buf, sizeof(buf), "%s (%s)", l->native, l->code);
  return buf;
}

const char* i18n_current_label(void) {
  static char own[96];
  const lang_info_t* l = i18n_lang_info(s_lang);
  if (l == NULL) return "";
  tk_snprintf(own, sizeof(own), "%s (%s)", l->native, l->code);
  return own;
}

const lang_info_t* i18n_lang_by_label(const char* label) {
  int32_t i;
  int32_t n = 0;
  const lang_info_t* langs = i18n_langs(&n);
  if (label == NULL) return NULL;
  for (i = 0; i < n; i++) {
    if (strcmp(i18n_lang_label(langs + i), label) == 0) return langs + i;
  }
  return NULL;
}

const char* i18n_lang(void) {
  return s_lang;
}

bool_t i18n_set_lang(const char* code) {
  if (code == NULL || strcmp(code, "en") == 0) {
    entries_clear();
    tk_strncpy(s_lang, "en", sizeof(s_lang) - 1);
    return TRUE;
  }
  if (i18n_lang_info(code) == NULL) {
    log_debug("piGui: 没有“%s”这门语言\n", code);
    return FALSE;
  }
  if (s_res_root[0] == '\0') {
    log_warn("piGui: 还不知道资源目录，换不了语言\n");
    return FALSE;
  }
  {
    char* dir = path_join(s_res_root, "i18n");
    char* base;
    char* f;
    bool_t ok;
    if (dir == NULL) return FALSE;
    base = path_join(dir, code);
    TKMEM_FREE(dir);
    if (base == NULL) return FALSE;
    f = xstrdupf("%s.txt", base);
    TKMEM_FREE(base);
    if (f == NULL) return FALSE;
    ok = load_table(f);
    if (!ok) log_warn("piGui: 缺语言文件（res\\i18n\\%s.txt）%s\n", code, f);
    TKMEM_FREE(f);
    if (!ok) return FALSE;
  }
  tk_strncpy(s_lang, code, sizeof(s_lang) - 1);
  return TRUE;
}

static char* lang_file(void) {
  char* dir = app_state_dir();
  char* f;
  if (dir == NULL) return NULL;
  path_ensure_dir(dir);
  f = path_join(dir, "lang.txt");
  TKMEM_FREE(dir);
  return f;
}

bool_t i18n_set_and_save_lang(const char* code) {
  if (!i18n_set_lang(code)) return FALSE;
  {
    char* f = lang_file();
    if (f != NULL) {
      char buf[32];
      tk_snprintf(buf, sizeof(buf), "%s\n", s_lang);
      write_file_all(f, buf, strlen(buf));
      TKMEM_FREE(f);
    }
  }
  return TRUE;
}

static const char* lang_file_read(void) {
  static char code[16];
  char* f = lang_file();
  code[0] = '\0';
  if (f != NULL) {
    char* text = read_file_all(f, NULL);
    if (text != NULL) {
      int32_t i = 0;
      while (text[i] != '\0' && text[i] != '\n' && text[i] != '\r' && i < 15) {
        code[i] = text[i];
        i++;
      }
      code[i] = '\0';
      TKMEM_FREE(text);
    }
    TKMEM_FREE(f);
  }
  return code[0] != '\0' ? code : NULL;
}

const char* i18n_system_lang(void) {
#ifdef _WIN32
  /* GetUserDefaultUILanguage：装 Windows 时选的显示语言（不是区域格式）。
     主语言号就够用了：zh/ja/ko/de/fr/es/ru/vi，剩下的归英文。 */
  const WORD prim = PRIMARYLANGID(GetUserDefaultUILanguage());
  switch (prim) {
    case LANG_CHINESE:
      return "zh";
    case LANG_JAPANESE:
      return "ja";
    case LANG_KOREAN:
      return "ko";
    case LANG_GERMAN:
      return "de";
    case LANG_FRENCH:
      return "fr";
    case LANG_SPANISH:
      return "es";
    case LANG_RUSSIAN:
      return "ru";
    case 0x2a /* LANG_VIETNAMESE，MinGW 各版本名字不一样，直接写号；
                  以前写的 0x47 是 LANG_GUJARATI（古吉拉特语），越南系统永远匹不上 */:
      return "vi";
    default:
      break;
  }
#else /*_WIN32*/
  /* Linux/macOS：看 locale（LC_ALL > LC_MESSAGES > LANG）的主语言号。
     不读的话默认就是英文，中文系统上界面跟系统不一致。 */
  {
    const char* v = getenv("LC_ALL");
    if (v == NULL || v[0] == '\0') v = getenv("LC_MESSAGES");
    if (v == NULL || v[0] == '\0') v = getenv("LANG");
    if (v != NULL && v[0] != '\0') {
      char code[8];
      int32_t i = 0;
      while (v[i] != '\0' && i < (int32_t)sizeof(code) - 1 && v[i] != '.' && v[i] != '_' &&
             v[i] != '@' && v[i] != '-') {
        code[i] = v[i];
        i++;
      }
      code[i] = '\0';
      if (i == 2) {
        if (tk_str_eq(code, "zh")) return "zh";
        if (tk_str_eq(code, "ja")) return "ja";
        if (tk_str_eq(code, "ko")) return "ko";
        if (tk_str_eq(code, "de")) return "de";
        if (tk_str_eq(code, "fr")) return "fr";
        if (tk_str_eq(code, "es")) return "es";
        if (tk_str_eq(code, "ru")) return "ru";
        if (tk_str_eq(code, "vi")) return "vi";
      }
    }
  }
#endif /*_WIN32*/
  return "en";
}

void i18n_init(const char* res_root) {
  char* env = env_get("PIGUI_LANG");
  const char* code;

  if (res_root != NULL) tk_strncpy(s_res_root, res_root, sizeof(s_res_root) - 1);
  if (env != NULL && env[0] != '\0') {
    code = env;
  } else {
    code = lang_file_read();
  }
  if (code == NULL) code = i18n_system_lang();
  if (!i18n_set_lang(code)) {
    code = i18n_system_lang();
    if (!i18n_set_lang(code)) tk_strncpy(s_lang, "en", sizeof(s_lang) - 1);
  }
  if (env != NULL) TKMEM_FREE(env); /* env_get 返新串，以前没人释放 */
  log_debug("piGui: 界面语言=%s（词条 %d 条）\n", s_lang, s_entries_n);
}

const char* i18n_tr(const char* key) {
  tr_entry_t probe;
  tr_entry_t* found;

  if (key == NULL || s_entries_n == 0 || strcmp(s_lang, "en") == 0) return key;
  probe.key = (char*)key;
  found = (tr_entry_t*)bsearch(&probe, s_entries, (size_t)s_entries_n, sizeof(tr_entry_t), entry_cmp);
  return (found != NULL && found->val != NULL) ? found->val : key;
}

bool_t i18n_wide_words(void) {
  /* 中日韩的按钮词很短（打开/開く/열기），拉丁和西里尔字母的要宽一点 */
  return strcmp(s_lang, "zh") != 0 && strcmp(s_lang, "ja") != 0 && strcmp(s_lang, "ko") != 0;
}

int32_t i18n_entry_count(void) {
  return s_entries_n;
}

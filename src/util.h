/**
 * \file util.h
 * \brief 小工具：动态字符串、路径、时间、Markdown 分块。
 */
#ifndef PIGUI_UTIL_H
#define PIGUI_UTIL_H

#include <stddef.h>
#include <stdint.h>
#include "awtk.h"

typedef struct _sb_t {
  char* p;
  size_t len;
  size_t cap;
} sb_t;

void sb_init(sb_t* s);
void sb_free(sb_t* s);
void sb_clear(sb_t* s);
void sb_set(sb_t* s, const char* text);
void sb_set_n(sb_t* s, const char* text, size_t n);
void sb_append(sb_t* s, const char* text);
void sb_append_n(sb_t* s, const char* text, size_t n);
void sb_appendf(sb_t* s, const char* fmt, ...);
void sb_append_char(sb_t* s, char c);
const char* sb_str(const sb_t* s);

char* xstrdup(const char* s);
char* xstrndup(const char* s, size_t n);
char* xstrdupf(const char* fmt, ...);

/* 读文件全部内容，返回 malloc 的缓冲区（失败返回 NULL）。 */
char* read_file_all(const char* path, size_t* out_len);
bool_t write_file_all(const char* path, const char* data, size_t len);

const char* dir_basename(const char* path);
char* path_parent(const char* path);
bool_t path_is_dir(const char* path);

/** 递归创建目录（已存在时返回 TRUE）。 */
bool_t path_ensure_dir(const char* path);
char* path_join(const char* a, const char* b);

#ifdef _WIN32
/* UTF-8 <-> UTF-16（返回 malloc 的缓冲区，调用者 free/TKMEM_FREE） */
void* win_utf8_to_utf16(const char* s);
char* win_utf16_to_utf8(const void* w);
bool_t win_file_exists(const char* path_utf8);
char* win_find_in_path(const char* name_utf8);
#endif

/** 不区分大小写的子串匹配（ASCII 大小写折叠，其余按字节）。 */
/** 字符串占几个“格”（CJK/全角/emoji 记 2，组合符号 0），用来对齐表格。 */
int32_t utf8_disp_width(const char* s);
/* 单个字占的显示格（0=组合符，2=全角）；*used 带出字节长 */
int32_t utf8_char_cells(const char* s, int32_t* used);

bool_t str_contains_ci(const char* haystack, const char* needle);

/** 大小写不敏感的后缀匹配。 */
bool_t str_ends_with(const char* text, const char* suffix);

/**
 * @method os_file_exists
 * 文件在不在（各平台走各自的宽字符/字节接口）。界面到处在用它判断会话/附件还存不存在，
 * 所以不能只在 Windows 上有实现。
 */
bool_t os_file_exists(const char* path_utf8);

/**
 * @method os_find_in_path
 * 在 PATH 里找一个可执行程序，找到返回 TKMEM_ALLOC 的全路径，找不到返回 NULL。
 * Windows 走 SearchPathW，其它平台自己按 PATH 分隔符逐段试（可执行位要置上）。
 */
char* os_find_in_path(const char* name_utf8);

/* 环境/路径 */
char* env_get(const char* name);

/** 读取布尔环境变量（1/true/on/yes）。 */
bool_t env_get_bool(const char* name);

/* 只想问“这个环境变量设过没”：别写 env_get(name) != NULL（返的是新串，那样没人释放）。
 * 这个函数把串取出来、判完就释放。 */
bool_t env_exists(const char* name);

/** 把当前进程的主窗口最大化（Windows）。 */

/**
 * rief 打一条内存快照（PIGUI_MEM=1 才打），用来定位启动/渲染各阶段谁吃内存。
 */
void mem_probe(const char* tag);

bool_t os_maximize_window(void);

/**
 * @method os_pick_folder
 * 弹一个“选文件夹”对话框（Windows 原生 IFileOpenDialog）。
 * init_dir_utf8 可为 NULL；选了返回 TKMEM_ALLOC 的 UTF-8 路径（自己 TKMEM_FREE），
 * 取消/失败返回 NULL。
 * @return 路径或 NULL
 */
char* os_pick_folder(const char* init_dir_utf8);

/** 设成 DPI 感知（Per-Monitor V2，失败逐级降级）。必须在创建窗口前调。 */
bool_t os_set_dpi_aware(void);

/**
 * @method os_hide_console
 * 去掉运行时那个黑底控制台窗口（界面自己不需要它，日志本来就写 pigui.log）。
 * 想在终端里看日志就设 PIGUI_CONSOLE=1，这个函数就不做事。
 */
void os_hide_console(void);

/** 当前窗口所在显示器的 DPI 比例（96dpi = 1.0）。跨屏拖动后会变。 */
float os_window_dpi_scale(void);

/** 系统“文本大小”倍数（设置→辅助功能→让文本更大）：1.0 = 没调。
 * 跟显示缩放（os_window_dpi_scale）是两回事，两者要相乘。 */
float os_text_scale(void);

/** 系统 DPI 缩放比例（>=1）。布局尺寸（SC()）按它乘，
 *  字号的比例（system_info()->font_scale）也从它算。 */
float os_dpi_scale(void);

/**
 * @method os_window_dpi
 * 当前窗口的真 DPI（本机 96dpi 就是 96，不是比例）。查不到给 96。
 * 代码里不直接用 96：要比例走 os_window_dpi_scale()（= 这个 ÷ 96）。
 */
float os_window_dpi(void);

/** base64（用于把图片附件交给 pi 的 images 字段）。 */
char* base64_encode(const void* data, int32_t len);

/** 读整个文件（返回 TKMEM_ALLOC 内寸，需自己释放）。 */
char* file_read_all(const char* path, int32_t* out_len);

/** 去掉末尾被切一半的 UTF-8 序列（按字节截断后调）。返回修剪后的长度。 */
size_t utf8_trim_partial(char* s, size_t len);

/** 根据扩展名猜测图片 MIME；不是图片返回 NULL。 */
const char* mime_from_ext(const char* path);

/** ASCII 不区分大小写比较。 */
bool_t ascii_ieq(const char* a, const char* b);
char* user_profile_dir(void);
char* app_state_dir(void);   /* %LOCALAPPDATA%/piGui */

/* 启动日志：每次都写一个文件（AWTK 的日志也钩进去），崩了记异常代码和模块偏移 */
void app_log_open(const char* argv0);
void app_log_install(void);
void app_logf(const char* fmt, ...);
const char* app_log_path(void);
void app_log_flush(void);

/* 探一下这台机器的 OpenGL 版本（没显卡驱动时 Windows 只给 GDI Generic 1.1）。
 * 成功返回 TRUE，并把主次版本和“渲染器 / 厂商 / 版本串”填进去。
 * 只是写日志用：真正决定走不走 GPU 的是 AWTK 的 GL 后端（它自己也会探一次，
 * 探不过就换 awtk_be_soft.dll）。 */
bool_t os_gl_probe(int32_t* major, int32_t* minor, char* renderer, int32_t cap);

/* 进程是不是收到过终止信号（Linux：SIGTERM/SIGINT）。
   收到后不当场死，让主循环里的定时器走正常关窗流程收尾。 */
bool_t os_terminated(void);
/* 弹个窗（PIGUI_NO_MSGBOX=1 不弹），给双击启动的人看错误用 */
void os_message_box(const char* text_utf8, const char* title_utf8);

/** 用系统默认浏览器打开网址（仅允许 http:// 或 https://）。 */
bool_t os_open_url(const char* url);

/**
 * 某个 dll 是不是真的加载了；加载了就把它的路径写进 out。
 * 启动时查一下写进日志：打包缺文件、或者机器上别处有一份同名 awtk.dll 被先加载了，
 * 症状都很隐蔽，看这一行就知道加载的是哪一份。
 */
bool_t os_module_file(const char* name_utf8, char* out, int32_t cap);

/**
 * 换成同目录里的另一个 exe 重启自己（参数原样带过去）。
 * wait_ms 内对面没退出就算成功。
 */

int64_t now_ms(void);      /* 单调时钟：只用来量时长（隔了多久） */
int64_t now_epoch_ms(void); /* 墙钟（自 1970 的毫秒）：跟文件 mtime / 会话时间同一个基准 */
/* "刚刚" / "3 分钟前" / "昨天" / "2026-11-22" */
void format_relative_time(int64_t epoch_ms, char* out, size_t size);
void format_duration(int64_t ms, char* out, size_t size);

/* Markdown 解析用 md4c（third_party/md4c，MIT）；原来自研的分块器已删（和 md4c 的 md_parse 同名）。 */

#endif /*PIGUI_UTIL_H*/

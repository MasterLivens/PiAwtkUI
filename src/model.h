/**
 * \file model.h
 * \brief 会话记录（transcript）数据模型。
 */
#ifndef PIGUI_MODEL_H
#define PIGUI_MODEL_H

#include "awtk.h"
#include "util.h"

typedef enum _item_type {
  IT_USER = 0,   /* 用户输入 */
  IT_ASSISTANT,  /* 助手回答（Markdown） */
  IT_THINKING,   /* 思考过程 */
  IT_TOOL,       /* 工具调用 */
  IT_SYSTEM,     /* 系统事件：压缩、重试、错误、队列 */
  IT_QUESTION    /* 扩展提问（内嵌在聊天区的卡片，等用户点选项或在输入框作答）：
                    key=请求 id；tool=方法名 select/confirm/input/editor；text=标题；
                    meta=正文/提示；args=select 的选项（JSON 数组文本）；result=已答内容；
                    status: ST_RUNNING=待答，ST_DONE=已答，ST_ABORTED=已取消 */
} item_type_t;

typedef enum _item_status {
  ST_RUNNING = 0,
  ST_DONE,
  ST_ERROR,
  ST_ABORTED
} item_status_t;

typedef struct _item {
  int32_t seq;
  int64_t uid;    /* 进程内唯一号：选区靠它认「还是刚才那条」（seq 换会话会从头数） */
  item_type_t type;
  item_status_t status;
  bool_t streaming;
  bool_t expanded;
  bool_t dirty;
  bool_t settled;   /* 该条目已终结，不再接受增量 */
  char key[96];
  char* tool;
  sb_t text;    /* 正文（Markdown） */
  sb_t meta;    /* 单行摘要（工具名/命令/路径） */
  sb_t args;    /* 工具输入（JSON 文本） */
  sb_t result;  /* 工具输出（文本） */
  sb_t images;  /* 这条消息/结果里带的图片文件（一行一个绝对路径；由 imgview.c 的收集器填） */
  sb_t caller;  /* 跨端消息来源角标（Hub 广播 message_start 的 meta.caller，如 codex@local） */
  int64_t start_ms;
  int64_t end_ms;

  /* 视图绑定 */
  widget_t* row;
  widget_t* lb_body;
  widget_t* lb_meta;
  widget_t* lb_detail;
  widget_t* lb_caller;
  int32_t row_h;

  /* 连续思考/工具过程分组折叠（仅挂在每组首条 item 上） */
  bool_t group_open;
  bool_t group_toggled;
  bool_t group_auto_open; /* 本轮运行中自动张开过：两步之间短暂没有 running 项时别又缩回去 */
  widget_t* group_row;
  int32_t group_row_h;
  int32_t group_sig;
} item_t;

typedef struct _transcript {
  item_t** v;
  int32_t n;
  int32_t cap;
  int32_t next_seq;
  int32_t pending;  /* 正在运行的工具调用数量 */
} transcript_t;

void tr_init(transcript_t* tr);
void tr_free(transcript_t* tr);
void tr_clear(transcript_t* tr);
item_t* tr_append(transcript_t* tr, item_type_t type, const char* key);
item_t* tr_find(transcript_t* tr, const char* key);
item_t* tr_last(transcript_t* tr, item_type_t type);
/* 从记录里拿掉一条（连带释放）：界面上的行要调用方跟着 chat_rebuild 重排。 */
bool_t tr_remove(transcript_t* tr, item_t* it);

#endif /*PIGUI_MODEL_H*/

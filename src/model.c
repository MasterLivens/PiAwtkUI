/**
 * \file model.c
 */
#include "model.h"

void tr_init(transcript_t* tr) {
  tr->v = NULL;
  tr->n = 0;
  tr->cap = 0;
  tr->next_seq = 1;
  tr->pending = 0;
}

static void item_free(item_t* it) {
  if (it == NULL) return;
  sb_free(&(it->text));
  sb_free(&(it->meta));
  sb_free(&(it->args));
  sb_free(&(it->result));
  sb_free(&(it->images));
  sb_free(&(it->caller));
  TKMEM_FREE(it->tool);
  TKMEM_FREE(it);
}

void tr_free(transcript_t* tr) {
  int32_t i;
  for (i = 0; i < tr->n; i++) item_free(tr->v[i]);
  TKMEM_FREE(tr->v);
  tr_init(tr);
}

void tr_clear(transcript_t* tr) {
  int32_t i;
  for (i = 0; i < tr->n; i++) item_free(tr->v[i]);
  tr->n = 0;
  tr->pending = 0;
}

static bool_t tr_push(transcript_t* tr, item_t* it) {
  if (tr->n == tr->cap) {
    item_t** nv;
    tr->cap = tr->cap == 0 ? 32 : tr->cap * 2;
    /* 先赋临时指针再判空：p = TKMEM_REALLOC(p,..) 失败时旧表连同里面全丢，
     * 接着 tr->v[tr->n++] 还是空指针解引用。 */
    nv = (item_t**)TKMEM_REALLOC(tr->v, sizeof(item_t*) * (size_t)tr->cap);
    if (nv == NULL) {
      tr->cap = tr->n;
      item_free(it);
      return FALSE;
    }
    tr->v = nv;
  }
  tr->v[tr->n++] = it;
  return TRUE;
}

static int64_t s_item_uid = 0; /* 进程内不重复：只有 tr_append 发号，换会话也不从头数 */

item_t* tr_append(transcript_t* tr, item_type_t type, const char* key) {
  item_t* it = TKMEM_ZALLOC(item_t);
  if (it == NULL) return NULL;
  it->seq = tr->next_seq++;
  it->uid = ++s_item_uid;
  it->type = type;
  it->status = ST_DONE;
  it->dirty = TRUE;
  sb_init(&(it->text));
  sb_init(&(it->meta));
  sb_init(&(it->args));
  sb_init(&(it->result));
  sb_init(&(it->images));
  sb_init(&(it->caller));
  if (key != NULL) tk_strncpy(it->key, key, sizeof(it->key) - 1);
  if (!tr_push(tr, it)) return NULL; /* 入不了表就已被释放：不能把废指针递回调用方 */
  return it;
}

item_t* tr_find(transcript_t* tr, const char* key) {
  int32_t i;
  if (key == NULL || *key == '\0') return NULL;
  for (i = tr->n - 1; i >= 0; i--) {
    if (tk_str_eq(tr->v[i]->key, key)) return tr->v[i];
  }
  return NULL;
}

item_t* tr_last(transcript_t* tr, item_type_t type) {
  int32_t i;
  for (i = tr->n - 1; i >= 0; i--) {
    if (tr->v[i]->type == type) return tr->v[i];
  }
  return NULL;
}

bool_t tr_remove(transcript_t* tr, item_t* it) {
  int32_t i;
  return_value_if_fail(tr != NULL && it != NULL, FALSE);
  for (i = 0; i < tr->n; i++) {
    if (tr->v[i] != it) continue;
    item_free(it);
    tr->n--;
    for (; i < tr->n; i++) tr->v[i] = tr->v[i + 1];
    return TRUE;
  }
  return FALSE;
}

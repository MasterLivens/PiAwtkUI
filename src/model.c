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

static void tr_push(transcript_t* tr, item_t* it) {
  if (tr->n == tr->cap) {
    int32_t new_cap = tr->cap == 0 ? 32 : tr->cap * 2;
    item_t** grown;
    if (new_cap < tr->cap) {
      item_free(it); /* cap 溢出，丢弃这一条也不写越界 */
      return;
    }
    grown = (item_t**)TKMEM_REALLOC(tr->v, sizeof(item_t*) * (size_t)new_cap);
    if (grown == NULL) {
      item_free(it); /* 扩容失败：丢弃新项，保留旧数组 */
      return;
    }
    tr->v = grown;
    tr->cap = new_cap;
  }
  tr->v[tr->n++] = it;
}

item_t* tr_append(transcript_t* tr, item_type_t type, const char* key) {
  item_t* it = TKMEM_ZALLOC(item_t);
  if (it == NULL) return NULL;
  it->seq = tr->next_seq++;
  it->type = type;
  it->status = ST_DONE;
  it->dirty = TRUE;
  sb_init(&(it->text));
  sb_init(&(it->meta));
  sb_init(&(it->args));
  sb_init(&(it->result));
  if (key != NULL) tk_strncpy(it->key, key, sizeof(it->key) - 1);
  tr_push(tr, it);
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

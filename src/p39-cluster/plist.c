#include "plist.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEEPEST 16              /* of lists within lists */

static const char *const names[] = { "dict", "array", "string", "integer", "real", "date", "data", "true", "false" };

static void *room(void *old, size_t size)
{
    void *p = realloc(old, size);

    if (!p) abort();
    return p;
}

static value *fresh(int kind, const char *text)
{
    value *v = room(NULL, sizeof *v);

    memset(v, 0, sizeof *v);
    v->kind = kind;
    if (text) v->text = strcpy(room(NULL, strlen(text) + 1), text);
    return v;
}

value *newDict(void) { return fresh(DICT, NULL); }
value *newArray(void) { return fresh(ARRAY, NULL); }
value *newText(const char *text) { return fresh(STRING, text); }
value *newTruth(int truth) { return fresh(truth ? TRUTH : FALSITY, NULL); }

value *newNumber(long long number)
{
    char text[32];

    snprintf(text, sizeof text, "%lld", number);
    return fresh(INTEGER, text);
}

value *newDate(time_t date)
{
    char text[32] = "";
    struct tm parts;

    if (gmtime_r(&date, &parts)) strftime(text, sizeof text, "%Y-%m-%dT%H:%M:%SZ", &parts);
    return fresh(DATE, text);
}

void discard(value *v)
{
    int i;

    if (!v) return;
    for (i = 0; i < v->count; i++) {
        if (v->keys) free(v->keys[i]);
        discard(v->items[i]);
    }
    free(v->keys);
    free(v->items);
    free(v->text);
    free(v);
}

void append(value *array, value *v)
{
    array->items = room(array->items, (array->count + 1) * sizeof *array->items);
    array->items[array->count++] = v;
}

void set(value *dict, const char *key, value *v)
{
    int i;

    for (i = 0; i < dict->count; i++)
        if (!strcmp(dict->keys[i], key)) { discard(dict->items[i]); dict->items[i] = v; return; }
    dict->keys = room(dict->keys, (dict->count + 1) * sizeof *dict->keys);
    dict->keys[dict->count] = strcpy(room(NULL, strlen(key) + 1), key);
    append(dict, v);
}

value *get(const value *dict, const char *key)
{
    int i;

    for (i = 0; dict && dict->kind == DICT && i < dict->count; i++)
        if (!strcmp(dict->keys[i], key)) return dict->items[i];
    return NULL;
}

value *copyOf(const value *v)
{
    value *c = v ? fresh(v->kind, v->text) : NULL;
    int i;

    for (i = 0; v && i < v->count; i++)
        if (v->kind == DICT) set(c, v->keys[i], copyOf(v->items[i]));
        else append(c, copyOf(v->items[i]));
    return c;
}

const char *textOfValue(const value *v) { return v && v->kind == STRING ? v->text : NULL; }
long long numberOfValue(const value *v) { return v && v->kind == INTEGER ? strtoll(v->text, NULL, 10) : 0; }

/* ------------------------------------------------------------ writing */

typedef struct { char *text; size_t length, size; } sheet;

static void add(sheet *s, const char *text, size_t length)
{
    if (s->length + length + 1 > s->size) s->text = room(s->text, s->size = 2 * (s->length + length + 1));
    memcpy(s->text + s->length, text, length);
    s->text[s->length += length] = 0;
}

static void addText(sheet *s, const char *text)
{
    for (; *text; text++) {
        unsigned char c = *text;
        if (c == '<') add(s, "&lt;", 4);
        else if (c == '>') add(s, "&gt;", 4);
        else if (c == '&') add(s, "&amp;", 5);
        else if (c >= ' ' || c == '\n' || c == '\t') add(s, text, 1);          /* XML has no place for other control characters */
    }
}

static void addTag(sheet *s, const char *form, const char *name)
{
    char tag[32];

    add(s, tag, snprintf(tag, sizeof tag, form, name));
}

static void addValue(sheet *s, const value *v)
{
    int i;

    if (v->kind == TRUTH || v->kind == FALSITY) { addTag(s, "<%s/>\n", names[v->kind]); return; }
    addTag(s, "<%s>", names[v->kind]);
    if (v->text) addText(s, v->text);
    else add(s, "\n", 1);
    for (i = 0; i < v->count; i++) {
        if (v->kind == DICT) { add(s, "<key>", 5); addText(s, v->keys[i]); add(s, "</key>", 6); }
        addValue(s, v->items[i]);
    }
    addTag(s, "</%s>\n", names[v->kind]);
}

char *writeList(const value *v, size_t *length)
{
    static const char head[] = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n<plist version=\"1.0\">\n";
    sheet s = { NULL, 0, 0 };

    add(&s, head, sizeof head - 1);
    addValue(&s, v);
    add(&s, "</plist>\n", 9);
    *length = s.length;
    return s.text;
}

/* ------------------------------------------------------------ reading: what comes in may be anything */

typedef struct { const char *at, *end; } place;

static int begins(place *p, const char *text)
{
    size_t n = strlen(text);

    return (size_t)(p->end - p->at) >= n && !memcmp(p->at, text, n);
}

static int past(place *p, const char *text)     /* goes behind the next <text> */
{
    for (; p->at < p->end; p->at++)
        if (begins(p, text)) { p->at += strlen(text); return 1; }
    return 0;
}

static int skip(place *p)                       /* to the next element */
{
    for (;;) {
        while (p->at < p->end && strchr(" \t\r\n", *p->at) && *p->at) p->at++;
        if (begins(p, "<!--")) { if (!past(p, "-->")) return 0; }
        else if (begins(p, "<?")) { if (!past(p, "?>")) return 0; }
        else if (begins(p, "<!")) { if (!past(p, ">")) return 0; }
        else return p->at < p->end;
    }
}

/* A tag, without what stands behind its name: *shape is 0 for <name>, 1 for <name/>, 2 for </name>. */
static int tag(place *p, char name[16], int *shape)
{
    int n = 0;

    if (!skip(p) || *p->at++ != '<') return 0;
    *shape = 0;
    if (p->at < p->end && *p->at == '/') { *shape = 2; p->at++; }
    while (p->at < p->end && n < 15 && *p->at >= 'a' && *p->at <= 'z') name[n++] = *p->at++;
    name[n] = 0;
    if (!n || !past(p, ">")) return 0;
    if (!*shape && p->at[-2] == '/') *shape = 1;
    return 1;
}

static int isUTF8(const char *text)
{
    const unsigned char *c = (const unsigned char *)text;

    while (*c) {
        int more = *c < 0x80 ? 0 : *c >= 0xc2 && *c < 0xe0 ? 1 : *c >= 0xe0 && *c < 0xf0 ? 2 : *c >= 0xf0 && *c < 0xf5 ? 3 : -1;
        if (more < 0 || (*c == 0xe0 && c[1] < 0xa0) || (*c == 0xed && c[1] > 0x9f) || (*c == 0xf0 && c[1] < 0x90) || (*c == 0xf4 && c[1] > 0x8f)) return 0;
        for (c++; more--; c++) if ((*c & 0xc0) != 0x80) return 0;
    }
    return 1;
}

static char *content(place *p, const char *name)        /* up to the end tag, which it goes behind; NULL when it is broken */
{
    static const struct { const char *code; char c; } codes[] = { { "&lt;", '<' }, { "&gt;", '>' }, { "&amp;", '&' }, { "&quot;", '"' }, { "&apos;", '\'' } };
    char *text = room(NULL, p->end - p->at + 1), ending[16];
    int shape;
    unsigned i;
    size_t n = 0;

    while (p->at < p->end && *p->at && *p->at != '<') {
        if (*p->at != '&') { text[n++] = *p->at++; continue; }
        for (i = 0; i < sizeof codes / sizeof *codes && !begins(p, codes[i].code); i++) { }
        if (i == sizeof codes / sizeof *codes) break;
        text[n++] = codes[i].c;
        p->at += strlen(codes[i].code);
    }
    text[n] = 0;
    if (p->at < p->end && *p->at == '<' && tag(p, ending, &shape) && shape == 2 && !strcmp(ending, name) && isUTF8(text)) return room(text, n + 1);
    free(text);
    return NULL;
}

static int isOf(int kind, const char *text)             /* a number, a date or data is written as one */
{
    static const char date[] = "0000-00-00T00:00:00Z";
    size_t n = strlen(text), i;

    switch (kind) {
    case INTEGER: return n && n < 21 && strspn(text + (*text == '-'), "0123456789") == n - (*text == '-') && text[n - 1] != '-';
    case REAL: return n && n < 32 && strspn(text, "0123456789+-.eE") == n;
    case DATA: return strspn(text, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/= \t\r\n") == n;
    case DATE:
        for (i = 0; i < n && i < sizeof date - 1; i++) if (date[i] == '0' ? text[i] < '0' || text[i] > '9' : text[i] != date[i]) return 0;
        return n == sizeof date - 1;
    }
    return 1;
}

static value *element(place *p, int depth, int *ended)  /* *ended, when it is asked for: the end tag of the list around it came instead */
{
    char name[16], *text, *key = NULL;
    int shape, kind, end = 0;
    value *v, *item;

    if (ended) *ended = 0;
    if (depth > DEEPEST || !tag(p, name, &shape)) return NULL;
    if (shape == 2) { if (ended) *ended = 1; return NULL; }
    for (kind = DICT; kind <= FALSITY && strcmp(names[kind], name); kind++) { }
    if (kind > FALSITY) return NULL;
    if (shape == 1) return isOf(kind, "") ? fresh(kind, kind >= STRING && kind <= DATA ? "" : NULL) : NULL;
    if (kind > ARRAY) {
        if (!(text = content(p, name))) return NULL;
        v = isOf(kind, text) ? fresh(kind, kind <= DATA ? text : NULL) : NULL;
        free(text);
        return v;
    }
    v = fresh(kind, NULL);
    for (;;) {
        if (kind == DICT) {
            place before = *p;
            if (!tag(p, name, &shape)) break;
            if (shape == 2) { end = 1; break; }
            if (strcmp(name, "key") || shape || !(key = content(p, "key"))) { *p = before; break; }
        }
        item = element(p, depth + 1, kind == ARRAY ? &end : NULL);
        if (item && kind == DICT) set(v, key, item);
        else if (item) append(v, item);
        free(key);
        key = NULL;
        if (!item) break;
    }
    if (end) return v;
    discard(v);
    return NULL;
}

value *readList(const char *text, size_t length)
{
    place p = { text, text + length };
    char name[16];
    int shape;

    return tag(&p, name, &shape) && !strcmp(name, "plist") && !shape ? element(&p, 0, NULL) : NULL;
}

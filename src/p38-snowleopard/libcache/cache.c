/* The cache functions of libSystem, written from <cache.h>, <cache_callbacks.h> and the names libSystem gives: Apple publishes no source.
 * A table of keys with chains; values that nobody holds are kept in the order of their last use, and the oldest go when the
 * limits are passed. */
#include <cache.h>
#include <cache_callbacks.h>

#include <errno.h>
#include <malloc/malloc.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct entry {
	struct entry *next;             /* in its chain */
	struct entry *older, *newer;    /* among the values nobody holds */
	struct entry *by_value;         /* in the chain of values */
	void *key, *value;
	uintptr_t hash;
	cache_cost_t cost;
	uint32_t holders;
	bool removed;                   /* no longer found by its key; goes with its last holder */
	bool purgeable;
};

struct cache_s {
	cache_attributes_t attributes;
	pthread_mutex_t lock;
	char *name;
	struct entry **keys, **values;
	size_t slots, count;
	cache_cost_t cost;
	struct entry *oldest, *newest;
	size_t count_hint, cost_hint;   /* 0: none */
	uint32_t hits, lookups;
};

/* what cache_get_info gives, in the caller's hands to free */
struct cache_info {
	uint32_t version;
	uint32_t entries, unheld;
	uint32_t hits, lookups;
	uint32_t reserved;
	uint32_t slots;
};

#define FIRST_SLOTS 16          /* a power of two */

int cache_set_count_hint(cache_t *, size_t);
int cache_set_cost_hint(cache_t *, size_t);
size_t cache_get_count_hint(cache_t *);
size_t cache_get_cost_hint(cache_t *);
int cache_set_name(cache_t *, const char *);
const char *cache_get_name(cache_t *);
struct cache_info *cache_get_info(cache_t *);
int cache_invoke(cache_t *, void (*)(void *key, void *value, void *user_data), void *user_data);
void cache_print(cache_t *);
void cache_print_stats(cache_t *);
uintptr_t cache_hash_byte_string(const char *, size_t);

static uintptr_t
mix(uintptr_t h)
{
	h ^= h >> 15;
	h *= 0x9e3779b1u;
	return h ^ h >> 13;
}

static struct entry **
slot(struct entry **table, size_t slots, uintptr_t h)
{
	return &table[mix(h) & (slots - 1)];
}

static uintptr_t
hash(cache_t *c, void *key)
{
	return c->attributes.key_hash_cb(key, c->attributes.user_data);
}

static struct entry *
find(cache_t *c, void *key, uintptr_t h)
{
	struct entry *e;
	for (e = *slot(c->keys, c->slots, h); e != NULL; e = e->next) {
		if (e->hash == h && c->attributes.key_is_equal_cb(e->key, key, c->attributes.user_data)) {
			return e;
		}
	}
	return NULL;
}

static void
take_out(struct entry **at, struct entry *e, bool by_value)
{
	while (*at != e) {
		at = by_value ? &(*at)->by_value : &(*at)->next;
	}
	*at = by_value ? e->by_value : e->next;
}

static void
unlist(cache_t *c, struct entry *e)
{
	*(e->older != NULL ? &e->older->newer : &c->oldest) = e->newer;
	*(e->newer != NULL ? &e->newer->older : &c->newest) = e->older;
	e->older = e->newer = NULL;
}

static void
list(cache_t *c, struct entry *e)
{
	e->older = c->newest;
	*(c->newest != NULL ? &c->newest->newer : &c->oldest) = e;
	c->newest = e;
}

static void
let_go(cache_t *c, struct entry *e)
{
	take_out(slot(c->values, c->slots, (uintptr_t)e->value), e, true);
	if (c->attributes.key_release_cb != NULL) {
		c->attributes.key_release_cb(e->key, c->attributes.user_data);
	}
	c->attributes.value_release_cb(e->value, c->attributes.user_data);
	free(e);
}

/* off the table of keys; gone at once when nobody holds the value */
static void
drop(cache_t *c, struct entry *e)
{
	take_out(slot(c->keys, c->slots, e->hash), e, false);
	c->count--;
	c->cost -= e->cost;
	e->removed = true;
	if (e->holders == 0) {
		unlist(c, e);
		let_go(c, e);
	}
}

static void
obey_limits(cache_t *c)
{
	while (c->oldest != NULL && ((c->count_hint != 0 && c->count > c->count_hint) || (c->cost_hint != 0 && c->cost > c->cost_hint))) {
		drop(c, c->oldest);
	}
}

static int
grow(cache_t *c)
{
	size_t slots = c->slots * 2, i;
	struct entry **keys = calloc(slots, sizeof(*keys)), **values = calloc(slots, sizeof(*values)), *e, *next, **to;
	if (keys == NULL || values == NULL) {
		free(keys);
		free(values);
		return ENOMEM;
	}
	for (i = 0; i < c->slots; i++) {
		for (e = c->keys[i]; e != NULL; e = next) {
			next = e->next;
			to = slot(keys, slots, e->hash);
			e->next = *to;
			*to = e;
		}
		for (e = c->values[i]; e != NULL; e = next) {
			next = e->by_value;
			to = slot(values, slots, (uintptr_t)e->value);
			e->by_value = *to;
			*to = e;
		}
	}
	free(c->keys);
	free(c->values);
	c->keys = keys;
	c->values = values;
	c->slots = slots;
	return 0;
}

int
cache_create(const char *name, cache_attributes_t *attributes, cache_t **out)
{
	cache_t *c;
	if (name == NULL || attributes == NULL || out == NULL || attributes->version != CACHE_ATTRIBUTES_VERSION_1 ||
	    attributes->key_hash_cb == NULL || attributes->key_is_equal_cb == NULL || attributes->value_release_cb == NULL) {
		return EINVAL;
	}
	c = calloc(1, sizeof(*c));
	if (c == NULL) {
		return ENOMEM;
	}
	c->attributes = *attributes;
	c->slots = FIRST_SLOTS;
	c->name = strdup(name);
	c->keys = calloc(c->slots, sizeof(*c->keys));
	c->values = calloc(c->slots, sizeof(*c->values));
	if (c->name == NULL || c->keys == NULL || c->values == NULL) {
		free(c->name);
		free(c->keys);
		free(c->values);
		free(c);
		return ENOMEM;
	}
	pthread_mutex_init(&c->lock, NULL);
	*out = c;
	return 0;
}

int
cache_set_and_retain(cache_t *c, void *key, void *value, cache_cost_t cost)
{
	struct entry *e, *old, **to;
	if (c == NULL) {
		return EINVAL;
	}
	e = calloc(1, sizeof(*e));
	if (e == NULL) {
		return ENOMEM;
	}
	pthread_mutex_lock(&c->lock);
	if (c->count >= c->slots && grow(c) != 0) {
		pthread_mutex_unlock(&c->lock);
		free(e);
		return ENOMEM;
	}
	e->hash = hash(c, key);
	old = find(c, key, e->hash);
	e->key = key;
	e->value = value;
	e->cost = cost;
	e->holders = 1;
	if (c->attributes.key_retain_cb != NULL) {
		c->attributes.key_retain_cb(key, &e->key, c->attributes.user_data);
	}
	if (old != NULL) {
		drop(c, old);
	}
	to = slot(c->keys, c->slots, e->hash);
	e->next = *to;
	*to = e;
	to = slot(c->values, c->slots, (uintptr_t)value);
	e->by_value = *to;
	*to = e;
	c->count++;
	c->cost += cost;
	obey_limits(c);
	pthread_mutex_unlock(&c->lock);
	return 0;
}

int
cache_get_and_retain(cache_t *c, void *key, void **value)
{
	struct entry *e;
	int error = ENOENT;
	if (c == NULL || value == NULL) {
		return EINVAL;
	}
	*value = NULL;
	pthread_mutex_lock(&c->lock);
	c->lookups++;
	e = find(c, key, hash(c, key));
	if (e != NULL && e->holders == 0) {
		unlist(c, e);
		if (e->purgeable) {
			e->purgeable = false;
			if (!c->attributes.value_make_nonpurgeable_cb(e->value, c->attributes.user_data)) {
				list(c, e);     /* its memory was taken meanwhile */
				drop(c, e);
				e = NULL;
			}
		}
	}
	if (e != NULL) {
		e->holders++;
		c->hits++;
		*value = e->value;
		error = 0;
	}
	pthread_mutex_unlock(&c->lock);
	return error;
}

int
cache_release_value(cache_t *c, void *value)
{
	struct entry *e;
	if (c == NULL) {
		return EINVAL;
	}
	pthread_mutex_lock(&c->lock);
	for (e = *slot(c->values, c->slots, (uintptr_t)value); e != NULL && (e->value != value || e->holders == 0); e = e->by_value) {
	}
	if (e != NULL && --e->holders == 0) {
		if (e->removed) {
			let_go(c, e);
		} else {
			if (c->attributes.value_make_purgeable_cb != NULL && c->attributes.value_make_nonpurgeable_cb != NULL) {
				c->attributes.value_make_purgeable_cb(e->value, c->attributes.user_data);
				e->purgeable = true;
			}
			list(c, e);
			obey_limits(c);
		}
	}
	pthread_mutex_unlock(&c->lock);
	return e != NULL ? 0 : ENOENT;
}

int
cache_remove(cache_t *c, void *key)
{
	struct entry *e;
	if (c == NULL) {
		return EINVAL;
	}
	pthread_mutex_lock(&c->lock);
	e = find(c, key, hash(c, key));
	if (e != NULL) {
		drop(c, e);
	}
	pthread_mutex_unlock(&c->lock);
	return e != NULL ? 0 : ENOENT;
}

static void
remove_all(cache_t *c)
{
	size_t i;
	for (i = 0; i < c->slots; i++) {
		while (c->keys[i] != NULL) {
			drop(c, c->keys[i]);
		}
	}
}

int
cache_remove_all(cache_t *c)
{
	if (c == NULL) {
		return EINVAL;
	}
	pthread_mutex_lock(&c->lock);
	remove_all(c);
	pthread_mutex_unlock(&c->lock);
	return 0;
}

int
cache_destroy(cache_t *c)
{
	size_t i;
	if (c == NULL) {
		return EINVAL;
	}
	pthread_mutex_lock(&c->lock);
	for (i = 0; i < c->slots; i++) {
		if (c->values[i] != NULL) {
			struct entry *e;
			for (e = c->values[i]; e != NULL; e = e->by_value) {
				if (e->holders != 0) {
					pthread_mutex_unlock(&c->lock);
					return EAGAIN;
				}
			}
		}
	}
	remove_all(c);
	pthread_mutex_unlock(&c->lock);
	pthread_mutex_destroy(&c->lock);
	free(c->name);
	free(c->keys);
	free(c->values);
	free(c);
	return 0;
}

int
cache_set_count_hint(cache_t *c, size_t count)
{
	pthread_mutex_lock(&c->lock);
	c->count_hint = count;
	obey_limits(c);
	pthread_mutex_unlock(&c->lock);
	return 0;
}

int
cache_set_cost_hint(cache_t *c, size_t cost)
{
	pthread_mutex_lock(&c->lock);
	c->cost_hint = cost;
	obey_limits(c);
	pthread_mutex_unlock(&c->lock);
	return 0;
}

size_t
cache_get_count_hint(cache_t *c)
{
	return c->count_hint;
}

size_t
cache_get_cost_hint(cache_t *c)
{
	return c->cost_hint;
}

int
cache_set_name(cache_t *c, const char *name)
{
	char *copy = strdup(name);
	if (copy == NULL) {
		return ENOMEM;
	}
	free(c->name);
	c->name = copy;
	return 0;
}

const char *
cache_get_name(cache_t *c)
{
	return c->name;
}

struct cache_info *
cache_get_info(cache_t *c)
{
	struct cache_info *info;
	struct entry *e;
	if (c == NULL || (info = calloc(1, sizeof(*info))) == NULL) {
		return NULL;
	}
	pthread_mutex_lock(&c->lock);
	info->version = 1;
	info->entries = (uint32_t)c->count;
	for (e = c->oldest; e != NULL; e = e->newer) {
		info->unheld++;
	}
	info->hits = c->hits;
	info->lookups = c->lookups;
	info->slots = (uint32_t)c->slots;
	pthread_mutex_unlock(&c->lock);
	return info;
}

int
cache_invoke(cache_t *c, void (*function)(void *, void *, void *), void *user_data)
{
	struct entry *e;
	size_t i;
	if (c == NULL || function == NULL) {
		return EINVAL;
	}
	pthread_mutex_lock(&c->lock);
	for (i = 0; i < c->slots; i++) {
		for (e = c->keys[i]; e != NULL; e = e->next) {
			if (!e->purgeable) {
				function(e->key, e->value, user_data);
			}
		}
	}
	pthread_mutex_unlock(&c->lock);
	return 0;
}

void
cache_print_stats(cache_t *c)
{
	if (c == NULL) {
		return;
	}
	pthread_mutex_lock(&c->lock);
	printf("cache %s: %lu keys in %lu slots, cost %lu, %u of %u lookups found\n", c->name, (unsigned long)c->count,
	    (unsigned long)c->slots, (unsigned long)c->cost, c->hits, c->lookups);
	pthread_mutex_unlock(&c->lock);
}

void
cache_print(cache_t *c)
{
	struct entry *e;
	size_t i;
	if (c == NULL) {
		return;
	}
	cache_print_stats(c);
	pthread_mutex_lock(&c->lock);
	for (i = 0; i < c->slots; i++) {
		for (e = c->keys[i]; e != NULL; e = e->next) {
			printf("  key %p, value %p, cost %lu, %u holders\n", e->key, e->value, (unsigned long)e->cost, e->holders);
		}
	}
	pthread_mutex_unlock(&c->lock);
}

uintptr_t
cache_hash_byte_string(const char *bytes, size_t length)
{
	uint32_t h = 2166136261u;
	size_t i;
	for (i = 0; i < length; i++) {
		h = (h ^ (unsigned char)bytes[i]) * 16777619u;
	}
	return h;
}

uintptr_t
cache_key_hash_cb_cstring(void *key, void *user_data __unused)
{
	return cache_hash_byte_string(key, strlen(key));
}

uintptr_t
cache_key_hash_cb_integer(void *key, void *user_data __unused)
{
	return cache_hash_byte_string((const char *)&key, sizeof(key));
}

bool
cache_key_is_equal_cb_cstring(void *key1, void *key2, void *user_data __unused)
{
	return strcmp(key1, key2) == 0;
}

bool
cache_key_is_equal_cb_integer(void *key1, void *key2, void *user_data __unused)
{
	return key1 == key2;
}

void
cache_release_cb_free(void *key_or_value, void *user_data __unused)
{
	free(key_or_value);
}

bool
cache_value_make_nonpurgeable_cb(void *value, void *user_data __unused)
{
	return malloc_make_nonpurgeable(value) == 0;
}

void
cache_value_make_purgeable_cb(void *value, void *user_data __unused)
{
	malloc_make_purgeable(value);
}

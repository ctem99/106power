/* Property lists as text (XML), read and written without Mac OS X: the form in which nodes hand each other their figures (PROTOCOL.md). Plain C. */
#include <stddef.h>
#include <time.h>

enum { DICT, ARRAY, STRING, INTEGER, REAL, DATE, DATA, TRUTH, FALSITY };

typedef struct value {
    int kind, count;
    char *text;                 /* of all but dictionaries, arrays, true and false */
    char **keys;                /* of a dictionary */
    struct value **items;       /* of a dictionary or an array */
} value;

value *newDict(void);
value *newArray(void);
value *newText(const char *text);
value *newNumber(long long number);
value *newTruth(int truth);
value *newDate(time_t date);
value *copyOf(const value *v);
void discard(value *v);                                         /* with all that is in it */
void set(value *dict, const char *key, value *v);               /* takes v over */
void append(value *array, value *v);                            /* takes v over */
value *get(const value *dict, const char *key);                 /* NULL when it is not there; what it gives stays the dictionary's */
const char *textOfValue(const value *v);                        /* NULL when it is no text */
long long numberOfValue(const value *v);                        /* 0 when it is no number */
char *writeList(const value *v, size_t *length);
value *readList(const char *text, size_t length);               /* NULL when it is no property list */

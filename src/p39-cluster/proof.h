/* The proof that what a node says comes from one that has the cluster's key: HMAC-SHA256 (FIPS 180-4, RFC 2104). Plain C. */
#include <stddef.h>

#define DIGITS 64               /* of a proof, in hexadecimal */

/* over both parts as one text; <proof> has room for DIGITS + 1 */
void prove(const char *key, const char *head, const char *list, size_t length, char *proof);
/* takes as long for a wrong proof as for the right one */
int isProof(const char *given, const char *right);
/* 32 digits that nobody has seen; 0 when the system has none */
int freshNumber(char number[33]);

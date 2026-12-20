/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef KEY_H
#define KEY_H
#include <stdbool.h>
#include <stddef.h>

#define KEY_INPUT_MAX 1024                /* of what is asked to be added */
#define KEY_NAME_MAX 64
#define KEY_LINE_MAX (KEY_INPUT_MAX + 1 + KEY_NAME_MAX) /* of what is kept, with a name of its own */

enum key_result { KEY_OK, KEY_BAD, KEY_WEAK, KEY_PRIVATE };

struct key {
    char type[48];                 /* as in the line: ssh-ed25519 */
    char text[KEY_LINE_MAX];       /* the key in base64 */
    char id[64];                   /* SHA256:... as ssh-keygen -l prints it */
    char name[KEY_NAME_MAX + 1];   /* the comment, cleaned; can be empty */
    unsigned bits;
};

/* One public key, "type base64 comment". Nothing before the type: no options. */
enum key_result key_parse(const char *line, size_t len, struct key *k);

/* The key of a line that may have options and be of any strength: only to show it */
bool key_find(const char *line, size_t len, struct key *k);

/* UTF-8 without control characters, at most KEY_NAME_MAX bytes */
void key_clean_name(const char *in, size_t len, char out[KEY_NAME_MAX + 1]);

#endif

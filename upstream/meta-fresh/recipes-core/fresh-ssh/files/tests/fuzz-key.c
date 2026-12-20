/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "../key.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    struct key k, again;
    char line[KEY_LINE_MAX + KEY_NAME_MAX + 64], name[KEY_NAME_MAX + 1];

    if (key_parse((const char *)data, size, &k) == KEY_OK) {
        /* What is written of it is the same key, on one line, with nothing else */
        size_t n = strlen(strcpy(line, k.type));

        line[n++] = ' ';
        n += strlen(strcpy(line + n, k.text));
        line[n++] = ' ';
        n += strlen(strcpy(line + n, k.name));
        if (strchr(line, '\n') || key_parse(line, n, &again) != KEY_OK || strcmp(k.id, again.id))
            abort();
    }
    key_find((const char *)data, size, &k);
    key_clean_name((const char *)data, size, name);
    key_clean_name(name, strlen(name), k.name);
    if (strcmp(name, k.name))
        abort();
    return 0;
}

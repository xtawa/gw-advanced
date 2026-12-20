/* SPDX-License-Identifier: GPL-2.0-or-later */
/* test-key DIR: DIR has keys made by ssh-keygen, with what it says about them (make-keys.sh) */
#include "../key.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *dir;
static unsigned checks;

static char *slurp(const char *name, size_t *len)
{
    char path[512], *text = malloc(65536);
    FILE *f;

    snprintf(path, sizeof(path), "%s/%s", dir, name);
    f = fopen(path, "r");
    if (!f) {
        perror(path);
        exit(1);
    }
    *len = fread(text, 1, 65535, f);
    text[*len] = 0;
    fclose(f);
    return text;
}

static void expect(const char *what, const char *line, size_t len, enum key_result want)
{
    char *copy = malloc(len + 1); /* exactly as long, for the sanitizer */
    struct key k;
    enum key_result got;

    memcpy(copy, line, len);
    copy = realloc(copy, len ? len : 1);
    got = key_parse(copy, len, &k);
    if (got != want) {
        printf("%s: %d, not %d\n", what, got, want);
        exit(1);
    }
    free(copy);
    checks++;
}

static void file(const char *name, enum key_result want, unsigned bits)
{
    char pub[64], fp[64], *text, *print;
    size_t len, n;
    struct key k;

    snprintf(pub, sizeof(pub), "%s.pub", name);
    snprintf(fp, sizeof(fp), "%s.fp", name);
    text = slurp(pub, &len);
    print = slurp(fp, &n);
    expect(name, text, len, want);
    key_parse(text, len, &k);
    print[strcspn(print, "\n")] = 0;
    if (strcmp(k.id, print) || k.bits != bits) {
        printf("%s: %s %u, ssh-keygen says %s %u\n", name, k.id, k.bits, print, bits);
        exit(1);
    }
    free(text);
    free(print);
}

static size_t word_length(const char *p)
{
    return strcspn(p, " ");
}

static void name(const char *in, const char *want)
{
    char out[KEY_NAME_MAX + 1];

    key_clean_name(in, strlen(in), out);
    if (strcmp(out, want)) {
        printf("name: \"%s\", not \"%s\"\n", out, want);
        exit(1);
    }
    checks++;
}

int main(int argc, char **argv)
{
    static const char *const before[] = {
        "command=\"/bin/sh\" ", "from=\"*\" ", "environment=\"A=b\" ", "cert-authority ", "no-pty ", "restrict,pty ",
        "# ", "x ", "\n", "ssh-ed25519\n",
    };
    char *ed, buf[4096];
    size_t len, n;
    struct key k;

    assert(argc == 2);
    dir = argv[1];
    file("ed25519", KEY_OK, 256);
    file("ecdsa256", KEY_OK, 256);
    file("ecdsa384", KEY_OK, 384);
    file("ecdsa521", KEY_OK, 521);
    file("rsa3072", KEY_OK, 3072);
    file("rsa4096", KEY_OK, 4096);
    file("rsa2048", KEY_WEAK, 2048);

    ed = slurp("ed25519.pub", &len);
    len = strcspn(ed, "\n");
    expect("as it is", ed, len, KEY_OK);
    key_parse(ed, len, &k);
    assert(!strcmp(k.name, "me@here") && !strcmp(k.type, "ssh-ed25519"));
    for (size_t i = 0; i < sizeof(before) / sizeof(*before); i++) {
        n = (size_t)snprintf(buf, sizeof(buf), "%s%.*s", before[i], (int)len, ed);
        expect(before[i], buf, n, KEY_BAD);
    }
    n = (size_t)snprintf(buf, sizeof(buf), "%.*s\n%.*s", (int)len, ed, (int)len, ed);
    expect("two lines", buf, n, KEY_BAD);
    n = (size_t)snprintf(buf, sizeof(buf), "%.*s\r%.*s", (int)len, ed, (int)len, ed);
    expect("two lines, CR", buf, n, KEY_BAD);
    n = (size_t)snprintf(buf, sizeof(buf), "  %.*s \r\n\n", (int)len, ed);
    expect("blanks and line ends around", buf, n, KEY_OK);
    memcpy(buf, ed, len);
    buf[len - 2] = 0;
    expect("NUL in the comment", buf, len, KEY_BAD);
    expect("nothing", "", 0, KEY_BAD);
    expect("only the type", "ssh-ed25519", 11, KEY_BAD);
    expect("not base64", "ssh-ed25519 AAAA!AAA x", 22, KEY_BAD);
    expect("a line that is cut", ed, 60, KEY_BAD);
    memcpy(buf, ed, len);
    memset(buf + len, 'x', sizeof(buf) - len);
    expect("as long as it may be", buf, KEY_LINE_MAX, KEY_OK);
    expect("one longer", buf, KEY_LINE_MAX + 1, KEY_BAD);
    n = (size_t)snprintf(buf, sizeof(buf), "%.*s PRIVATE KEY", (int)len, ed);
    expect("the words in a comment", buf, n, KEY_OK);

    /* The type of the line is not that of the key */
    n = (size_t)snprintf(buf, sizeof(buf), "ssh-rsa%s", ed + 11);
    expect("another type", buf, n, KEY_BAD);
    n = (size_t)snprintf(buf, sizeof(buf), "ssh-dss%s", ed + 11);
    expect("dss", buf, n, KEY_BAD);
    /* bytes after the key */
    n = (size_t)snprintf(buf, sizeof(buf), "%.*sAAAA x", (int)(12 + word_length(ed + 12)), ed);
    expect("longer", buf, n, KEY_BAD);

    for (int i = 0; i < 2; i++) {
        char *text = slurp(i ? "pem" : "ed25519", &n);

        expect("private", text, n, KEY_PRIVATE);
        free(text);
    }
    free(ed);
    ed = slurp("cert-cert.pub", &n);
    expect("certificate", ed, n, KEY_WEAK);
    free(ed);

    /* Only to be shown */
    ed = slurp("ed25519.pub", &len);
    len = strcspn(ed, "\n");
    n = (size_t)snprintf(buf, sizeof(buf), "command=\"echo \\\"a b\\\" ssh-rsa AAAA\",no-pty %.*s", (int)len, ed);
    assert(key_find(buf, n, &k) && !strcmp(k.name, "me@here"));
    assert(key_find(ed, len, &k) && !key_find("# x", 3, &k) && !key_find("", 0, &k) && !key_find("a \"b c", 6, &k));
    free(ed);
    ed = slurp("rsa2048.pub", &n);
    assert(key_find(ed, strcspn(ed, "\n"), &k) && k.bits == 2048);
    free(ed);

    name("me@here", "me@here");
    name("  a b  ", "a b");
    name("a\x1b[31mb\x07\n", "a[31mb");
    name("za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87", "za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87");
    name("\xff\xc3", "");
    name("\xc0\xaf\xed\xa0\x80\xf4\x90\x80\x80x", "x");
    name("a\xc2\x9b" "b\xe2\x80\xae" "c", "abc");
    name("0123456789012345678901234567890123456789012345678901234567890123456789",
         "0123456789012345678901234567890123456789012345678901234567890123");
    name("012345678901234567890123456789012345678901234567890123456789012\xc5\xbc",
         "012345678901234567890123456789012345678901234567890123456789012");
    printf("key: %u checks\n", checks);
    return 0;
}

/*
 * GW-Advanced Offline SELinux Binary Policy Patcher (libsepol).
 *
 * Replaces on-device magiskpolicy workflows with a deterministic, offline
 * Linux host patcher for Android SELinux binary policies (Policy v30+).
 *
 * Usage:
 *   sepolicy_patch <in_sepolicy> <rules.conf> <out_sepolicy> [--strict]
 *
 * Supported directives in rules.conf:
 *   allow <src_type> <dst_type> <class> { perm1 perm2 ... }
 *   permissive <type>
 */

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sepol/policydb/avtab.h>
#include <sepol/policydb/ebitmap.h>
#include <sepol/policydb/policydb.h>
#include <sepol/policydb/symtab.h>

static char *trim(char *s)
{
    while (*s && isspace((unsigned char)*s))
        s++;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1]))
        s[--len] = '\0';
    return s;
}

static uint32_t lookup_type(policydb_t *db, const char *name)
{
    type_datum_t *td = (type_datum_t *)hashtab_search(
        db->p_types.table, (hashtab_key_t)name);
    if (!td)
        return 0;
    return td->s.value;
}

static class_datum_t *lookup_class(policydb_t *db, const char *name)
{
    return (class_datum_t *)hashtab_search(
        db->p_classes.table, (hashtab_key_t)name);
}

static uint32_t lookup_perm_bit(class_datum_t *cd, const char *perm)
{
    perm_datum_t *pd = (perm_datum_t *)hashtab_search(
        cd->permissions.table, (hashtab_key_t)perm);
    if (!pd && cd->comdatum) {
        pd = (perm_datum_t *)hashtab_search(
            cd->comdatum->permissions.table, (hashtab_key_t)perm);
    }
    if (!pd)
        return 0;
    return (uint32_t)1u << (pd->s.value - 1);
}

static int add_allow_rule(policydb_t *db, const char *src_name,
                          const char *dst_name, const char *cls_name,
                          char *perms_str, int strict, int *added_cnt,
                          int *updated_cnt)
{
    uint32_t src = lookup_type(db, src_name);
    uint32_t dst = lookup_type(db, dst_name);
    class_datum_t *cd = lookup_class(db, cls_name);

    if (!src || !dst || !cd) {
        fprintf(stderr, "sepolicy_patch: %s missing symbol in allow %s %s %s\n",
                strict ? "ERROR" : "WARN", src_name, dst_name, cls_name);
        return strict ? -1 : 0;
    }

    uint32_t mask = 0;
    char *saveptr = NULL;
    for (char *tok = strtok_r(perms_str, " \t{}", &saveptr);
         tok != NULL;
         tok = strtok_r(NULL, " \t{}", &saveptr)) {
        uint32_t bit = lookup_perm_bit(cd, tok);
        if (!bit) {
            fprintf(stderr, "sepolicy_patch: %s unknown perm '%s' for class '%s'\n",
                    strict ? "ERROR" : "WARN", tok, cls_name);
            if (strict)
                return -1;
            continue;
        }
        mask |= bit;
    }
    if (!mask)
        return 0;

    avtab_key_t key;
    memset(&key, 0, sizeof(key));
    key.source_type = (uint16_t)src;
    key.target_type = (uint16_t)dst;
    key.target_class = (uint16_t)cd->s.value;
    key.specified = AVTAB_ALLOWED;

    avtab_datum_t *existing = avtab_search(&db->te_avtab, &key);
    if (existing) {
        uint32_t before = existing->data;
        existing->data |= mask;
        if (existing->data != before)
            (*updated_cnt)++;
    } else {
        avtab_datum_t datum;
        memset(&datum, 0, sizeof(datum));
        datum.data = mask;
        if (avtab_insert(&db->te_avtab, &key, &datum) != 0) {
            fprintf(stderr, "sepolicy_patch: avtab_insert failed for %s -> %s:%s\n",
                    src_name, dst_name, cls_name);
            return -1;
        }
        (*added_cnt)++;
    }
    return 0;
}

static int add_permissive(policydb_t *db, const char *type_name, int strict,
                          int *perm_cnt)
{
    uint32_t t = lookup_type(db, type_name);
    if (!t) {
        fprintf(stderr, "sepolicy_patch: %s unknown permissive type '%s'\n",
                strict ? "ERROR" : "WARN", type_name);
        return strict ? -1 : 0;
    }
    if (ebitmap_set_bit(&db->permissive_map, t, 1) != 0) {
        fprintf(stderr, "sepolicy_patch: failed setting permissive bit for '%s'\n",
                type_name);
        return -1;
    }
    (*perm_cnt)++;
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 4 || argc > 5) {
        fprintf(stderr, "Usage: %s <in_sepolicy> <rules.conf> <out_sepolicy> [--strict]\n",
                argv[0]);
        return 2;
    }

    const char *in_path = argv[1];
    const char *rules_path = argv[2];
    const char *out_path = argv[3];
    int strict = (argc == 5 && strcmp(argv[4], "--strict") == 0);

    FILE *fin = fopen(in_path, "rb");
    if (!fin) {
        fprintf(stderr, "sepolicy_patch: cannot open %s: %s\n", in_path, strerror(errno));
        return 1;
    }

    policydb_t db;
    if (policydb_init(&db) != 0) {
        fprintf(stderr, "sepolicy_patch: policydb_init failed\n");
        fclose(fin);
        return 1;
    }

    struct policy_file pf_in;
    policy_file_init(&pf_in);
    pf_in.type = PF_USE_STDIO;
    pf_in.fp = fin;

    if (policydb_read(&db, &pf_in, 0) != 0) {
        fprintf(stderr, "sepolicy_patch: policydb_read failed on %s\n", in_path);
        fclose(fin);
        policydb_destroy(&db);
        return 1;
    }
    fclose(fin);

    FILE *frules = fopen(rules_path, "r");
    if (!frules) {
        fprintf(stderr, "sepolicy_patch: cannot open rules %s: %s\n",
                rules_path, strerror(errno));
        policydb_destroy(&db);
        return 1;
    }

    int added = 0, updated = 0, permissives = 0, lineno = 0;
    char line[1024];
    while (fgets(line, sizeof(line), frules)) {
        lineno++;
        char *p = trim(line);
        if (*p == '\0' || *p == '#')
            continue;
        if (strncmp(p, "allow ", 6) == 0) {
            char src[128], dst[128], cls[128];
            int nread = 0;
            if (sscanf(p + 6, "%127s %127s %127s %n", src, dst, cls, &nread) < 3) {
                fprintf(stderr, "sepolicy_patch: syntax error at %s:%d: %s\n",
                        rules_path, lineno, p);
                fclose(frules);
                policydb_destroy(&db);
                return 1;
            }
            if (add_allow_rule(&db, src, dst, cls, p + 6 + nread, strict,
                               &added, &updated) != 0) {
                fclose(frules);
                policydb_destroy(&db);
                return 1;
            }
        } else if (strncmp(p, "permissive ", 11) == 0) {
            char tname[128];
            if (sscanf(p + 11, "%127s", tname) != 1) {
                fprintf(stderr, "sepolicy_patch: syntax error at %s:%d: %s\n",
                        rules_path, lineno, p);
                fclose(frules);
                policydb_destroy(&db);
                return 1;
            }
            if (add_permissive(&db, tname, strict, &permissives) != 0) {
                fclose(frules);
                policydb_destroy(&db);
                return 1;
            }
        } else {
            fprintf(stderr, "sepolicy_patch: unknown directive at %s:%d: %s\n",
                    rules_path, lineno, p);
            fclose(frules);
            policydb_destroy(&db);
            return 1;
        }
    }
    fclose(frules);

    FILE *fout = fopen(out_path, "wb");
    if (!fout) {
        fprintf(stderr, "sepolicy_patch: cannot open output %s: %s\n",
                out_path, strerror(errno));
        policydb_destroy(&db);
        return 1;
    }
    struct policy_file pf_out;
    policy_file_init(&pf_out);
    pf_out.type = PF_USE_STDIO;
    pf_out.fp = fout;

    if (policydb_write(&db, &pf_out) != 0) {
        fprintf(stderr, "sepolicy_patch: policydb_write failed\n");
        fclose(fout);
        policydb_destroy(&db);
        return 1;
    }
    uint32_t policyvers = db.policyvers;
    fclose(fout);
    policydb_destroy(&db);

    printf("sepolicy_patch: policy_v%u patched -> %s (allow_added=%d, allow_updated=%d, permissive=%d)\n",
           policyvers, out_path, added, updated, permissives);
    return 0;
}

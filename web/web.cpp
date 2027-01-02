/*
--------------------------------------------------------------------------------
This library is free software; you can redistribute it and/or
modify it under the terms of the GNU Library General Public
License as published by the Free Software Foundation; either
version 2 of the License, or (at your option) any later version.
This library is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
Library General Public License for more details.
You should have received a copy of the GNU Library General Public
License along with this library; if not, write to the
Free Software Foundation, Inc., 51 Franklin St, Fifth Floor,
Boston, MA  02110-1301, USA.
--------------------------------------------------------------------------------
*/

// Copyright (c) 2014-2019 John Seamons, ZL4VO/KF6VO

#include "kiwi.h"
#include "types.h"
#include "config.h"
#include "mem.h"
#include "misc.h"
#include "timer.h"
#include "web.h"
#include "net.h"
#include "coroutines.h"
#include "web/transport.h"
#include "nbuf.h"
#include "cfg.h"
#include "str.h"
#include "rx.h"
#include "rx_util.h"
#include "clk.h"
#include "ext_int.h"
#include "debug.h"
#include "services.h"

#include <string.h>
#include <ctype.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <stdlib.h>
#include <limits.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/stat.h>

#include <zlib.h>

// This file is compiled twice into two different object files:
// Once with EDATA_EMBED defined when installed as the production server in /usr/local/bin
// Once with EDATA_DEVEL defined when compiled into the build directory during development

#define MTR 0

static int bsearch_edatacomp(const void* key, const void* elem) {
    embedded_files_t* ef_elem = (embedded_files_t*)elem;
    return strcmp((char*)key, ef_elem->name);
}

static const char* edata_lookup(embedded_files_t files[], const char* name, size_t* size) {
    embedded_files_t* p;

#define EDATA_BSEARCH
#ifdef EDATA_BSEARCH
    // works because files[] is presorted by mkdata.pl script
    p = files;
    if (p->count == 0) { // determine count needed by bsearch()
        for (; p->name != NULL; p++) files[0].count++;
        p = files;
    }
    p = (embedded_files_t*)bsearch(name, p, p->count, sizeof(embedded_files_t), bsearch_edatacomp);
    if (p != NULL) {
        if (size != NULL) *size = p->size;
        return (const char*)p->data;
    }
#else
    for (p = files; p->name != NULL; p++) {
        if (strcmp(p->name, name) == 0) {
            if (size != NULL) *size = p->size;
            return (const char*)p->data;
        }
    }
#endif

    return NULL;
}

int web_caching_debug;

#ifndef WEB_ROOT_DIR
#define WEB_ROOT_DIR BUILD_DIR "/htdoc"
#endif
#ifndef RENDERED_WEBROOT
#define RENDERED_WEBROOT DIR_DATA "/webroot"
#endif

static bool html_uri(const char* uri) {
    if (uri == NULL || uri[0] == '/' || strncmp(uri, "htdoc/", 6) == 0 || strstr(uri, "..") != NULL)
        return false;
    const char* suffix = strrchr(uri, '.');
    return suffix != NULL && strcmp(suffix, ".html") == 0;
}

static char* read_file_alloc(const char* path, size_t* size, time_t* mtime) {
    struct stat st;
    if (stat(path, &st) < 0 || !S_ISREG(st.st_mode))
        return NULL;

    char* data = (char*)kiwi_imalloc("web_file", (size_t)st.st_size + 1);
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        kiwi_ifree(data, "web_file");
        return NULL;
    }

    size_t off = 0;
    while (off < (size_t)st.st_size) {
        ssize_t n = read(fd, data + off, (size_t)st.st_size - off);
        if (n <= 0) {
            close(fd);
            kiwi_ifree(data, "web_file");
            return NULL;
        }
        off += n;
    }
    close(fd);
    data[off] = '\0';
    *size = off;
    if (mtime != NULL)
        *mtime = st.st_mtime;
    return data;
}

static char* rendered_html_data(const char* uri, size_t* size, time_t* mtime) {
    if (!html_uri(uri))
        return NULL;

    char* path = NULL;
    if (asprintf(&path, "%s/%s", RENDERED_WEBROOT, uri) < 0)
        return NULL;
    char* data = read_file_alloc(path, size, mtime);
    kiwi_asfree(path);
    return data;
}

static const char* edata(const char* uri, bool cache_check, size_t* size, time_t* mtime, bool* is_file) {
    const char* data = NULL;
    bool absPath = (uri[0] == '/') || (strncmp(uri, "htdoc/", 6) == 0);
    const char *type, *subtype, *reason;
    char ctimebuf[CTIME_R_BUFSIZE];

    type = cache_check ? "cache check" : "fetch file";
    *is_file = false;

#ifdef EDATA_EMBED
    // The normal background daemon loads files from in-memory embedded data for speed.
    // In development mode these files are always loaded from the local filesystem.
    data = edata_lookup(edata_embed, uri, size);
    if (data) {
        // In production mode the only thing we have is the server binary build time.
        // But this is okay since because that's the origin of the data and the binary is
        // only updated when a software update occurs.
        *mtime = timer_server_build_unix_time();
        subtype = "edata_embed file";
        reason = "using server build";
    }
#endif

    // some large, seldom-changed files are always loaded from memory, even in development mode
    if (!data) {
        data = edata_lookup(edata_always, uri, size);
        if (data) {
            subtype = "edata_always file";
            // In production mode the only thing we have is the server binary build time.
            // But this is okay since because that's the origin of the data and the binary is
            // only updated when a software update occurs.
            *mtime = timer_server_build_unix_time();
            reason = "using server build";
        }
    }

    if (!data) {
        data = edata_lookup(edata_always2, uri, size);
        if (data) {
            subtype = "edata_always2 file";
            // In production mode the only thing we have is the server binary build time.
            // But this is okay since because that's the origin of the data and the binary is
            // only updated when a software update occurs.
            *mtime = timer_server_build_unix_time();
            reason = "using server build";
        }
    }

    if (data)
        web_printf_all("%-16s %s, %s, %s: mtime=[%s] %s\n", "EDATA", type, subtype, reason, var_ctime_r(mtime, ctimebuf), uri);

#ifdef EDATA_EMBED
    // only root-referenced files are opened from filesystem when in embedded (production) mode
    if (!absPath)
        return data;
#endif

    // to speed edit-copy-compile-debug development, load the files from the local filesystem
    bool free_uri2 = false;
    char* uri2 = (char*)uri;

#ifdef EDATA_DEVEL
    if (!absPath) {
        asprintf(&uri2, "web/%s", uri);
        if (MTR) real_printf("-> edata() uri2 ASPR %p %d<%s>\n", uri2, strlen(uri2), uri2);
        free_uri2 = true;
    }
#endif

    // try as a local file
    // NB: in embedded mode this can be true if loading an extension from an absolute path,
    // so this code is not enclosed in an "#ifdef EDATA_DEVEL".
    if (!data) {

        // Since the file content must be known during the cache_check pass (for "%[" substitution dirty testing)
        // keep the content buffer for the possible fetch_file pass which might happen immediately after.
        static char* last_uri2_read;
        static const char *last_data, *last_free;
        static size_t last_size;
        static time_t last_mtime;
        bool nofile = false;

        // NB: This is tricky. We must handle the freeing of the file buffer ourselves because it
        // cannot be done correctly by the caller. If we're holding the buffer after the cache check
        // for a possible file fetch, but the fetch never happens because the caller determines no
        // caching is allowed, then the caller never has a chance to free the buffer. We must do
        // that on the delayed entry to the next cache check.

        if (cache_check ||
            (!cache_check && (last_uri2_read == NULL || strlen(uri2) != strlen(last_uri2_read) || strcmp(uri2, last_uri2_read) != 0))) {
            // printf(">CONSIDER cache_check=%d %s\n", cache_check, uri2);
            bool fail = false;
            int fd;

            struct stat st;
            memset(&st, 0, sizeof(st));
            evWS(EC_EVENT, EV_WS, 0, "WEB_SERVER", "stat..");
            int rv = stat(uri2, &st);
            evWS(EC_EVENT, EV_WS, 0, "WEB_SERVER", evprintf("stat size %d", st.st_size));
            if (rv < 0) {
                fail = true;
            }
            else if ((st.st_mode & S_IFMT) != S_IFREG) {
                fail = true;
            }
            else if ((fd = open(uri2, O_RDONLY)) < 0) {
                fail = true;
            }
            else {
                last_size = *size = st.st_size;
                last_mtime = st.st_mtime;

                if (last_free) {
                    // printf(">FREE %p\n", last_free);
                    kiwi_ifree((void*)last_free, "edata_file");
                }

                evWS(EC_EVENT, EV_WS, 0, "WEB_SERVER", "malloc..");
                last_free = last_data = data = (char*)kiwi_imalloc("edata_file", *size);
                evWS(EC_EVENT, EV_WS, 0, "WEB_SERVER", "read..");
                ssize_t rsize = read(fd, (void*)data, *size);
                close(fd);
                evWS(EC_EVENT, EV_WS, 0, "WEB_SERVER", evprintf("read %d", rsize));
                if (rsize < 0 || (size_t) rsize != *size) {
                    fail = true;
                }
                else {
                    // printf(">READ %p %d %s\n", last_data, last_size, uri2);
                    if (last_uri2_read != NULL) kiwi_asfree(last_uri2_read);
                    last_uri2_read = strdup(uri2);
                }
            }

            if (fail) {
                if (last_uri2_read != NULL) kiwi_asfree(last_uri2_read);
                last_uri2_read = NULL;
                nofile = true;
            }
        }
        else {
            if (last_data != NULL) {
                // printf(">USE-ONCE %p %d %s\n", last_data, last_size, uri2);
                data = last_data;
                *size = last_size;

                // only use once
                if (last_uri2_read != NULL) kiwi_asfree(last_uri2_read);
                last_uri2_read = NULL;
                last_data = NULL;
                // but note last_free remains valid until next cache_check
            }
        }

        type = cache_check ? "cache check" : "fetch file";
        char* suffix = strrchr(uri2, '.');
        bool isJS = (suffix && strcmp(suffix, ".js") == 0);

        if (nofile) {
            *mtime = 0;
            reason = "NO FILE";
        }
        else

            // because of the version number appending, mtime has to be greater of file and server build time for .js files
            if (isJS && timer_server_build_unix_time() > last_mtime) {
                *mtime = timer_server_build_unix_time();
                reason = "is .js file, using newer server build (due to verno check)";
            }
            else {
                *mtime = last_mtime;
                if (isJS) {
                    reason = "is .js file, using file";
                }
                else {
                    reason = "not .js file, using file";
                }
            }
        web_printf_all("%-16s %s, %s: mtime=[%s] %s %s\n", "EDATA", type, reason, var_ctime_r(mtime, ctimebuf), uri, uri2);
        *is_file = nofile ? false : true;
    }

    if (free_uri2) {
        if (MTR) real_printf("-> edata() uri2 FREE %p %d<%s>\n", uri2, strlen(uri2), uri2);
        kiwi_asfree(uri2);
    }
    return data;
}

static char* cached_o_uri;
static const char* cached_edata_data;
static size_t cached_size;
static time_t cached_mtime;
static bool cached_is_min;
static bool cached_is_gzip;
static bool cached_is_file;

static void invalidate_web_cache() {
    if (cached_o_uri != NULL)
        kiwi_asfree(cached_o_uri);
    cached_o_uri = NULL;
    cached_edata_data = NULL;
}

static const char* edata_with_file_ext(char** o_uri, bool free_o_uri, bool* free_uri, const char* prefix_list[],
                                       bool cache_check, size_t* size, time_t* mtime, bool* is_min, bool* is_gzip, bool* is_file,
                                       bool* free_data, bool* rendered_html) {
    const char* edata_data = NULL;
    *free_data = FALSE;
    *rendered_html = FALSE;
    // the ".html" is here so a URL of "mykiwi:8073/admin" will match admin.html file
    const char* no_zip_suffix[] = { "", ".html" };
    char *uri, *uri2;
    const char* no_prefix[] = { "", NULL };
    if (prefix_list == NULL) prefix_list = no_prefix;

    web_printf_all("%-16s basename: %s prefixes: ", cache_check ? "CACHE_CHECK" : "REQUEST", *o_uri);
    if (web_caching_debug & WEB_CACHING_DEBUG_ALL) {
        for (char** pre = (char**)prefix_list; *pre != NULL; pre++) {
            web_printf_all("%s ", (**pre == '\0') ? "[./]" : *pre);
        }
    }

    // a CACHE_CHECK is very likely to be followed by a REQUEST for the same file, so cache that case
    if (cached_edata_data != NULL && strcmp(*o_uri, cached_o_uri) == 0) {
        web_printf_all(" ### REQUEST_CACHE_HIT ### %p\n", cached_edata_data);
        *size = cached_size;
        *mtime = cached_mtime;
        *is_min = cached_is_min;
        *is_gzip = cached_is_gzip;
        *is_file = cached_is_file;
        *free_uri = FALSE;
        return cached_edata_data;
    }

    web_printf_all("\n");
    *free_uri = FALSE;

    char* sp;
    const char** suffix;
    int suffix_len;

    sp = strrchr(*o_uri, '.');
    // lprintf("sp=%p %s %s\n", sp, sp, *o_uri);
    //  sp == NULL case needed to catch "mykiwi:8073/admin" case mentioned above (e.g. admin.min.html)
    int check_for_minified = (sp == NULL || !strcmp(sp, ".js") || !strcmp(sp, ".css") || !strcmp(sp, ".html")) ? 1 : 0;
    if (sp == NULL) sp = (char*)"";
    // lprintf("check_for_minified=%d sp=%p %s %s\n", check_for_minified, sp, sp, *o_uri);

    bool check_min_first = true; // when check_min_first == true minimization check will be overridden by check_for_minified == 0

#ifdef EDATA_DEVEL
    if (!use_foptim) {
        // In EDATA_DEVEL mode use non-optimized file versions since re-optimization doesn't normally occur after each file edit.
        // "-fopt" run arg can be used to force optimized files to be used as with EDATA_EMBED mode.
        suffix = no_zip_suffix;
        suffix_len = ARRAY_LEN(no_zip_suffix);
        check_min_first = false;
        // NB: checks regular file first but then always goes on to check for minimized version
    }
    else
#endif
    {
        suffix = no_zip_suffix;
        suffix_len = ARRAY_LEN(no_zip_suffix);
    }

    for (int cm = (check_min_first ? check_for_minified : 0); cm >= 0 && cm <= 1; cm = cm + (check_min_first ? -1 : 1)) {

        for (char** pre = (char**)prefix_list; *pre != NULL && !edata_data; pre++) {
            for (int i = 0; i < suffix_len && !edata_data; i++) {
                if (cm) {
                    asprintf(&uri2, "%s%.*s.min%s%s", *pre, (int)(strlen(*o_uri) - strlen(sp)), *o_uri, sp, suffix[i]);
                    if (MTR) real_printf("-> edata_with_file_ext() uri2-1 ASPR %p %d<%s>\n", uri2, strlen(uri2), uri2);
                }
                else {
                    asprintf(&uri2, "%s%s%s", *pre, *o_uri, suffix[i]);
                    if (MTR) real_printf("-> edata_with_file_ext() uri2-2 ASPR %p %d<%s>\n", uri2, strlen(uri2), uri2);
                }
                if (*free_uri) {
                    if (MTR) real_printf("-> edata_with_file_ext() uri FREE %p %d<%s>\n", uri, strlen(uri), uri);
                    kiwi_asfree(uri);
                }
                uri = uri2;
                *free_uri = TRUE;
                char* rendered = rendered_html_data(uri, size, mtime);
                if (rendered != NULL) {
                    edata_data = rendered;
                    *free_data = TRUE;
                    *rendered_html = TRUE;
                    *is_file = TRUE;
                    *is_min = FALSE;
                    *is_gzip = FALSE;
                }
                else {
                    edata_data = edata(uri, cache_check, size, mtime, is_file);
                    *free_data = FALSE;
                    *rendered_html = FALSE;
                }
                if (edata_data && !*rendered_html) {
                    *is_min = (cm ? true : false);
                    *is_gzip = (kiwi_str_ends_with(uri, ".gz") != NULL);
                }
                web_printf_all("%-16s cm%d %s %p\n", "TRY", cm, uri, edata_data);
                // NB: "&& !edata_data" in both for loops will cause double break if edata_data becomes non-NULL
            }
        }
    }

    web_printf_all("%-16s %p %s %s %s%s\n", edata_data ? "RTN-FOUND" : "RTN-NIL",
                   edata_data, uri, cache_check ? "CACHE_CHECK" : "REQUEST", *is_min ? "MIN " : "", *is_gzip ? "GZIP" : "");
    if (*is_gzip) uri[strlen(uri) - 3] = '\0'; // remove ".gz" suffix

    if (*free_data) {
        if (cached_o_uri != NULL) kiwi_asfree(cached_o_uri);
        cached_o_uri = NULL;
        cached_edata_data = NULL;
    }

    if (cache_check && !*free_data) {
        if (MTR && cached_o_uri) real_printf("-> edata_with_file_ext() cached_o_uri FREE %p %d<%s>\n", cached_o_uri, strlen(cached_o_uri), cached_o_uri);
        kiwi_asfree(cached_o_uri);
        cached_o_uri = strdup(*o_uri);
        if (MTR) real_printf("-> edata_with_file_ext() cached_o_uri STRDUP %p %d<%s>\n", cached_o_uri, strlen(cached_o_uri), cached_o_uri);
        cached_edata_data = edata_data;
        cached_size = *size;
        cached_mtime = *mtime;
        cached_is_min = *is_min;
        cached_is_gzip = *is_gzip;
        cached_is_file = *is_file;
    }
    else {
        cached_edata_data = NULL;
    }

    if (free_o_uri) {
        if (MTR) real_printf("-> edata_with_file_ext() o_uri FREE %p %d<%s>\n", *o_uri, strlen(*o_uri), *o_uri);
        kiwi_asfree(*o_uri);
    }
    *o_uri = uri; // final uri considered with corresponding *free_uri = TRUE
    return edata_data;
}


typedef struct {
    char *id, *encoded, *decoded;
} iparams_t;

#define N_IPARAMS 256
static iparams_t iparams[N_IPARAMS];
static int n_iparams;

void iparams_add(const char* id, char* encoded) {
    // Save encoded in case it's a string. This is needed for
    // substitution in .js files and decoded is needed for substitution in HTML files.
    iparams_t* ip = &iparams[n_iparams];
    asprintf(&ip->id, "%s", (char*)id);
    asprintf(&ip->encoded, "%s", encoded);
    int n = strlen(encoded);
    ip->decoded = (char*)kiwi_imalloc("iparams_add", n + SPACE_FOR_NULL);
    web_url_decode(ip->encoded, n, ip->decoded, n + SPACE_FOR_NULL, 0);
    // printf("iparams_add: %d %s DEC:%d<%s> ENC:%d<%s>\n", n_iparams, ip->id, strlen(ip->decoded), ip->decoded, n, ip->encoded);
    n_iparams++;
}

static char* html_substitute(const char* data, size_t data_size, size_t* out_size, bool* dirty) {
    size_t capacity = data_size;
    char* output = (char*)kiwi_imalloc("html_data", capacity + 1);
    size_t out = 0;
    const char* cp = data;
    const char* end = data + data_size;
    *dirty = false;

    while (cp < end) {
        if ((size_t)(end - cp) >= 3 && cp[0] == '%' && cp[1] == '[') {
            const char* start = cp;
            const char* id = cp + 2;
            const char* close = (const char*)memchr(id, ']', end - id);
            if (close == NULL) {
                size_t rest = end - start;
                memcpy(output + out, start, rest);
                out += rest;
                break;
            }

            size_t id_size = close - id;
            cp = close + 1;
            bool found = false;
            for (int i = 0; i < n_iparams; i++) {
                if (strlen(iparams[i].id) == id_size && strncmp(iparams[i].id, id, id_size) == 0) {
                    size_t n = strlen(iparams[i].decoded);
                    output = (char*)kiwi_irealloc("html_data", output, capacity + n + 1);
                    memcpy(output + out, iparams[i].decoded, n);
                    out += n;
                    capacity += n;
                    *dirty = true;
                    found = true;
                    break;
                }
            }
            if (!found) {
                size_t n = close - start + 1;
                memcpy(output + out, start, n);
                out += n;
            }
        }
        else {
            output[out++] = *cp++;
        }
    }

    *out_size = out;
    output[out] = '\0';
    return output;
}

static bool html_has_params(const char* data, size_t data_size)
{
    for (size_t offset = 0; offset + 2 < data_size; offset++) {
        if (data[offset] == '%' && data[offset + 1] == '[' &&
            memchr(data + offset + 2, ']', data_size - offset - 2) != NULL)
            return true;
    }
    return false;
}

bool index_params_cb(cfg_t* cfg, void* param1, void* param2, jsmntok_t* jt, int seq, int hit, int lvl, int rem, void** rval) {
    char* json = cfg_get_json(NULL);
    if (json == NULL || rem == 0)
        return false;

    static char* id_last;

    check(n_iparams < N_IPARAMS);
    char* s = &json[jt->start];
    int n = jt->end - jt->start;
    if (JSMN_IS_ID(jt)) {
        id_last = (char*)kiwi_imalloc("index_params_cb", n + SPACE_FOR_NULL);
        web_url_decode(s, n, id_last, n + SPACE_FOR_NULL, 0);
        // printf("index_params_cb: %d %d/%d/%d/%d ID %d <%s>\n", n_iparams, seq, hit, lvl, rem, n, id_last);
    }
    else {
        char* encoded = (char*)kiwi_imalloc("index_params_cb", n + SPACE_FOR_NULL);
        kiwi_strncpy(encoded, s, n + SPACE_FOR_NULL);
        // printf("index_params_cb: %d %d/%d/%d/%d VAL %s: <%s>\n", n_iparams, seq, hit, lvl, rem, id_last, encoded);
        iparams_add(id_last, encoded);
        kiwi_ifree(id_last, "id_last");
        kiwi_ifree(encoded, "encoded");
    }

    return false;
}

static bool make_dir_tree(const char* path) {
    char* copy = strdup(path);
    for (char* p = copy + 1; *p != '\0'; p++) {
        if (*p != '/')
            continue;
        *p = '\0';
        if (mkdir(copy, 0755) < 0 && errno != EEXIST) {
            kiwi_asfree(copy);
            return false;
        }
        *p = '/';
    }
    bool ok = mkdir(copy, 0755) == 0 || errno == EEXIST;
    kiwi_asfree(copy);
    return ok;
}

static bool write_file_atomic(const char* path, const char* data, size_t size) {
    char* tmp = NULL;
    if (asprintf(&tmp, "%s.tmp.XXXXXX", path) < 0)
        return false;
    int fd = mkstemp(tmp);
    if (fd < 0) {
        kiwi_asfree(tmp);
        return false;
    }

    bool ok = fchmod(fd, 0644) == 0;
    size_t off = 0;
    while (ok && off < size) {
        ssize_t n = write(fd, data + off, size - off);
        if (n <= 0)
            ok = false;
        else
            off += n;
    }
    if (ok && fsync(fd) != 0)
        ok = false;
    if (close(fd) != 0)
        ok = false;
    if (ok && rename(tmp, path) == 0) {
        kiwi_asfree(tmp);
        return true;
    }

    unlink(tmp);
    kiwi_asfree(tmp);
    return false;
}

static bool render_html_file(const char* relative) {
    char* source_path = NULL;
    if (asprintf(&source_path, "%s/%s", WEB_ROOT_DIR, relative) < 0)
        return false;
    size_t source_size = 0;
    char* source = read_file_alloc(source_path, &source_size, NULL);
    kiwi_asfree(source_path);

    if (source == NULL) {
        if (asprintf(&source_path, "%s/htdoc/%s", BUILD_DIR, relative) < 0)
            return false;
        source = read_file_alloc(source_path, &source_size, NULL);
        kiwi_asfree(source_path);
    }
    if (source == NULL)
        return false;

    size_t rendered_size = 0;
    bool dirty = false;
    char* rendered = html_substitute(source, source_size, &rendered_size, &dirty);
    kiwi_ifree(source, "web_file");

    char* destination = NULL;
    if (asprintf(&destination, "%s/%s", RENDERED_WEBROOT, relative) < 0) {
        kiwi_ifree(rendered, "html_data");
        return false;
    }
    char* directory = strdup(destination);
    char* slash = strrchr(directory, '/');
    bool ok = slash != NULL;
    if (ok) {
        *slash = '\0';
        ok = make_dir_tree(directory);
    }
    kiwi_asfree(directory);
    if (ok)
        ok = write_file_atomic(destination, rendered, rendered_size);
    kiwi_asfree(destination);
    kiwi_ifree(rendered, "html_data");
    if (!ok)
        lprintf("web: could not render %s\n", relative);
    return ok;
}

static void render_html_files() {
    for (embedded_files_t* file = edata_embed; file->name != NULL; file++) {
        const char* suffix = strrchr(file->name, '.');
        if (suffix != NULL && strcmp(suffix, ".html") == 0)
            render_html_file(file->name);
    }
}

void reload_index_params() {
    int i;
    char* sb;

    // don't free previous on reload because not all were kiwi_imalloc()'d
    // (the memory loss is very small)
    n_iparams = 0;
    // cfg_walk("index_html_params", cfg_print_tok, NULL, NULL);
    cfg_walk("index_html_params", index_params_cb, NULL, NULL);


    // To aid development, only use packages when running in embedded mode (i.e. background mode),
    // or in development mode when "-fopt" argument is used.
    // Otherwise javascript errors would give line numbers in the optimized files which are
    // useless for debugging.

    const char* gen_list_css[] = {
        "pkgs/font-awesome/css/font-awesome.css",
        "pkgs/text-security/text-security-disc.css",
        "pkgs/w3/w3.css",
        "kiwi/w3_ext.css",
        "openwebrx/openwebrx.css",
        "kiwi/kiwi.css",
        "kiwi/modern_ui.css",
        NULL
    };

    sb = NULL;
    for (i = 0; gen_list_css[i] != NULL; i++) {
        sb = kstr_asprintf(sb, "<link rel=\"stylesheet\" type=\"text/css\" href=\"%s\" />\n", gen_list_css[i]);
    }
    iparams_add("GEN_LIST_CSS", kstr_sp(sb));
    kstr_free(sb);

    const char* gen_list_js[] = {
        "kiwi/kiwi_util.js",
        "kiwi/kiwi.js",
        "kiwi/kiwi_ui.js",
        "kiwi/kiwi_map.js",
        "kiwi/w3_util.js",
        "kiwi/modern_ui.js",
        "pkgs/w3/w3color.js",
        "kiwi/monitor.js",
        "openwebrx.js",
        "ima_adpcm.js",
        "audio.js",
        "extensions/ext.js",
        NULL
    };

    sb = NULL;
    for (i = 0; gen_list_js[i] != NULL; i++) {
        sb = kstr_asprintf(sb, "<script src=\"%s\"></script>\n", gen_list_js[i]);
    }
    iparams_add("GEN_LIST_JS", kstr_sp(sb));
    kstr_free(sb);

    // add the list of extensions (only used by admin.html)
    sb = extint_list_js();
    iparams_add("EXT_LIST_JS", kstr_sp(sb));
    // real_printf("%s\n", kstr_sp(sb));
    kstr_free(sb);

    sb = kstr_asprintf(NULL, "<script type=\"text/javascript\">\n"
                             "/* must be before inclusion of any .js files below */\n"
                             "var kiwi_check_js_version = [];\n");
    for (embedded_files_t* ef = edata_embed; ef->name != NULL; ef++) {
        const char* suffix = strrchr(ef->name, '.');
        if (suffix != NULL && strcmp(suffix, ".js") == 0) {
            sb = kstr_asprintf(sb, "kiwi_check_js_version.push({ VERSION_MAJ:%d, VERSION_MIN:%d, file:'%s' });\n",
                               version_maj, version_min, ef->name);
        }
    }
    sb = kstr_asprintf(sb, "</script>\n");
    iparams_add("JS_VERSION", kstr_sp(sb));
    kstr_free(sb);

    render_html_files();
    invalidate_web_cache();
}

static char cached_ip[NET_ADDRSTRLEN];
static int cached_served;
static lock_t cache_lock;

static void web_has_served(int from, char* ip_unforwarded, char* ip_forwarded, const char* fn_s) {
    conn_t* c;
    int ch;
    rx_chan_t* rx;
    const char* from_s = (from == WEB_REQUEST) ? "SENT" : "CACHED";
    bool found = false;
    bool loopback_unforwarded = (strcmp(ip_unforwarded, "127.0.0.1") == 0);
    bool loopback_forwarded = (strcmp(ip_forwarded, "127.0.0.1") == 0);
    char* ip_s = loopback_unforwarded ? ip_forwarded : ip_unforwarded;

    // NB: unknown why this happens -- we have no way to determine ip in this case
    if (loopback_unforwarded && loopback_forwarded) {
        web_printf_served("SERVED: BOTH loopback %s\n", fn_s);
        return;
    }

    for (rx = rx_channels, ch = 0; rx < &rx_channels[rx_chans]; rx++, ch++) {
        if (!rx->busy) continue;
        c = rx->conn;
        if (c == NULL || !c->valid) continue;
        if (c->isLocal || c->internal_connection || c->ext_api_determined ||
            (c->type != STREAM_SOUND && c->type != STREAM_WATERFALL)) continue;
        if (strcmp(ip_s, c->remote_ip) == 0) {
            // if (from == WEB_REQUEST)
            c->served++;
            web_printf_served("SERVED: %6s RX%d #%d %s %s\n", from_s, ch, c->served, ip_s, fn_s);
            found = true;
        }
    }

    if (!found) {
        lock_holder holder(cache_lock);
        if (strcmp(cached_ip, ip_s) == 0) {
            // if (from == WEB_REQUEST)
            cached_served++;
            web_printf_served("SERVED: %6s LAST cached #%d %s %s\n", from_s, cached_served, ip_s, fn_s);
        }
        else {
            kiwi_strncpy(cached_ip, ip_s, NET_ADDRSTRLEN);
            cached_served = 1;
            web_printf_served("SERVED: %6s NEW cached #1 %s %s\n", from_s, ip_s, fn_s);
        }
    }
}

// Race between when the master web socket is established so conn_t.served can be incremented
// and when web file requests are actually served. So use a cache to hold early-served requests.
int web_served(conn_t* c) {
    int served;
    lock_holder holder(cache_lock);

    if (strcmp(c->remote_ip, cached_ip) == 0) {
        served = c->served + cached_served;
        web_printf_served("SERVED: RESULT served(%d) + cached(%d) = %d %s\n", c->served, cached_served, served, c->remote_ip);
    }
    else {
        served = c->served;
        web_printf_served("SERVED: RESULT served(%d) + NO_CACHE_MATCH = %d %s (cached=%s)\n", c->served, served, c->remote_ip, cached_ip);
    }

    return served;
}

void web_served_clear_cache(conn_t* c) {
    lock_holder holder(cache_lock);
    if (strcmp(c->remote_ip, cached_ip) == 0) {
        web_printf_served("SERVED: RESULT CLEAR_CACHE %s %s\n", c->remote_ip, cached_ip);
        cached_ip[0] = '\0';
        cached_served = 0;
    }
}


// event requests _from_ web server:
// (prompted by data coming into web server)
//	1) handle incoming websocket data
//	2) HTML GET ordinary requests, including cache info requests
//	3) HTML GET AJAX requests
//	4) HTML PUT requests

bool webserver_caching, web_nocache;

static bool web_client_accepts_gzip(const char* accept_encoding) {
    if (accept_encoding == NULL) return false;

    double gzip_quality = -1.0, wildcard_quality = -1.0;
    const char* cp = accept_encoding;

    while (*cp) {
        while (*cp == ' ' || *cp == '\t' || *cp == ',') cp++;
        const char* token = cp;
        while (*cp && *cp != ';' && *cp != ',') cp++;
        const char* token_end = cp;
        while (token_end > token && (token_end[-1] == ' ' || token_end[-1] == '\t')) token_end--;

        double quality = 1.0;
        const char* parameter_end = strchr(cp, ',');
        if (parameter_end == NULL) parameter_end = cp + strlen(cp);
        while (cp < parameter_end) {
            if (*cp++ != ';') continue;
            while (cp < parameter_end && (*cp == ' ' || *cp == '\t')) cp++;
            const char* parameter = cp;
            while (cp < parameter_end && *cp != '=' && *cp != ';') cp++;
            const char* name_end = cp;
            while (name_end > parameter && (name_end[-1] == ' ' || name_end[-1] == '\t')) name_end--;
            if (cp == parameter_end || *cp != '=') continue;

            cp++;
            while (cp < parameter_end && (*cp == ' ' || *cp == '\t')) cp++;
            char* value_end;
            double value = strtod(cp, &value_end);
            if (value_end != cp && value_end <= parameter_end) {
                if ((name_end - parameter) == 1 && tolower((unsigned char)parameter[0]) == 'q')
                    quality = (value >= 0.0 && value <= 1.0) ? value : 0.0;
                cp = value_end;
            }
        }

        if ((token_end - token) == 4 && strncasecmp(token, "gzip", 4) == 0)
            gzip_quality = quality;
        else if ((token_end - token) == 1 && token[0] == '*')
            wildcard_quality = quality;

        cp = parameter_end;
    }

    return (gzip_quality >= 0.0) ? (gzip_quality > 0.0) : (wildcard_quality > 0.0);
}

static bool web_gzip_payload(const char* data, size_t data_size, const char* suffix, size_t suffix_size,
                             char** compressed_data, size_t* compressed_size) {
    if (data_size > UINT_MAX || suffix_size > UINT_MAX || data_size > UINT_MAX - suffix_size)
        return false;

    z_stream stream;
    memset(&stream, 0, sizeof(stream));
    if (deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, MAX_WBITS + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK)
        return false;

    uLong bound = deflateBound(&stream, data_size + suffix_size);
    if (bound > UINT_MAX) {
        deflateEnd(&stream);
        return false;
    }

    char* output = (char*)kiwi_imalloc("web_gzip", bound);
    stream.next_out = (Bytef*)output;
    stream.avail_out = bound;

    const char* inputs[] = { data, suffix };
    size_t input_sizes[] = { data_size, suffix_size };
    int result = Z_OK;
    for (int i = 0; i < ARRAY_LEN(inputs) && result == Z_OK; i++) {
        stream.next_in = (Bytef*)inputs[i];
        stream.avail_in = input_sizes[i];
        while (stream.avail_in != 0 && result == Z_OK)
            result = deflate(&stream, Z_NO_FLUSH);
    }

    while (result == Z_OK)
        result = deflate(&stream, Z_FINISH);

    if (result != Z_STREAM_END) {
        deflateEnd(&stream);
        kiwi_ifree(output, "web_gzip");
        return false;
    }

    *compressed_data = output;
    *compressed_size = stream.total_out;
    deflateEnd(&stream);
    return true;
}

static bool web_response_is_compressible(const char* mime_type, const char* suffix, bool is_ajax) {
    if (suffix && (strcmp(suffix, ".png") == 0 || strcmp(suffix, ".jpg") == 0 || strcmp(suffix, ".jpeg") == 0 ||
                   strcmp(suffix, ".gif") == 0 || strcmp(suffix, ".webp") == 0 || strcmp(suffix, ".ico") == 0 ||
                   strcmp(suffix, ".avif") == 0 || strcmp(suffix, ".mp3") == 0 || strcmp(suffix, ".ogg") == 0 ||
                   strcmp(suffix, ".opus") == 0 || strcmp(suffix, ".wav") == 0 || strcmp(suffix, ".flac") == 0 ||
                   strcmp(suffix, ".mp4") == 0 || strcmp(suffix, ".webm") == 0 || strcmp(suffix, ".woff") == 0 ||
                   strcmp(suffix, ".woff2") == 0 || strcmp(suffix, ".zip") == 0 || strcmp(suffix, ".gz") == 0 ||
                   strcmp(suffix, ".pdf") == 0))
        return false;

    if (is_ajax || strncmp(mime_type, "text/", 5) == 0)
        return true;

    return strcmp(mime_type, "application/javascript") == 0 ||
           strcmp(mime_type, "application/x-javascript") == 0 ||
           strcmp(mime_type, "application/json") == 0 ||
           strcmp(mime_type, "application/xml") == 0 ||
           strcmp(mime_type, "application/manifest+json") == 0 ||
           strcmp(mime_type, "image/svg+xml") == 0;
}

int web_request(struct web_connection* mc, enum web_event evt) {
    int i, n;
    size_t edata_size = 0;
    const char* edata_data;
    bool free_edata_data = false;
    bool rendered_html = false;
    char* ip_unforwarded = ip_remote(mc);
    char ctimebuf[CTIME_R_BUFSIZE];

    char ip_forwarded[NET_ADDRSTRLEN];
    bool forwarded_ok = check_if_forwarded("WEB", mc, ip_forwarded);
    if (!forwarded_ok) {
        if (mc->is_websocket) {
            web_websocket_write(mc, WEBSOCKET_OPCODE_CONNECTION_CLOSE, "", 0);
            return WEB_TRUE;
        }
        if (evt != WEB_REQUEST && evt != WEB_WS_HANDSHAKE)
            return WEB_FALSE;
        web_send_status(mc, 403);
        web_send_data(mc, NULL, 0);
        return WEB_TRUE;
    }

    bool bl_ufw = check_ip_blacklist(ip_unforwarded);
    bool bl_fwd = check_ip_blacklist(ip_forwarded);
#ifdef IP_BL_TEST
    bool bl_test = (mc->query_string && strstr(mc->query_string, "bl_test_jks") != NULL) ? check_ip_blacklist((char*)"199.247.0.22") : false;
#else
#define bl_test false
#endif
    if (bl_ufw || bl_fwd || bl_test) {
        if (mc->is_websocket) {
            web_websocket_write(mc, WEBSOCKET_OPCODE_CONNECTION_CLOSE, "", 0);
            return WEB_TRUE;
        }
        if (evt != WEB_REQUEST && evt != WEB_WS_HANDSHAKE)
            return WEB_FALSE;
        lprintf("WEB: IP BLACKLISTED: %d|%d %s|%s url=<%s> qs=<%s>\n",
                bl_ufw, bl_fwd, ip_unforwarded, ip_forwarded, mc->uri, mc->query_string);
        web_send_status(mc, 403);
        web_send_data(mc, NULL, 0);
        return WEB_TRUE;
    }

    if (evt == WEB_WS_HANDSHAKE)
        return WEB_TRUE;

    // if (web_caching_debug == 0) web_caching_debug = bg? 3:1;

    ////////////////////////////////
    // web socket
    ////////////////////////////////

    if (mc->is_websocket) {
        // This handler is called for each incoming websocket frame, one or more
        // times for connection lifetime.

        if ((mc->wsbits & 0x0F) == WEBSOCKET_OPCODE_CONNECTION_CLOSE) { // close request from client
            // respond with a close request to the client
            // after this close request, the connection is scheduled to be closed
            web_websocket_write(mc, WEBSOCKET_OPCODE_CONNECTION_CLOSE, mc->content, mc->content_len);
            return WEB_TRUE;
        }

        char* s = mc->content;
        int sl = mc->content_len;
        // printf("WEBSOCKET: len %d uri <%s>\n", sl, mc->uri);
        if (sl == 0) {
            // printf("----KA %d\n", mc->remote_port);
            return WEB_TRUE; // keepalive?
        }

        conn_t* c = rx_server_websocket(WS_MODE_ALLOC, mc);
        if (c == NULL) {
            s[sl] = 0;
            // if (!down) lprintf("rx_server_websocket(alloc): msg was %d <%s>\n", sl, s);
            return WEB_FALSE;
        }
        if (c->stop_data) return WEB_FALSE;

        nbuf_allocq(&c->c2s, s, sl);

        if (mc->content_len == 4 && !memcmp(mc->content, "exit", 4)) {
            // printf("----EXIT %d\n", mc->remote_port);
            return WEB_FALSE;
        }

        return WEB_TRUE;
    }


    ////////////////////////////////
    // not web socket
    ////////////////////////////////

    if (strcmp(mc->uri, "/_web888_auth") == 0) {
        if (evt == WEB_REQUEST) {
            bool get_or_head = mc->request_method != NULL &&
                               (strcmp(mc->request_method, "GET") == 0 || strcmp(mc->request_method, "HEAD") == 0);
            web_send_status(mc, get_or_head ? 204 : 405);
            web_send_data(mc, NULL, 0);
        }
        return WEB_TRUE;
    }

//#define WEB_PRINTF_ON_URL
#ifdef WEB_PRINTF_ON_URL
    web_caching_debug |= (strstr(mc->uri, "extensions") != NULL) ? 3 : 0;
#endif

//#define WEB_PRINTF_ON_FILE
#ifdef WEB_PRINTF_ON_FILE
#if 0
            web_caching_debug |= (
                strcmp(mc->uri, "mfg") == 0 || strcmp(mc->uri, "/mfg") == 0 ||
                strcmp(mc->uri, "admin") == 0 || strcmp(mc->uri, "/admin") == 0)? 3:0;
#else
    web_caching_debug = (strstr(mc->uri, "DRM.js") != NULL) ? 7 : 0;
#endif
#endif

    if (evt == WEB_CACHE_RESULT) {
        web_has_served(WEB_CACHE_RESULT, ip_unforwarded, ip_forwarded, mc->uri);
        if (web_caching_debug == 0) return WEB_TRUE;

        if (mc->cache_info.cached)
            web_printf_cached("%-16s %6s %11s %4s %3s %4s %5s %s\n", "webserver", "-", mc->cache_info.cached ? "304-CACHED" : "NO_CACHE", "", "", "", "", mc->uri);

        web_printf_all("%-16s %s:%05d %s (etag_match=%c not_mod_since=%c) mtime=[%s]", "WEB_CACHE_RESULT",
                       ip_forwarded, mc->remote_port,
                       mc->cache_info.cached ? "### CLIENT_CACHED ###" : "NOT_CACHED", mc->cache_info.etag_match ? 'T' : 'F', mc->cache_info.not_mod_since ? 'T' : 'F',
                       var_ctime_r(&mc->cache_info.st.st_mtime, ctimebuf));

        if (!mc->cache_info.if_mod_since) {
            float diff = ((float)time_diff_s(mc->cache_info.st.st_mtime, mc->cache_info.client_mtime)) / 60.0;
            char suffix = 'm';
            if (diff >= 60.0 || diff <= -60.0) {
                diff /= 60.0;
                suffix = 'h';
                if (diff >= 24.0 || diff <= -24.0) {
                    diff /= 24.0;
                    suffix = 'd';
                }
            }
            web_printf_all("[%+.1f%c]", diff, suffix);
        }

        web_printf_all(" client=[%s]\n", var_ctime_r(&mc->cache_info.client_mtime, ctimebuf));
        return WEB_TRUE;
    }


    // evt == WEB_CACHE_INFO or WEB_REQUEST

    char* o_uri = (char*)mc->uri; // o_uri = original uri
    char* uri;
    bool free_uri = FALSE, has_prefix = FALSE, is_extension = FALSE;
    time_t mtime = 0;

    if (evt == WEB_CACHE_INFO) web_printf_all("----\n");
    web_printf_all("%-16s %s %s\n", "URL", o_uri, mc->query_string);
    evWS(EC_EVENT, EV_WS, 0, "WEB_SERVER", evprintf("URL <%s> <%s> %s", o_uri, mc->query_string, (evt == WEB_CACHE_INFO) ? "WEB_CACHE_INFO" : "WEB_REQUEST"));

    while (*o_uri == '/') o_uri++;
    // bool isIndex = false;
    if (*o_uri == '\0' || strcmp(o_uri, "index") == 0 || strcmp(o_uri, "index.html") == 0 || strcmp(o_uri, "index.htm") == 0) {
        o_uri = (char*)"index.html";
        // isIndex = true;

        // Kiwi URL redirection
        // don't redirect if camp specified in URL
        bool camp = (mc->query_string && (kiwi_str_begins_with((char*)mc->query_string, "camp") || strstr(mc->query_string, "&camp")));
        int chan_count = rx_count_server_conns(INCLUDE_INTERNAL, EXCEPT_PREEMPTABLE);
        bool all_chans_full = (chan_count == rx_chans);
        // printf("WEB: index.html %s chans=%d/%d camp=%d\n", (evt == WEB_CACHE_INFO)? "WEB_CACHE_INFO" : "WEB_REQUEST", chan_count, rx_chans, camp);
        if ((!camp && all_chans_full) || down) {
            char* url_redirect = (char*)admcfg_string("url_redirect", NULL, CFG_REQUIRED);
            if (url_redirect != NULL && *url_redirect != '\0') {

                // if redirect url ends in numeric port number must add '/' before '?' of query string
                char* sep = (char*)(isdigit(url_redirect[strlen(url_redirect) - 1]) ? "/?" : "?");
                kstr_t* args = mc->query_string ? kstr_cat(sep, mc->query_string) : NULL;
                kstr_t* redirect = kstr_cat(url_redirect, args);
                printf("REDIRECT: %s\n", kstr_sp(redirect));
                web_send_status(mc, 307);
                web_send_header(mc, "Location", kstr_sp(redirect));
                web_send_data(mc, NULL, 0);
                evWS(EC_EVENT, EV_WS, 0, "WEB_SERVER", "307 redirect");
                kstr_free(redirect);
                admcfg_string_free(url_redirect);
                return WEB_TRUE;
            }
            admcfg_string_free(url_redirect);
        }
    }

    // SECURITY: prevent escape out of local directory
    web_remove_double_dots_and_double_slashes((char*)mc->uri);

    char* suffix = strrchr(o_uri, '.');

    // disallow certain suffixes in *any* directory
    // NB: legitimate json files use .cjson suffix, e.g. web/extensions/ALE_2G/ALE_nets.cjson
    if (suffix) {
        // printf("SUFFIX <%s>\n", suffix);
        int last = strlen(suffix) - 1;
        if (last >= 0 && suffix[last] == '/')
            suffix[last] = '\0';
        if (strcmp(suffix, ".json") == 0 || strcmp(suffix, ".ini") == 0 || strcmp(suffix, ".conf") == 0) {
            if (evt == WEB_REQUEST)
                lprintf("webserver: attempt to fetch config file: %s query=<%s> from %s\n", o_uri, mc->query_string, ip_forwarded);
            evWS(EC_EVENT, EV_WS, 0, "WEB_SERVER", "BAD fetch config file");
            return WEB_FALSE;
        }
    }

    // if uri uses a subdir we know about just use the absolute path
    if (strncmp(o_uri, "kiwi/", 5) == 0) {
        uri = o_uri;
        has_prefix = TRUE;
    }
    else if (strncmp(o_uri, "extensions/", 11) == 0) {
        uri = o_uri;
        has_prefix = TRUE;
        is_extension = TRUE;
    }
    else if (strncmp(o_uri, "pkgs/", 5) == 0) {
        uri = o_uri;
        has_prefix = TRUE;
    }
    else if (strncmp(o_uri, "pkgs_maps/", 10) == 0) {
        uri = o_uri;
        has_prefix = TRUE;
    }
    else if (strncmp(o_uri, "config/", 7) == 0) {
        asprintf(&uri, "%s/%s", DIR_CFG, &o_uri[7]);
        if (MTR) real_printf("-> uri-1 ASPR %p %d<%s>\n", uri, strlen(uri), uri);
        free_uri = TRUE;
        has_prefix = TRUE;
    }
    else if (strncmp(o_uri, "kiwi.config/", 12) == 0) {
        asprintf(&uri, "%s/%s", DIR_CFG, &o_uri[12]);
        if (MTR) real_printf("-> uri-2 ASPR %p %d<%s>\n", uri, strlen(uri), uri);
        free_uri = TRUE;
        has_prefix = TRUE;
    }
    else if (strncmp(o_uri, "kiwi.data/", 10) == 0) {
        asprintf(&uri, "%s/%s", DIR_DATA, &o_uri[10]);
        if (MTR) real_printf("-> uri-3 ASPR %p %d<%s>\n", uri, strlen(uri), uri);
        free_uri = TRUE;
        has_prefix = TRUE;
    }
    else {
        asprintf(&uri, "openwebrx/%s", o_uri);
        if (MTR) real_printf("-> uri-4 ASPR %p %d<%s>\n", uri, strlen(uri), uri);
        free_uri = TRUE;
    }
        // printf("---- HTTP: uri %s (orig %s)\n", uri, o_uri);

#if 0
    if (cache.valid && evt == WEB_REQUEST && strcmp(uri, cache.uri) == 0) {
        edata_data = cache.edata_data;
        edata_size = cache.edata_size;
        if (cache.free_uri) kiwi_ifree(cache.uri, "cache.uri");
        cache.valid = FALSE;
    }
#endif

    // try as file from in-memory embedded data or local filesystem
    bool is_min = false, is_gzip = false, is_file = false;
    edata_data = edata_with_file_ext(&uri, free_uri, &free_uri, NULL, evt == WEB_CACHE_INFO, &edata_size, &mtime, &is_min, &is_gzip, &is_file,
                                     &free_edata_data, &rendered_html);

    // try looking in "kiwi" subdir as a default if no prefix was used (or only ui subdir as prefix)
    if (!edata_data && !has_prefix) {
        if (free_uri) {
            if (MTR) real_printf("-> uri-!edata_data-&&-!has_prefix FREE %p %d<%s>\n", uri, strlen(uri), uri);
            kiwi_asfree(uri);
        }
        uri = o_uri;
        const char* prefix_kiwi[] = { "kiwi/", "", NULL };
        edata_data = edata_with_file_ext(&uri, FALSE, &free_uri, prefix_kiwi, evt == WEB_CACHE_INFO, &edata_size, &mtime, &is_min, &is_gzip, &is_file,
                                         &free_edata_data, &rendered_html);
    }

    // Process query string parameters even if file is cached.
    // Query string is only available on index.html connection (uri='/') but qs parameters
    // need to be passed to subsequent web socket connections.
    // How to do this? mc is different for each connection. Can only really be done by
    // js-side passing qs (which it has access to) on a web socket command.
    suffix = strrchr(uri, '.');
    if (edata_data && suffix && strcmp(suffix, ".html") == 0 && mc->query_string) {
        // printf("--> QS uri=%s qs=%s\n", mc->uri, mc->query_string);
        webserver_caching = cfg_bool("webserver_caching", NULL, CFG_REQUIRED);

        int ctrace;
#define NQS 32
        char* r_buf;
        str_split_t qs[NQS + 1];
        n = kiwi_split((char*)mc->query_string, &r_buf, "&", qs, NQS);
        for (i = 0; i < n; i++) {
            if (strcmp(qs[i].str, "nocache") == 0) {
                web_nocache = true;
                printf("WEB nocache\n");
            }
            else if (strcmp(qs[i].str, "cache") == 0) {
                web_nocache = false;
                printf("WEB cache\n");
            }
            else if (sscanf(qs[i].str, "ctrace=%d", &ctrace) == 1) {
                web_caching_debug = ctrace;
                printf("WEB ctrace=%d\n", web_caching_debug);
            }
            else

                // needed before connection established, so can't use CMD_OPTIONS mechanism
                // (a slight race condition if there are multiple simultaneous connections)
                if (strcmp(qs[i].str, "camp") == 0) {
                    force_camp = true;
                }
        }
        kiwi_ifree(r_buf, "web r_buf");
    }

    // For extensions, try looking in external extension directory (outside this package).
    // SECURITY: But ONLY for extensions! Don't allow any other root-referenced accesses.
    // "o_uri" has been previously protected against "../" directory escape.
    if (!edata_data && is_extension) {
        if (free_uri) {
            if (MTR) real_printf("-> uri-is_extension FREE %p %d<%s>\n", uri, strlen(uri), uri);
            kiwi_asfree(uri);
            uri = NULL;
        }
        uri = o_uri;
        const char* prefix_ext[] = { "/root/", NULL };
        edata_data = edata_with_file_ext(&uri, FALSE, &free_uri, prefix_ext, evt == WEB_CACHE_INFO, &edata_size, &mtime, &is_min, &is_gzip, &is_file,
                                         &free_edata_data, &rendered_html);
    }

#if 0
    // if we found the file, and this is the cache info phase, cache the result so a subsequent request lookup is faster
    if (evt == WEB_CACHE_INFO && edata_data) {
        kiwi_ifree(cache.o_uri, "cache.o_uri");
        cache.o_uri = strdup(o_uri);
        cache.edata_data = edata_data;
        cache.edata_size = edata_size;
        cache.valid = TRUE;
    }
#endif

    // try as AJAX request
    char* ajax_data;
    bool isAJAX = false, free_ajax_data = false;
    if (!edata_data) {

        // don't try AJAX during the WEB_CACHE_INFO pass
        if (evt == WEB_CACHE_INFO) {
            if (free_uri) {
                if (MTR) real_printf("-> uri-WEB_CACHE_INFO FREE %p %d<%s>\n", uri, strlen(uri), uri);
                kiwi_asfree(uri);
            }
            evWS(EC_EVENT, EV_WS, 0, "WEB_SERVER", "skip AJAX WEB_CACHE_INFO");
            return WEB_FALSE;
        }
        // printf("rx_server_ajax: %s\n", mc->uri);
        ajax_data = rx_server_ajax(mc, ip_forwarded); // mc->uri is o_uri without "openwebrx" prefix

        // ajax_data can be: NULL, -1 or char *
        if (ajax_data) {
            if (FROM_VOID_PARAM(ajax_data) == -1) {
                if (free_uri) {
                    if (MTR) real_printf("-> uri-ajax FREE %p %d<%s>\n", uri, strlen(uri), uri);
                    kiwi_asfree(uri);
                }
                evWS(EC_EVENT, EV_WS, 0, "WEB_SERVER", "NO-REPLY");
                return WEB_FALSE;
            }

            edata_data = ajax_data;
            edata_size = kstr_len((char*)ajax_data);
            isAJAX = true;
            free_ajax_data = true;
        }
    }

    // give up
    if (!edata_data) {
        // printf("unknown URL: %s (%s) query=<%s> from %s\n", o_uri, uri, mc->query_string, ip_forwarded);
        web_printf_sent("%-16s %50s %15s %s\n", "webserver:", "NOT FOUND", ip_forwarded, isAJAX ? mc->uri : uri);
        if (free_uri) {
            if (MTR) real_printf("-> uri-give-up FREE %p %d<%s>\n", uri, strlen(uri), uri);
            kiwi_asfree(uri);
        }
        evWS(EC_EVENT, EV_WS, 0, "WEB_SERVER", "GIVE UP");
        return WEB_FALSE;
    }

    suffix = strrchr(uri, '.');

    bool dirty = false;
    if (!isAJAX && suffix && strcmp(suffix, ".html") == 0 && !rendered_html &&
        html_has_params(edata_data, edata_size))
        return WEB_FALSE;

    // Tell web server the file size and modify time so it can make a decision about caching.
    // Modify time _was_ conservative: server start time as .js files have version info appended.
    // Modify time is now:
    //		server running in background (production) mode: build time of server binary.
    //		server running in foreground (development) mode: stat is fetched from filesystems, else build time of server binary.

    // NB: Will see cases of etag_match=N but not_mod_since=Y because of %[] substitution.
    // The size in the etag is different due to the substitution, but the underlying file mtime hasn't changed.

    mc->cache_info.st.st_size = edata_size;
    if (!isAJAX) assert(mtime != 0);
    mc->cache_info.st.st_mtime = mtime;

    const char* response_mime = web_get_mime_type(isAJAX ? mc->uri : uri, "text/plain");
    if (!(isAJAX && evt == WEB_CACHE_INFO)) { // don't print for isAJAX + WEB_CACHE_INFO nop case
        web_printf_all("%-16s %s:%05d size=%6d dirty=%d mtime=[%s] %s %s %s%s\n", (evt == WEB_CACHE_INFO) ? "WEB_CACHE_INFO" : "WEB_REQUEST",
                       ip_forwarded, mc->remote_port,
                       mc->cache_info.st.st_size, dirty, var_ctime_r(&mtime, ctimebuf), isAJAX ? mc->uri : uri, response_mime,
                       (mc->query_string != NULL) ? "qs:" : "", (mc->query_string != NULL) ? mc->query_string : "");
    }

    bool isImage = (suffix && (strcmp(suffix, ".png") == 0 || strcmp(suffix, ".jpg") == 0 || strcmp(suffix, ".jpeg") == 0 ||
                               strcmp(suffix, ".gif") == 0 || strcmp(suffix, ".webp") == 0 || strcmp(suffix, ".ico") == 0));
    bool is_compressible = web_response_is_compressible(response_mime, suffix, isAJAX);
    int rtn = WEB_TRUE;
    if (evt == WEB_CACHE_INFO) {
        if (dirty || isAJAX || web_nocache || !webserver_caching) {
            // web_printf_all("%-16s NO CACHE %s\n", "WEB_CACHE_INFO", isAJAX? mc->uri : uri);
            web_printf_all("%-16s NO CACHE %s%s%s\n", "WEB_CACHE_INFO",
                           dirty ? "dirty-%[] " : "", isAJAX ? "AJAX " : "", isAJAX ? mc->uri : uri);
            rtn = WEB_FALSE; // returning false here will prevent any 304 decision based on the mtime set above
        }
    }
    else {
        // evt == WEB_REQUEST
        const char* hdr_type;
        const char* response_data = kstr_sp((char*)edata_data);
        char* gzip_data = NULL;
        size_t response_size = edata_size;
        bool response_is_gzip = is_gzip && is_compressible;
        if (!response_is_gzip && is_compressible && web_client_accepts_gzip(web_get_header(mc, "Accept-Encoding"))) {
            if (web_gzip_payload(response_data, edata_size, "", 0, &gzip_data, &response_size)) {
                response_is_gzip = true;
            }
            else {
                lprintf("webserver: gzip compression failed for %s\n", isAJAX ? mc->uri : uri);
            }
        }

        // NB: prevent AJAX responses from getting cached by not sending standard headers which include etag etc!
        if (isAJAX) {
            // printf("AJAX: %s %s\n", mc->uri, uri);
            web_send_header(mc, "Content-Type", "text/plain");

            // needed by, e.g., auto-discovery port scanner
            // SECURITY FIXME: can we detect a special request header in the pre-flight and return this selectively?

            // An <iframe sandbox="allow-same-origin"> is not sufficient for subsequent
            // non-same-origin XHRs because the
            // "Access-Control-Allow-Origin: *" must be specified in the pre-flight.
            web_send_header(mc, "Access-Control-Allow-Origin", "*");
            hdr_type = "AJAX";
        }
        else if (web_nocache || !webserver_caching) {
            web_send_header(mc, "Content-Type", web_get_mime_type(uri, "text/plain"));
            hdr_type = "NO-CACHE";
        }
        else {
            web_send_standard_headers(mc, uri, &mc->cache_info.st, "OK", NULL, NULL);
            // Cache image files for a fixed amount of time to keep, e.g.,
            // GPS az/el img from flashing on periodic re-render with Safari.
            // web_send_header(mc, "Cache-Control", "max-age=0");
            // web_send_header(mc, "Cache-Control", isImage? "max-age=31536000":"max-age=0");
            web_send_header(mc, "Cache-Control", isImage ? "max-age=31536000" : "max-age=0, must-revalidate");
            hdr_type = isImage ? "CACHE-IMAGE" : "CACHE-REVAL";
        }

        if (!is_gzip && is_compressible) web_send_header(mc, "Vary", "Accept-Encoding");
        if (response_is_gzip) web_send_header(mc, "Content-Encoding", "gzip");

        web_printf_all("%-16s %11s %s%s\n", "sending", hdr_type, is_min ? "MIN " : "", response_is_gzip ? "GZIP" : "");

        web_printf_sent("%-16s %7d %11s %4s %3s %4s %c%c|%c%c %5d%5s ", "webserver:", response_size, hdr_type,
                        is_file ? "FILE" : "", is_min ? "MIN" : "", response_is_gzip ? "GZIP" : "",
                        mc->cache_info.if_none_match ? 'T' : 'F', mc->cache_info.etag_match ? 'T' : 'F',
                        mc->cache_info.if_mod_since ? 'T' : 'F', mc->cache_info.not_mod_since ? 'T' : 'F',
                       mc->local_port);
        if (web_caching_debug & WEB_CACHING_DEBUG_SENT) {
            if (mc->cache_info.if_none_match && !mc->cache_info.etag_match)
                web_printf_sent("%s %s ", mc->cache_info.etag_server, mc->cache_info.etag_client);
            if (mc->cache_info.if_mod_since && !mc->cache_info.not_mod_since) {
                // two web_printf_all() due to var_ctime_r()
                web_printf_sent("%s ", var_ctime_r(&mc->cache_info.server_mtime, ctimebuf));
                web_printf_sent("%s ", var_ctime_r(&mc->cache_info.client_mtime, ctimebuf));
            }
        }
        web_printf_sent("%15s %s\n", ip_forwarded, isAJAX ? mc->uri : uri);
        if (!isAJAX) web_has_served(WEB_REQUEST, ip_unforwarded, ip_forwarded, mc->uri);

        web_send_header(mc, "Server", web_server_hdr);

        evWS(EC_EVENT, EV_WS, 0, "WEB_SERVER", "web_send_data..");
        web_send_data(mc, gzip_data ? gzip_data : response_data, response_size);
        evWS(EC_EVENT, EV_WS, 0, "WEB_SERVER", "..web_send_data");

        if (gzip_data != NULL) kiwi_ifree(gzip_data, "web_gzip");

        /*
            if (isIndex) {
                const char *ua = web_get_header(mc, "User-Agent");
                printf("UA <%s>\n", ua);
            }
        */
    }

    if (free_edata_data) kiwi_ifree((void*)edata_data, "rendered_html");
    if (free_ajax_data) kstr_free((char*)ajax_data);
    if (free_uri) {
        if (MTR) real_printf("-> uri-bottom FREE %p %d<%s>\n", uri, strlen(uri), uri);
        kiwi_asfree(uri);
    }

    if (evt != WEB_CACHE_INFO) http_bytes += edata_size;
    evWS(EC_EVENT, EV_WS, 0, "WEB_SERVER", evprintf("edata_size %d", edata_size));
    return rtn;
}

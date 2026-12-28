/*
 A number a user entered is a value, including 0. The FT8 extension used to
 overwrite a stored ft8.dT_adj or ft8.SNR_adj of 0 with the factory default
 ("update to new default"), so "no correction" could not be configured at all
 (issue #93 and the same pattern left in SNR_adj). cfg_default_int() is what
 those reads go through, so what it does with a stored 0 and with an absent key
 is pinned here.
*/

#include "types.h"
#include "kiwi.h"
#include "cfg.h"
#include "test_assert.h"
#include "sha256.h"

#include <stdio.h>
#include <string.h>

// init/cfg.cpp and support/str.cpp also reach the rest of the server: the
// coroutine locks, the logging helpers, and things reading a configuration
// never touches here (device files, the DX labels, url and sha256 helpers).
// They are stubbed so the config rules can be exercised on their own.
#include <stdarg.h>
#include <unistd.h>

void _lock_init(lock_t* lock, const char* name, bool recursive) { }
void lock_enter(lock_t* lock) { }
void lock_leave(lock_t* lock) { }

void* kiwi_malloc(const char* from, size_t size) { return malloc(size); }

static void test_printf(const char* fmt, va_list ap) { vfprintf(stderr, fmt, ap); }
void real_printf(const char* fmt, ...) { va_list ap; va_start(ap, fmt); test_printf(fmt, ap); va_end(ap); }
void lprintf(const char* fmt, ...) { va_list ap; va_start(ap, fmt); test_printf(fmt, ap); va_end(ap); }
void alt_printf(const char* fmt, ...) { va_list ap; va_start(ap, fmt); test_printf(fmt, ap); va_end(ap); }

// printf.h turns exit() into kiwi_exit_dont_use() in a KIWI build, so the
// stubs below leave by the syscall directly
char* stprintf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0)
        return NULL;
    char* s = (char*) malloc(n + 1);
    va_start(ap, fmt);
    vsnprintf(s, n + 1, fmt, ap);
    va_end(ap);
    return s;
}

void kiwi_exit_dont_use(int err) { _exit(err); }
void _panic(const char* str, bool coreFile, const char* file, int line) __attribute__((noreturn));
void _panic(const char* str, bool coreFile, const char* file, int line) { fprintf(stderr, "panic %s at %s:%d\n", str, file, line); _exit(1); }
void _sys_panic(const char* str, const char* file, int line) __attribute__((noreturn));
void _sys_panic(const char* str, const char* file, int line) { fprintf(stderr, "sys_panic %s at %s:%d\n", str, file, line); _exit(1); }

void cfg_adm_transition() { }
void dx_label_init() { }
void sd_enable(bool write) { }
int eeprom_check() { return 0; }
bool kiwi_file_exists(const char* fn) { return false; }
off_t kiwi_file_size(const char* fn) { return -1; }
int bits_required(u4_t v) { return 0; }
char* toUnits(int num, int instance) { return (char*) ""; }

extern "C" {
size_t mg_url_encode(const char* src, size_t s_len, char* dst, size_t dst_len) { return 0; }
int mg_url_decode(const char* src, size_t src_len, char* dst, size_t dst_len, int is_form_url_encoded) { return 0; }
void mg_bin2str(char* to, const unsigned char* p, size_t len) { }
}

void sha256_init(SHA256_CTX* ctx) { }
void sha256_update(SHA256_CTX* ctx, const BYTE data[], size_t len) { }
void sha256_final(SHA256_CTX* ctx, BYTE hash[]) { }

static void test_stored_zero_survives()
{
    char json[] = "{ \"ft8\": { \"SNR_adj\": 0, \"dT_adj\": 0, \"other\": 7 } }";
    cfg_t cfg;

    REQUIRE(_cfg_init(&cfg, CFG_IS_JSON, json, "test.json"));

    bool modified = false;
    REQUIRE(json_default_int(&cfg, "ft8.SNR_adj", -22, &modified) == 0);
    REQUIRE(json_default_int(&cfg, "ft8.dT_adj", -1, &modified) == 0);
    REQUIRE(json_default_int(&cfg, "ft8.other", -1, &modified) == 7);

    // nothing had to be filled in, so the caller is not told to write the file back
    REQUIRE(modified == false);

    // and the text is untouched, i.e. a 0 is still what the next start reads
    REQUIRE(strstr(cfg.json, "\"SNR_adj\": 0") != NULL);
    REQUIRE(strstr(cfg.json, "\"dT_adj\": 0") != NULL);
    REQUIRE(strstr(cfg.json, "-22") == NULL);
}

static void test_absent_key_gets_the_default()
{
    char json[] = "{ \"ft8\": { \"dT_adj\": 3 } }";
    cfg_t cfg;

    REQUIRE(_cfg_init(&cfg, CFG_IS_JSON, json, "test.json"));

    bool modified = false;
    REQUIRE(json_default_int(&cfg, "ft8.SNR_adj", -22, &modified) == -22);
    REQUIRE(modified == true);

    // the default that was written is what a later read sees
    modified = false;
    REQUIRE(json_default_int(&cfg, "ft8.SNR_adj", -22, &modified) == -22);
    REQUIRE(modified == false);

    // a key that is there keeps its value
    modified = false;
    REQUIRE(json_default_int(&cfg, "ft8.dT_adj", -1, &modified) == 3);
    REQUIRE(modified == false);
}

static void test_zero_survives_a_write()
{
    char json[] = "{ \"ft8\": { \"dT_adj\": 3 } }";
    cfg_t cfg;

    REQUIRE(_cfg_init(&cfg, CFG_IS_JSON, json, "test.json"));

    // the key is not there yet, so the default is filled in...
    bool modified = false;
    REQUIRE(json_default_int(&cfg, "ft8.SNR_adj", -22, &modified) == -22);
    REQUIRE(modified == true);

    // ...the operator then corrects it to "no correction"...
    json_set_int(&cfg, "ft8.SNR_adj", 0);

    // ...and the next start must read 0, not the default again
    modified = false;
    REQUIRE(json_default_int(&cfg, "ft8.SNR_adj", -22, &modified) == 0);
    REQUIRE(modified == false);
}

int main()
{
    test_stored_zero_survives();
    test_absent_key_gets_the_default();
    test_zero_survives_a_write();
    fprintf(stdout, "cfg_zero: ok\n");
    return 0;
}

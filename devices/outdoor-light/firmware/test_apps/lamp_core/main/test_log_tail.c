/* Unit tests for the log tail of the app (diag.log): line start, plain text, valid UTF-8, size budget. */
#include <string.h>

#include "unity.h"
#include "lamp_log_tail.h"

TEST_CASE("log tail: whole log fits, control characters except newline become '?'", "[log]")
{
    const char log[] = "I (1) a\tb\r\nW (2) \x1b[0;33mx\x7f\n";
    char out[64];
    const size_t n = log_tail(log, strlen(log), 3000, 4000, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("I (1) a?b?\nW (2) ?[0;33mx?\n", out);
    TEST_ASSERT_EQUAL_UINT32(strlen(out), n);
}

TEST_CASE("log tail: starts at a line start when the log is longer than max_raw", "[log]")
{
    const char log[] = "first line\nsecond line\nthird\n";
    char out[64];
    /* the last 10 bytes start inside "second line": the tail begins with "third" */
    TEST_ASSERT_EQUAL_UINT32(6, log_tail(log, strlen(log), 10, 4000, out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("third\n", out);
    /* exactly at a line start: kept */
    TEST_ASSERT_EQUAL_UINT32(18, log_tail(log, strlen(log), 18, 4000, out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("second line\nthird\n", out);
    /* no line start in the window: nothing */
    TEST_ASSERT_EQUAL_UINT32(0, log_tail("abcdefghij", 10, 4, 4000, out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("", out);
    /* out smaller than max_raw: out wins */
    TEST_ASSERT_EQUAL_UINT32(6, log_tail(log, strlen(log), 3000, 4000, out, 8));
    TEST_ASSERT_EQUAL_STRING("third\n", out);
}

TEST_CASE("log tail: valid UTF-8 stays, broken sequences become '?'", "[log]")
{
    char out[64];
    const char ok[] = "Caf\xc3\xa9 \xe2\x82\xac \xf0\x9f\x92\xa1\n";
    TEST_ASSERT_EQUAL_UINT32(strlen(ok), log_tail(ok, strlen(ok), 100, 4000, out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING(ok, out);
    /* lone continuation, overlong, surrogate, above U+10FFFF, truncated at the end */
    const char bad[] = "a\x80"
                       "b\xc0\xaf"
                       "c\xed\xa0\x80"
                       "d\xf4\x90\x80\x80"
                       "e\xe2\x82";
    log_tail(bad, strlen(bad), 100, 4000, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("a?b??c???d????e??", out);
}

TEST_CASE("log tail: drops whole lines from the front until the JSON text fits", "[log]")
{
    char out[64];
    const char log[] = "aaaa\n\"q\"\nzz\\\n";
    /* 13 bytes; JSON lengths: "aaaa\n" 6, "\"q\"\n" 7, "zz\\\n" 6 */
    TEST_ASSERT_EQUAL_UINT32(19, log_tail_json_len(log, strlen(log)));
    TEST_ASSERT_EQUAL_UINT32(13, log_tail(log, strlen(log), 100, 19, out, sizeof(out)));
    TEST_ASSERT_EQUAL_UINT32(8, log_tail(log, strlen(log), 100, 18, out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("\"q\"\nzz\\\n", out);
    TEST_ASSERT_EQUAL_UINT32(4, log_tail(log, strlen(log), 100, 12, out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("zz\\\n", out);
    TEST_ASSERT_EQUAL_UINT32(0, log_tail(log, strlen(log), 100, 5, out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("", out);
    /* a last line without '\n' that is too long goes as a whole */
    TEST_ASSERT_EQUAL_UINT32(0, log_tail("x\nyyyy", 6, 100, 3, out, sizeof(out)));
}

TEST_CASE("log tail: empty and invalid arguments", "[log]")
{
    char out[8] = "zzz";
    TEST_ASSERT_EQUAL_UINT32(0, log_tail(NULL, 0, 100, 100, out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("", out);
    TEST_ASSERT_EQUAL_UINT32(0, log_tail("abc\n", 4, 100, 100, NULL, 10));
    TEST_ASSERT_EQUAL_UINT32(0, log_tail("abc\n", 4, 100, 100, out, 1));
    TEST_ASSERT_EQUAL_STRING("", out);
    TEST_ASSERT_EQUAL_UINT32(0, log_tail("abc\n", 4, 0, 100, out, sizeof(out)));
    TEST_ASSERT_EQUAL_UINT32(0, log_tail_json_len(NULL, 5));
}

TEST_CASE("log tail: worst-case escaping and random bytes never exceed the JSON budget", "[log]")
{
    /* diag.log: 3072 raw bytes, budget 4096 - 9 - 16 - 128 (ops.c) */
    enum { RAW = 3072, BUDGET = 4096 - 9 - 16 - 128, LOG = 16 * 1024 };
    static char big[LOG];
    static char out[RAW + 1];
    /* every byte escaped: lines of quotes and backslashes */
    for (size_t i = 0; i < LOG; i++) {
        big[i] = (i % 40 == 39) ? '\n' : ((i & 1) ? '"' : '\\');
    }
    big[LOG - 1] = '\n';
    size_t n = log_tail(big, LOG, RAW, BUDGET, out, sizeof(out));
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_TRUE(log_tail_json_len(out, n) <= BUDGET);
    TEST_ASSERT_EQUAL_UINT32(n, strlen(out));
    TEST_ASSERT_EQUAL_CHAR('\n', out[n - 1]);
    /* pseudo-random bytes (with newlines): always within budget, no control bytes but '\n' */
    unsigned seed = 12345u;
    for (int round = 0; round < 50; round++) {
        for (size_t i = 0; i < LOG; i++) {
            seed = seed * 1103515245u + 12345u;
            const unsigned char b = (unsigned char)(seed >> 16);
            big[i] = (b % 23 == 0) ? '\n' : (char)b;
        }
        n = log_tail(big, LOG, RAW, BUDGET, out, sizeof(out));
        TEST_ASSERT_TRUE(n <= RAW);
        TEST_ASSERT_TRUE(log_tail_json_len(out, n) <= BUDGET);
        for (size_t i = 0; i < n; i++) {
            const unsigned char c = (unsigned char)out[i];
            TEST_ASSERT_TRUE(c == '\n' || (c >= 0x20u && c != 0x7fu));
        }
    }
}

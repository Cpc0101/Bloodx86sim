#include "guest.h"
#include <compression.h>
#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)

static uint8_t plain[99001], compressed[102400], result[sizeof plain + 4];

int main(void) {
    for (size_t i = 0; i < sizeof plain; ++i) plain[i] = "guest-stream"[i % 12];
    const compression_algorithm algorithms[] = {COMPRESSION_LZFSE, COMPRESSION_LZ4};
    compression_stream s = {0};
    for (unsigned test = 0; test < 2; ++test) {
        compression_algorithm kind = algorithms[test];
        if (test) CHECK(!compression_stream_reinit(&s, COMPRESSION_STREAM_ENCODE, kind));
        else CHECK(!compression_stream_init(&s, COMPRESSION_STREAM_ENCODE, kind));
        CHECK(s.state);
        void *token = s.state;
        s.src_ptr = plain;
        s.src_size = sizeof plain;
        s.dst_ptr = compressed;
        s.dst_size = sizeof compressed;
        CHECK(!compression_stream_process(&s, 0));
        CHECK(!s.src_size && s.src_ptr == plain + sizeof plain && s.dst_ptr != compressed);
        CHECK(compression_stream_process(&s, 1) == COMPRESSION_STATUS_END);
        size_t length = s.dst_ptr - compressed;
        CHECK(length < sizeof compressed - 4);
        CHECK(compression_stream_process(&s, 1) == COMPRESSION_STATUS_END && s.dst_ptr == compressed + length);
        CHECK(!compression_stream_reinit(&s, COMPRESSION_STREAM_DECODE, kind));
        CHECK(token != s.state);
        compression_stream copy = s;
        CHECK(compression_stream_destroy(&copy) == COMPRESSION_STATUS_ERROR);
        void *next = s.state;
        s.state = token;
        CHECK(compression_stream_process(&s, 1) == COMPRESSION_STATUS_ERROR);
        s.state = next;
        s.src_ptr = compressed;
        s.src_size = length + 4;
        s.dst_ptr = result;
        s.dst_size = 3;
        CHECK(!compression_stream_process(&s, 1) && !s.dst_size && s.dst_ptr == result + 3);
        s.dst_size = sizeof plain - 3;
        CHECK(compression_stream_process(&s, 1) == COMPRESSION_STATUS_END);
        CHECK(!s.dst_size && s.src_size == 4 && s.src_ptr == compressed + length);
        CHECK(!memcmp(result, plain, sizeof plain));
        CHECK(!compression_stream_reinit(&s, COMPRESSION_STREAM_DECODE, kind));
        s.src_ptr = compressed;
        s.src_size = length - 1;
        s.dst_ptr = result;
        s.dst_size = sizeof result;
        CHECK(compression_stream_process(&s, 1) == COMPRESSION_STATUS_ERROR && !s.src_size);
        s.src_size = 1;
        CHECK(compression_stream_process(&s, 1) == COMPRESSION_STATUS_ERROR && s.src_size == 1);
    }
    CHECK(!compression_stream_destroy(&s) && !s.state);
    CHECK(compression_stream_destroy(&s) == COMPRESSION_STATUS_ERROR);
    CHECK(compression_stream_init(&s, COMPRESSION_STREAM_ENCODE, COMPRESSION_LZ4_RAW) == COMPRESSION_STATUS_ERROR);
    compression_stream streams[17];
    for (int i = 0; i < 16; ++i)
        CHECK(!compression_stream_init(&streams[i], COMPRESSION_STREAM_ENCODE, COMPRESSION_LZFSE));
    CHECK(compression_stream_init(&streams[16], COMPRESSION_STREAM_ENCODE, COMPRESSION_LZFSE)
          == COMPRESSION_STATUS_ERROR);
    CHECK(!compression_stream_destroy(&streams[5]));
    CHECK(!compression_stream_init(&streams[16], COMPRESSION_STREAM_DECODE, COMPRESSION_LZFSE));
    // Exit with live handles to exercise task-level cleanup under ASan.
    return 0;
}

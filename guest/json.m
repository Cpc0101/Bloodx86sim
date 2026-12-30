// UTF-8 JSON for Foundation data and XCTest event streams. Both directions
// share explicit limits on nesting, aggregate size and object visits.
#include "objc_abi.h"
#include "cf_internal.h"
#include "buffer.h"
extern double strtod(const char *, char **);
extern int snprintf(char *, size_t, const char *, ...);
extern void qsort(void *, size_t, size_t, int (*)(const void *, const void *));
enum { MAX_DEPTH = 64, MAX_VALUES = 1 << 18 };
static void invalid(NSError **err, NSString *detail) {
    if (err) *err = [NSError errorWithDomain:NSCocoaErrorDomain code:3840
                                    userInfo:@{NSLocalizedDescriptionKey:detail}];
}
static bool byte(struct buffer *b, uint8_t c) { return raw(b, &c, 1); }
static bool quoted(struct buffer *b, Ref string, unsigned options) {
    const uint8_t *s = (const uint8_t *)CFStringGetCStringPtr(string, UTF8);
    if (!s || !byte(b, '"')) return false;
    size_t n = bx_utf8_size(string), start = 0;
    const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < n; ++i) {
        uint8_t c = s[i];
        if (c >= 32 && c != '"' && c != '\\' && (c != '/' || (options & 8))) continue;
        if (!raw(b, s + start, i - start) || !byte(b, '\\')) return false;
        if (c >= 32) { if (!byte(b, c)) return false; }
        else {
            char escape[] = {'u', '0', '0', hex[c >> 4], hex[c & 15]};
            if (!raw(b, escape, 5)) return false;
        }
        start = i + 1;
    }
    return raw(b, s + start, n - start) && byte(b, '"');
}
static bool line(struct buffer *b, unsigned depth, unsigned options) {
    if (!(options & 1)) return true;
    if (!byte(b, 10) || !room(b, 2 * depth)) return false;
    memset(b->p + b->size, ' ', depth * 2);
    b->size += depth * 2;
    return true;
}
static int compare(const void *l, const void *r) {
    Ref a = *(const Ref *)l, b = *(const Ref *)r;
    size_t n = bx_utf8_size(a), m = bx_utf8_size(b);
    int c = memcmp(CFStringGetCStringPtr(a, UTF8), CFStringGetCStringPtr(b, UTF8), n < m ? n : m);
    return c ? c : (n > m) - (n < m);
}
struct writer { struct buffer buf; unsigned options, left; Ref stack[MAX_DEPTH], null; };
static bool emit(struct writer *w, Ref obj, unsigned depth) {
    obj = bx_canonical(obj);
    if (!obj || depth >= MAX_DEPTH || !w->left) return false;
    --w->left;
    struct buffer *b = &w->buf;
    Type t = CFGetTypeID(obj);
    if (!depth && !(w->options & 4) && t != ARRAY && t != DICT) return false;
    if (obj == w->null) return raw(b, "null", 4);
    if (t == BOOLEAN) return CFBooleanGetValue(obj) ? raw(b, "true", 4) : raw(b, "false", 5);
    if (t == STRING) return quoted(b, obj, w->options);
    if (t == NUMBER) {
        char text[64];
        struct number tmp;
        const struct number *n = bx_number(obj, &tmp);
        int written;
        if (n->kind == REAL) {
            if (!__builtin_isfinite(n->real)) return false;
            written = snprintf(text, sizeof text, "%.17g", n->real);
        } else if (n->kind == UNSIGNED) written = snprintf(text, sizeof text, "%llu", (unsigned long long)n->u);
        else written = snprintf(text, sizeof text, "%lld", (long long)n->value);
        return written > 0 && (size_t)written < sizeof text && raw(b, text, written);
    }
    if (t != ARRAY && t != DICT) return false;
    for (unsigned i = 0; i < depth; ++i) if (w->stack[i] == obj) return false;
    w->stack[depth] = obj;
    bool dict = t == DICT;
    size_t n = dict ? CFDictionaryGetCount(obj) : CFArrayGetCount(obj);
    if (n > w->left || !byte(b, dict ? '{' : '[')) return false;
    Ref *keys = NULL;
    if (dict && n) {
        keys = calloc(n, sizeof *keys);
        if (!keys) return false;
        CFDictionaryGetKeysAndValues(obj, keys, NULL);
        for (size_t i = 0; i < n; ++i) if (CFGetTypeID(keys[i]) != STRING) goto bad;
        if (w->options & 2) qsort(keys, n, sizeof *keys, compare);
    }
    for (size_t i = 0; i < n; ++i) {
        if ((i && !byte(b, ',')) || !line(b, depth + 1, w->options)) goto bad;
        if (dict) {
            if (!quoted(b, keys[i], w->options) || !byte(b, ':') ||
                ((w->options & 1) && !byte(b, ' '))) goto bad;
        }
        if (!emit(w, dict ? CFDictionaryGetValue(obj, keys[i]) : CFArrayGetValueAtIndex(obj, i), depth + 1))
            goto bad;
    }
    free(keys);
    return (!n || line(b, depth, w->options)) && byte(b, dict ? '}' : ']');
bad:
    free(keys);
    return false;
}

struct parser { const uint8_t *p, *end; unsigned options, left; };
static bool take(struct parser *s, char c) {
    if (s->p == s->end || *s->p != (unsigned char)c) return false;
    ++s->p;
    return true;
}
static void spaces(struct parser *s) {
    while (s->p < s->end && (*s->p == 32 || *s->p == 9 || *s->p == 10 || *s->p == 13)) ++s->p;
}
static bool unit(struct parser *s, unsigned *out) {
    if (s->end - s->p < 4) return false;
    unsigned value = 0;
    for (int i = 0; i < 4; ++i) {
        unsigned ch = *s->p++;
        if (ch >= '0' && ch <= '9') ch -= '0';
        else if ((ch | 32) >= 'a' && (ch | 32) <= 'f') ch = (ch | 32) - 'a' + 10;
        else return false;
        value = value * 16 + ch;
    }
    *out = value;
    return true;
}
static bool unicode_escape(struct parser *s, struct buffer *b) {
    unsigned code;
    if (!unit(s, &code)) return false;
    if (code >= 0xd800 && code <= 0xdbff) {
        unsigned low;
        if (!take(s, '\\') || !take(s, 'u') || !unit(s, &low) || low < 0xdc00 || low > 0xdfff) return false;
        code = 0x10000 + ((code - 0xd800) << 10) + low - 0xdc00;
    } else if (code >= 0xdc00 && code <= 0xdfff) return false;
    if (code < 128) return byte(b, code);
    if (code < 2048) return byte(b, 0xc0 | (code >> 6)) && byte(b, 128 | (code & 63));
    if (code < 65536) {
        if (!byte(b, 0xe0 | (code >> 12))) return false;
    } else if (!byte(b, 0xf0 | (code >> 18)) || !byte(b, 128 | ((code >> 12) & 63))) return false;
    return byte(b, 128 | ((code >> 6) & 63)) && byte(b, 128 | (code & 63));
}
static Ref string(struct parser *s) {
    if (!take(s, '"')) return NULL;
    struct buffer b = {0};
    Ref value = NULL;
    while (s->p < s->end) {
        uint8_t ch = *s->p++;
        if (ch < 32) break;
        if (ch == '"') { value = CFStringCreateWithBytes(NULL, b.p, b.size, UTF8, false); break; }
        if (ch == '\\') {
            if (s->p == s->end) break;
            ch = *s->p++;
            if (ch == 'u') { if (!unicode_escape(s, &b)) break; continue; }
            if (ch == 'n') ch = 10;
            else if (ch == 'b') ch = 8;
            else if (ch == 't') ch = 9;
            else if (ch == 'r') ch = 13;
            else if (ch == 'f') ch = 12;
            else if (ch != '"' && ch != '\\' && ch != '/') break;
        }
        if (!byte(&b, ch)) break;
    }
    free(b.p);
    return value;
}
static bool digit(struct parser *s) { return s->p != s->end && *s->p >= '0' && *s->p <= '9'; }
static Ref number(struct parser *s) {
    const uint8_t *start = s->p;
    bool minus = take(s, '-'), real = false;
    if (!digit(s)) return NULL;
    uint64_t value = 0;
    if (!take(s, '0')) {
        while (digit(s)) {
            unsigned d = *s->p++ - '0';
            if (value > (UINT64_MAX - d) / 10) real = true;
            value = value * 10 + d;
        }
    }
    if (take(s, '.')) {
        if (!digit(s)) return NULL;
        while (digit(s)) ++s->p;
        real = true;
    }
    if (take(s, 'e') || take(s, 'E')) {
        if (!take(s, '-')) take(s, '+');
        if (!digit(s)) return NULL;
        while (digit(s)) ++s->p;
        real = true;
    }
    if (!real && (!minus || value <= (UINT64_C(1) << 63))) {
        if (!minus && value > INT64_MAX) return __bx_unsigned_number(value);
        if (minus) value = 0 - value;
        return CFNumberCreate(NULL, 4, &value);
    }
    size_t n = s->p - start;
    if (n >= 1024) return NULL;
    char buf[1024], *end;
    memcpy(buf, start, n);
    buf[n] = 0;
    double d = strtod(buf, &end);
    return end == buf + n && __builtin_isfinite(d) ? CFNumberCreate(NULL, 6, &d) : NULL;
}
static Ref parse(struct parser *s, unsigned depth) {
    spaces(s);
    if (depth >= MAX_DEPTH || !s->left || s->p == s->end) return NULL;
    --s->left;
    bool dict = take(s, '{');
    if (!dict && !take(s, '[')) {
        if (!depth && !(s->options & 4)) return NULL;
        if (*s->p == '"') {
            Ref value = string(s);
            if (value && (s->options & 2)) {
                id mutable = [[NSMutableString stringWithString:(id)value] retain];
                CFRelease(value);
                return mutable;
            }
            return value;
        }
        if (*s->p == '-' || digit(s)) return number(s);
        if (s->end - s->p >= 4 && !memcmp(s->p, "true", 4)) { s->p += 4; return kCFBooleanTrue; }
        if (s->end - s->p >= 5 && !memcmp(s->p, "false", 5)) { s->p += 5; return kCFBooleanFalse; }
        if (s->end - s->p >= 4 && !memcmp(s->p, "null", 4)) { s->p += 4; return [[NSNull null] retain]; }
        return NULL;
    }
    void *v = dict ? CFDictionaryCreateMutable(NULL, 0, kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks)
                   : CFArrayCreateMutable(NULL, 0, kCFTypeArrayCallBacks);
    if (!v) return NULL;
    char close = dict ? '}' : ']';
    spaces(s);
    if (take(s, close)) return v;
    for (;;) {
        Ref key = NULL;
        if (dict) {
            spaces(s);
            key = string(s);
            spaces(s);
            if (!key || !take(s, ':')) { CFRelease(key); break; }
        }
        Ref value = parse(s, depth + 1);
        if (!value) { CFRelease(key); break; }
        if (dict) CFDictionarySetValue(v, key, value);
        else CFArrayAppendValue(v, value);
        CFRelease(key);
        CFRelease(value);
        spaces(s);
        if (take(s, close)) return v;
        if (!take(s, ',')) break;
    }
    CFRelease(v);
    return NULL;
}

@implementation NSJSONSerialization
+ (BOOL)isValidJSONObject:(id)obj {
    struct writer w = {.left = MAX_VALUES, .null = [NSNull null]};
    BOOL ok = emit(&w, obj, 0);
    free(w.buf.p);
    return ok;
}
+ (NSData *)dataWithJSONObject:(id)obj options:(NSUInteger)options error:(NSError **)err {
    if (err) *err = nil;
    struct writer w = {.left = MAX_VALUES, .options = options, .null = [NSNull null]};
    BOOL ok = emit(&w, obj, 0);
    NSData *data = ok ? [NSData dataWithBytes:w.buf.p length:w.buf.size] : nil;
    free(w.buf.p);
    if (!data) invalid(err, @"Cannot represent this object as JSON");
    return data;
}
+ (id)JSONObjectWithData:(NSData *)data options:(NSUInteger)options error:(NSError **)err {
    if (err) *err = nil;
    size_t n = data.length;
    const uint8_t *bytes = data.bytes;
    Ref result = NULL;
    if (bytes && n && n <= BUFFER_MAX) {
        struct parser s = {bytes, bytes + n, options, MAX_VALUES};
        if (n >= 3 && !memcmp(bytes, "\xef\xbb\xbf", 3)) s.p += 3;
        result = parse(&s, 0);
        spaces(&s);
        if (s.p != s.end) { CFRelease(result); result = NULL; }
    }
    if (!result) invalid(err, @"Invalid UTF-8 JSON");
    return objc_autorelease((id)result);
}
@end

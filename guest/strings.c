// Darwin constants carry either narrow bytes or native UTF-16 code units.
// Dynamic strings store validated UTF-8 plus the UTF-16 length required by CF.
#include "cf_internal.h"
struct string { struct base head; const char *bytes; Index size, units; };
struct cached { struct cached *next; Ref original, utf8; };
static atomic_bool guard;
static struct cached *converted;
enum { MAX_STRING = 16 << 20 };

static bool scalar(const uint8_t *data, size_t n, size_t *pos, unsigned *value) {
    unsigned first = data[(*pos)++];
    if (first < 128) { *value = first; return true; }
    if (first < 0xc2 || first > 0xf4) return false;
    unsigned more = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
    unsigned code = first & (63 >> more);
    if (more > n - *pos) return false;
    for (unsigned i = 0; i < more; ++i) {
        unsigned c = data[(*pos)++];
        if ((c & 0xc0) != 0x80) return false;
        code = (code << 6) | (c & 63);
    }
    if ((more == 2 && code < 0x800) || (more == 3 && code < 0x10000) ||
        (code >= 0xd800 && code <= 0xdfff) || code > 0x10ffff) return false;
    *value = code;
    return true;
}

static Ref adopt(char *text, size_t bytes, bool ascii) {
    if (!text) return NULL;
    size_t units = 0;
    for (size_t i = 0; i < bytes;) {
        unsigned value;
        if (!scalar((const uint8_t *)text, bytes, &i, &value) || (ascii && value >= 128)) {
            free(text);
            return NULL;
        }
        units += value > 0xffff ? 2 : 1;
    }
    struct string *s = NEW(STRING, string);
    if (!s) { free(text); return NULL; }
    s->bytes = text;
    s->size = bytes;
    s->units = units;
    return s;
}
void bx_string_free(Ref r) { free((void *)((const struct string *)r)->bytes); }

Ref CFStringCreateWithCharacters(Ref allocator, const uint16_t *chars, Index n) {
    (void)allocator;
    if (n < 0 || n > MAX_STRING || (n && !chars)) return NULL;
    char *buf = malloc(3 * n + 1);
    if (!buf) return NULL;
    size_t pos = 0;
    for (Index i = 0; i < n; ++i) {
        unsigned c = chars[i];
        if (c >= 0xd800 && c <= 0xdfff) {
            if (c >= 0xdc00 || i + 1 >= n || (chars[i + 1] & 0xfc00) != 0xdc00) {
                free(buf);
                return NULL;
            }
            c = 0x10000 + ((c & 1023) << 10) + (chars[++i] & 1023);
        }
        if (c < 128) { buf[pos++] = c; continue; }
        if (c >= 0x10000) {
            buf[pos++] = 0xf0 | (c >> 18);
            buf[pos++] = 0x80 | ((c >> 12) & 63);
        } else if (c >= 0x800) buf[pos++] = 0xe0 | (c >> 12);
        if (c >= 0x800) buf[pos++] = 0x80 | ((c >> 6) & 63);
        else buf[pos++] = 0xc0 | (c >> 6);
        buf[pos++] = 0x80 | (c & 63);
    }
    buf[pos] = 0;
    return adopt(buf, pos, false);
}

static bool encoding(unsigned e) { return e == UTF8 || e == 0x600; }
Ref CFStringCreateWithBytes(Ref allocator, const uint8_t *bytes, Index n, unsigned e, bool external) {
    (void)allocator;
    if (n < 0 || n > MAX_STRING || (n && !bytes) || !encoding(e)) return NULL;
    if (external && e == UTF8 && n >= 3 && !memcmp(bytes, "\xef\xbb\xbf", 3)) { bytes += 3; n -= 3; }
    char *buf = malloc(n + 1);
    if (!buf) return NULL;
    if (n) memcpy(buf, bytes, n);
    buf[n] = 0;
    return adopt(buf, n, e == 0x600);
}
Ref CFStringCreateWithCString(Ref allocator, const char *text, unsigned e) {
    return text ? CFStringCreateWithBytes(allocator, (const uint8_t *)text, strlen(text), e, false) : NULL;
}
Ref CFStringCreateCopy(Ref allocator, Ref str) {
    (void)allocator;
    return CFGetTypeID(str) == STRING ? CFRetain(str) : NULL;
}

static const struct string *as_utf8(Ref str) {
    str = bx_canonical(str);
    if (CFGetTypeID(str) != STRING) return NULL;
    const struct string *s = str;
    if (!constant(str) || !(s->head.type & 0x10)) return s;
    // Literal objects have image lifetime. Keep their converted pointers
    // stable for UTF8String callers across threads and autorelease pools.
    lock(&guard);
    struct cached *c = converted;
    while (c && c->original != str) c = c->next;
    if (!c) {
        c = calloc(1, sizeof *c);
        if (c) {
            c->original = str;
            c->utf8 = CFStringCreateWithCharacters(NULL, (const uint16_t *)s->bytes, s->size);
            c->next = converted;
            converted = c;
        }
    }
    unlock(&guard);
    return c ? c->utf8 : NULL;
}
Index CFStringGetLength(Ref str) {
    str = bx_canonical(str);
    const struct string *s = str;
    return CFGetTypeID(str) == STRING ? (constant(str) ? s->size : s->units) : 0;
}
size_t bx_utf8_size(Ref str) {
    const struct string *s = as_utf8(str);
    return s ? s->size : 0;
}
// NSString indices count UTF-16 code units. Never use one directly as a
// byte offset unless all the scalars in the string are single-byte ASCII.
size_t bx_string_offset(Ref str, size_t index) {
    const struct string *s = as_utf8(str);
    if (!s || index > (size_t)CFStringGetLength(str)) return SIZE_MAX;
    size_t size = s->size;
    if (size == (size_t)CFStringGetLength(str)) return index;
    size_t pos = 0;
    while (index && pos < size) {
        unsigned value;
        if (!scalar((const uint8_t *)s->bytes, size, &pos, &value)) return SIZE_MAX;
        if (value > 0xffff && !--index) return SIZE_MAX;
        --index;
    }
    return index ? SIZE_MAX : pos;
}
uint16_t CFStringGetCharacterAtIndex(Ref str, Index index) {
    const struct string *s = as_utf8(str);
    if (!s || index < 0 || index >= CFStringGetLength(str)) return 0;
    if (s->size == CFStringGetLength(str)) return (uint8_t)s->bytes[index];
    for (size_t pos = 0; pos < (size_t)s->size;) {
        unsigned value;
        if (!scalar((const uint8_t *)s->bytes, s->size, &pos, &value)) return 0;
        if (value > 0xffff) {
            value -= 0x10000;
            if (!index--) return 0xd800 + (value >> 10);
            value = 0xdc00 + (value & 1023);
        }
        if (!index--) return value;
    }
    return 0;
}

// Common editing boundaries for combining accents, selectors, skin tones,
// flags and joined emoji. This is a bounded subset of Unicode segmentation.
static bool extend(unsigned c) {
    return (c >= 0x300 && c <= 0x36f) || (c >= 0x1ab0 && c <= 0x1aff) ||
           (c >= 0x1dc0 && c <= 0x1dff) || (c >= 0x20d0 && c <= 0x20ff) ||
           (c >= 0xfe00 && c <= 0xfe0f) || (c >= 0xfe20 && c <= 0xfe2f) ||
           (c >= 0x1f3fb && c <= 0x1f3ff) || (c >= 0xe0100 && c <= 0xe01ef);
}
bool bx_string_cluster(Ref str, size_t index, size_t *start, size_t *length) {
    const struct string *s = as_utf8(str);
    if (!s || index >= (size_t)CFStringGetLength(str)) return false;
    size_t units = 0, first = 0;
    unsigned prev = 0, flags = 0;
    for (size_t pos = 0; pos < (size_t)s->size;) {
        unsigned c;
        if (!scalar((const uint8_t *)s->bytes, s->size, &pos, &c)) return false;
        bool flag = c >= 0x1f1e6 && c <= 0x1f1ff;
        bool joined = (prev == 13 && c == 10) || (prev >= 32 && c >= 32 &&
                      (extend(c) || prev == 0x200d || c == 0x200d || (flag && (flags & 1))));
        if (!joined) {
            if (units > index) break;
            first = units;
        }
        units += c > 0xffff ? 2 : 1;
        prev = c;
        flags = flag ? flags+1 : 0;
    }
    *start = first;
    *length = units-first;
    return true;
}

bool bx_utf16(Ref str, uint16_t *out, size_t capacity) {
    const struct string *s = as_utf8(str);
    if (!s || (size_t)CFStringGetLength(str) > capacity) return false;
    for (size_t i = 0; i < (size_t)s->size;) {
        unsigned c;
        if (!scalar((const uint8_t *)s->bytes, s->size, &i, &c)) return false;
        if (c <= 0xffff) *out++ = c;
        else {
            *out++ = 0xd800 + ((c - 0x10000) >> 10);
            *out++ = 0xdc00 + (c & 1023);
        }
    }
    return true;
}

const char *CFStringGetCStringPtr(Ref str, unsigned e) {
    const struct string *s = as_utf8(str);
    return s && encoding(e) && (e != 0x600 || s->size == CFStringGetLength(str)) ? s->bytes : NULL;
}
bool CFStringGetCString(Ref str, char *out, Index capacity, unsigned e) {
    const char *text = CFStringGetCStringPtr(str, e);
    size_t n = bx_utf8_size(str);
    if (!text || !out || capacity <= 0 || n >= (size_t)capacity) return false;
    memcpy(out, text, n + 1);
    return true;
}

// Apple ARM64 va_list uses consecutive 8-byte argument slots. Translate
// object descriptions in a private copy, never altering the caller's stack.
Ref CFStringCreateWithFormatAndArguments(Ref allocator, Ref options, Ref format, va_list ap) {
    (void)allocator;
    (void)options;
    const char *source = CFStringGetCStringPtr(format, UTF8);
    if (!source) return NULL;
    char *fmt = strdup(source);
    if (!fmt) return NULL;
    uint64_t slots[64];
    Ref descriptions[64];
    size_t count = 0, held = 0;
    Ref result = NULL;
    for (char *f = fmt; *f; ++f) {
        if (*f != '%') continue;
        if (*++f == '%') continue;
        while (*f && strchr("#0- +.123456789hljzt*", *f)) {
            if (*f++ == '*') {
                if (count == 64) goto done;
                slots[count++] = va_arg(ap, unsigned);
            }
        }
        if (count == 64 || !*f || !strchr("@diouxXcpsaAeEfFgG", *f)) goto done;
        if (*f == '@') {
            Ref value = va_arg(ap, Ref);
            Ref text = descriptions[held++] = CFCopyDescription(value);
            slots[count++] = (uintptr_t)CFStringGetCStringPtr(text, UTF8);
            *f = 's';
        } else slots[count++] = va_arg(ap, uint64_t);
    }
    int n = vsnprintf(NULL, 0, fmt, (va_list)slots);
    if (n < 0 || n > 1048576) goto done;
    char *text = malloc((size_t)n + 1);
    if (text && vsnprintf(text, n + 1, fmt, (va_list)slots) == n) result = adopt(text, n, false);
    else free(text);
done:
    for (size_t i = 0; i < held; ++i) CFRelease(descriptions[i]);
    free(fmt);
    return result;
}

Ref CFStringCreateWithFormat(Ref allocator, Ref options, Ref format, ...) {
    va_list ap;
    va_start(ap, format);
    Ref result = CFStringCreateWithFormatAndArguments(allocator, options, format, ap);
    va_end(ap);
    return result;
}

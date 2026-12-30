// Read a bounded property list through the guest filesystem. The
// document type is metadata only. No network access or entity expansion.
#include "cf_internal.h"
enum { LIMIT = 1024 * 1024 };
struct resource { struct base head; char *path; int fd; };
static Type url, stream;
static Ref describe_url(Ref r) {
    return CFStringCreateWithFormat(NULL, NULL, BX_STRING("file://%s"), ((const struct resource *)r)->path);
}
static void cleanup(Ref r) {
    const struct resource *f = r;
    if (f->fd >= 0) close(f->fd);
    free(f->path);
}
static struct resource *resource(bool file, const char *path, Index n) {
    static atomic_bool guard;
    static const struct runtime_class u = {.name = "CFURL", .finalize = cleanup, .description = describe_url};
    static const struct runtime_class s = {.name = "CFReadStream", .finalize = cleanup};
    lock(&guard);
    if (!url) url = _CFRuntimeRegisterClass(&u);
    if (!stream) stream = _CFRuntimeRegisterClass(&s);
    unlock(&guard);
    struct resource *r = _CFRuntimeCreateInstance(NULL, file ? stream : url,
                                                  sizeof *r - sizeof r->head, NULL);
    if (r) {
        r->fd = -1;
        r->path = strndup(path, n);
        if (!r->path) { CFRelease(r); return NULL; }
    }
    return r;
}

Ref CFURLCreateFromFileSystemRepresentation(Ref alloc, const unsigned char *path, Index size, bool dir) {
    (void)alloc;
    (void)dir;
    if (!path || size <= 0 || size > 4096 || memchr(path, 0, size)) return NULL;
    return resource(false, (const char *)path, size);
}
Ref CFReadStreamCreateWithFile(Ref alloc, Ref r) {
    (void)alloc;
    if (!r || CFGetTypeID(r) != url) return NULL;
    const char *name = ((const struct resource *)r)->path;
    return resource(true, name, strlen(name));
}
bool CFReadStreamOpen(Ref r) {
    struct resource *s = (struct resource *)r;
    return s && CFGetTypeID(r) == stream && s->fd == -1 && (s->fd = open(s->path, 0)) >= 0;
}
void CFReadStreamClose(Ref r) {
    struct resource *s = (struct resource *)r;
    if (s && CFGetTypeID(r) == stream && s->fd >= 0) { close(s->fd); s->fd = -1; }
}

struct input { char *cur; unsigned count; };
static bool accept(struct input *s, const char *text) {
    size_t length = strlen(text);
    if (strncmp(s->cur, text, length)) return false;
    s->cur += length;
    return true;
}
static bool skip_to(struct input *s, const char *end) {
    char *p = strstr(s->cur, end);
    if (!p) return false;
    s->cur = p + strlen(end);
    return true;
}
static void spaces(struct input *s) {
    for (;;) {
        while (*s->cur && strchr(" \t\r\n", *s->cur)) ++s->cur;
        if (!accept(s, "<!--") || !skip_to(s, "-->")) return;
    }
}

static Ref text(struct input *s, const char *end) {
    char *start = s->cur, *out = start;
    while (*s->cur && *s->cur != '<') {
        if (*s->cur != '&') *out++ = *s->cur++;
        else if (accept(s, "&amp;")) *out++ = '&';
        else if (accept(s, "&lt;")) *out++ = '<';
        else if (accept(s, "&gt;")) *out++ = '>';
        else if (accept(s, "&apos;")) *out++ = 39;
        else if (accept(s, "&quot;")) *out++ = '"';
        else return NULL;
    }
    if (!accept(s, end)) return NULL;
    *out = 0;
    return CFStringCreateWithCString(NULL, start, UTF8);
}

static Ref parse(struct input *s, unsigned depth) {
    if (depth > 32 || ++s->count > 16384) return NULL;
    spaces(s);
    if (accept(s, "<string>")) return text(s, "</string>");
    if (accept(s, "<string/>")) return CFStringCreateWithCString(NULL, "", UTF8);
    if (accept(s, "<integer>")) {
        char *stop;
        long number = strtol(s->cur, &stop, 10);
        if (stop == s->cur) return NULL;
        s->cur = stop;
        if (!accept(s, "</integer>")) return NULL;
        return CFNumberCreate(NULL, 10, &number);
    }
    if (accept(s, "<true/>")) return kCFBooleanTrue;
    if (accept(s, "<false/>")) return kCFBooleanFalse;
    bool dict = accept(s, "<dict");
    if (!dict && !accept(s, "<array")) return NULL;
    bool empty = accept(s, "/>");
    if (!empty && !accept(s, ">")) return NULL;
    void *v = dict ? CFDictionaryCreateMutable(NULL, 0, kCFTypeDictionaryKeyCallBacks,
                                               kCFTypeDictionaryValueCallBacks)
                   : CFArrayCreateMutable(NULL, 0, kCFTypeArrayCallBacks);
    if (!v || empty) return v;
    for (;;) {
        spaces(s);
        if (accept(s, dict ? "</dict>" : "</array>")) return v;
        Ref key = NULL;
        if (dict && (!accept(s, "<key>") || !(key = text(s, "</key>")))) break;
        Ref item = parse(s, depth + 1);
        if (!item) { CFRelease(key); break; }
        if (dict) CFDictionarySetValue(v, key, item);
        else CFArrayAppendValue(v, item);
        CFRelease(key);
        CFRelease(item);
    }
    CFRelease(v);
    return NULL;
}
static Ref document(struct input *s) {
    spaces(s);
    if (accept(s, "<?xml") && !skip_to(s, "?>")) return NULL;
    spaces(s);
    if (accept(s, "<!DOCTYPE plist") && !skip_to(s, ">")) return NULL;
    spaces(s);
    if (!accept(s, "<plist") || !skip_to(s, ">")) return NULL;
    Ref obj = parse(s, 0);
    spaces(s);
    if (!accept(s, "</plist>")) { CFRelease(obj); return NULL; }
    spaces(s);
    if (*s->cur) { CFRelease(obj); return NULL; }
    return obj;
}

Ref CFPropertyListCreateWithStream(Ref alloc, Ref r, Index length, unsigned long options,
                                   Index *format, Ref *error) {
    (void)alloc;
    (void)options;
    if (error) *error = NULL;
    const struct resource *src = r;
    if (!r || CFGetTypeID(r) != stream || src->fd < 0 || length < 0 || length > LIMIT) return NULL;
    char *buf = NULL;
    Index total = 0, limit = length ? length : LIMIT + 1;
    Ref result = NULL;
    while (total < limit) {
        Index room = limit - total;
        if (room > 8192) room = 8192;
        char *next = realloc(buf, total + room + 1);
        if (!next) goto done;
        buf = next;
        long n = read(src->fd, buf + total, room);
        if (n < 0) goto done;
        if (!n) break;
        total += n;
    }
    if (!total || total > LIMIT || (length && length != total)) goto done;
    buf[total] = 0;
    bool binary = total >= 8 && !memcmp(buf, "bplist00", 8);
    if (binary) result = bx_binary_read((const uint8_t *)buf, total);
    else if (!memchr(buf, 0, total)) result = document(&(struct input){.cur = buf});
    if (format && result) *format = binary ? 200 : 100;
done:
    free(buf);
    return result;
}

Ref CFPropertyListCreateWithData(Ref allocator, Ref data, unsigned long options, Index *format, Ref *error) {
    (void)allocator;
    (void)options;
    if (error) *error = NULL;
    size_t size = CFDataGetLength(data);
    const uint8_t *p = CFDataGetBytePtr(data);
    if (!size || !p) return NULL;
    bool binary = size >= 8 && !memcmp(p, "bplist00", 8);
    Ref result = NULL;
    if (binary) result = bx_binary_read(p, size);
    else if (size <= LIMIT && !memchr(p, 0, size)) {
        char *text = strndup((const char *)p, size);
        if (text) result = document(&(struct input){.cur = text});
        free(text);
    }
    if (format && result) *format = binary ? 200 : 100;
    return result;
}

Ref CFURLCopyFileSystemPath(Ref r, Index style) {
    if (!r || !url || CFGetTypeID(r) != url || style) return NULL;
    return CFStringCreateWithCString(NULL, ((const struct resource *)r)->path, UTF8);
}

extern int _NSGetExecutablePath(char *, uint32_t *);
struct bundle { struct base head; Ref url; };
static struct bundle *main_bundle;
Ref CFBundleGetMainBundle(void) {
    static atomic_bool busy;
    static const struct runtime_class type = {.name = "CFBundle"};
    lock(&busy);
    if (!main_bundle) {
        char path[4096];
        uint32_t size = sizeof path;
        if (!_NSGetExecutablePath(path, &size)) {
            char *end = path + strlen(path);
            while (end != path && end[-1] != '/') --end;
            if (end > path + 1) --end;
            if (end > path) {
                Ref dir = CFURLCreateFromFileSystemRepresentation(NULL, (const uint8_t *)path, end - path, true);
                if (dir) {
                    main_bundle = NEW(_CFRuntimeRegisterClass(&type), bundle);
                    if (main_bundle) main_bundle->url = dir;
                    else CFRelease(dir);
                }
            }
        }
    }
    unlock(&busy);
    return main_bundle;
}
Ref CFBundleCopyBundleURL(Ref r) { return r && r == main_bundle ? CFRetain(main_bundle->url) : NULL; }

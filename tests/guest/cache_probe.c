typedef unsigned long word;
extern const void *_dyld_get_shared_cache_range(word *);
extern int _dyld_get_shared_cache_uuid(unsigned char *);
extern int __shared_region_check_np(word *);
int main(void) {
    word len, start;
    const char *cache = _dyld_get_shared_cache_range(&len);
    unsigned char uuid[16];
    if ((word)cache != 0x180000000UL || len != 0x18000 || cache[0] != 'd') return 1;
    if (!_dyld_get_shared_cache_uuid(uuid) || uuid[0] != 1 || uuid[15] != 1) return 2;
    if (__shared_region_check_np(&start) || start != (word)cache) return 3;
    const volatile word *items = (const volatile word *)(cache + 0x8200);
    if (items[0] != start + 0x4800 || items[1] != start + 0x10800) return 4;
    return 0;
}

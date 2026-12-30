#import <XCTest/XCTest.h>
#import "cf.h"

@interface CollectionTests : XCTestCase @end
@implementation CollectionTests
- (void)testArrays {
    NSArray *literal = @[@"one", @"two"];
    NSMutableArray *a = [literal mutableCopy];
    NSArray *snapshot = [a copy];
    XCTAssertFalse([snapshot isKindOfClass:NSMutableArray.class]);
    XCTAssertTrue([a isKindOfClass:NSMutableArray.class]);
    XCTAssertEqualObjects(a, literal);
    [a insertObject:@"first" atIndex:0];
    a[1] = @"second";
    a[a.count] = @"third";
    [a exchangeObjectAtIndex:2 withObjectAtIndex:3];
    [a removeLastObject];
    XCTAssertEqualObjects([a componentsJoinedByString:@"."], @"first.second.third");
    XCTAssertEqualObjects(snapshot, literal);
    XCTAssertEqualObjects(a.firstObject, @"first");
    XCTAssertEqualObjects(a.lastObject, @"third");
    XCTAssertEqualObjects([a subarrayWithRange:NSMakeRange(1,2)], (@[@"second",@"third"]));
    [a addObjectsFromArray:a];
    [a removeObject:@"first"];
    [a removeObjectsInRange:NSMakeRange(1,2)];
    XCTAssertEqual(a.count,2ul);
    __block NSUInteger n = 0;
    [a enumerateObjectsUsingBlock:^(id item, NSUInteger index, BOOL *stop) {
        XCTAssertEqualObjects(item, @"second");
        n = index + 1;
        *stop = YES;
    }];
    XCTAssertEqual(n,1ul);
    XCTAssertThrows([a objectAtIndex:a.count]);
    XCTAssertThrows([a insertObject:@"bad" atIndex:a.count+1]);
    XCTAssertThrows([a subarrayWithRange:NSMakeRange(1,~0ul)]);
    XCTAssertThrows([a addObject:nil]);
    [a setArray:[NSArray arrayWithObjects:@"a", @"b", @"c", nil]];
    XCTAssertEqual([a indexOfObject:@"c"],2ul);
    NSMutableArray *b = [NSMutableArray new];
    [b addObject:@"object"];
    XCTAssertEqualObjects(b[0], @"object");
}
- (void)testDictionary {
    NSMutableDictionary *d = [[NSMutableDictionary alloc] initWithCapacity:64];
    NSMutableString *key = [@"key" mutableCopy];
    d[key] = @"value";
    [key appendString:@"-changed"];
    XCTAssertEqualObjects(d[@"key"], @"value");
    XCTAssertNil(d[key]);
    for (int i=0; i<80; ++i) d[@(i)] = @(i*3);
    NSDictionary *snapshot = [d copy];
    XCTAssertFalse([snapshot isKindOfClass:NSMutableDictionary.class]);
    for (int i=0; i<80; i+=2) d[@(i)] = nil;
    for (int i=0; i<80; ++i) {
        if (i%2) XCTAssertEqualObjects(d[@(i)], @(i*3));
        else XCTAssertNil(d[@(i)]);
        XCTAssertEqualObjects(snapshot[@(i)], @(i*3));
    }
    XCTAssertEqual(d.count, 41ul);
    [d removeObjectsForKeys:@[@1, @3, @5, @"key"]];
    XCTAssertEqualObjects(d.allKeys.firstObject, @7);
    XCTAssertEqualObjects(d.allValues.lastObject, @(79*3));
    [d removeAllObjects];
    [d addEntriesFromDictionary:@{@"one": @1, @"two": @2}];
    __block int total = 0;
    [d enumerateKeysAndObjectsUsingBlock:^(id name,id obj,BOOL *stop) {
        (void)name;
        (void)stop;
        total += [obj intValue];
    }];
    XCTAssertEqual(total,3);
    NSMutableDictionary *m = [@{@"a": @1} mutableCopy];
    m[@"a"] = @2;
    [m setDictionary:d];
    XCTAssertEqualObjects(m,d);
    XCTAssertNil(m[@"a"]);
    m[@"two"] = nil;
    XCTAssertEqualObjects(d[@"two"],@2);
}
- (void)testLifetimes {
    NSMutableArray *a = [NSMutableArray new];
    NSMutableDictionary *d = [NSMutableDictionary new];
    __weak NSObject *weak;
    @autoreleasepool {
        NSObject *obj = [NSObject new];
        weak = obj;
        [a addObject:obj];
        d[@"k"] = obj;
        [a replaceObjectAtIndex:0 withObject:obj];
        d[@"k"] = obj;
    }
    XCTAssertNotNil(weak);
    [a removeAllObjects];
    @autoreleasepool { XCTAssertNotNil(weak); }
    [d removeObjectForKey:@"k"];
    XCTAssertNil(weak);
}
- (void)testDefaults {
    NSUserDefaults *a = [[NSUserDefaults alloc] initWithSuiteName:@"collection"];
    NSUserDefaults *b = [[NSUserDefaults alloc] initWithSuiteName:@"collection"];
    [a registerDefaults:@{@"port": @8080, @"quiet": @"yes", @"scale": @"1.25"}];
    XCTAssertTrue([b boolForKey:@"quiet"]);
    XCTAssertEqualWithAccuracy([b doubleForKey:@"scale"],1.25,0.0001);
    [b setInteger:7000 forKey:@"port"];
    [b setBool:NO forKey:@"quiet"];
    XCTAssertEqualObjects([a stringForKey:@"port"],@"7000");
    XCTAssertFalse([a boolForKey:@"quiet"]);
    NSDictionary *original = a.dictionaryRepresentation;
    [b removeObjectForKey:@"port"];
    XCTAssertEqual([a integerForKey:@"port"],8080l);
    XCTAssertEqualObjects(original[@"port"],@7000);
    XCTAssertNil([NSUserDefaults.standardUserDefaults objectForKey:@"port"]);
    NSMutableArray *items = [@[@"a",@"b"] mutableCopy];
    [a setObject:@{@"items":items} forKey:@"configuration"];
    [items removeAllObjects];
    XCTAssertEqualObjects([b dictionaryForKey:@"configuration"][@"items"],(@[@"a",@"b"]));
    [a setObject:nil forKey:@"configuration"];
    XCTAssertNil([b dictionaryForKey:@"configuration"]);
    XCTAssertThrows([a setObject:[NSObject new] forKey:@"bad"]);
}
- (void)testCFBridge {
    void *a = CFArrayCreateMutable(NULL,0,kCFTypeArrayCallBacks);
    CFArrayAppendValue(a,(__bridge Ref)@"original");
    Ref copy = CFArrayCreateCopy(NULL,a);
    CFArraySetValueAtIndex(a,0,(__bridge Ref)@"changed");
    CFArrayInsertValueAtIndex(a,1,(__bridge Ref)@"next");
    CFArrayExchangeValuesAtIndices(a,0,1);
    CFArrayAppendValue((void *)copy,(__bridge Ref)@"ignored");
    XCTAssertEqual(CFArrayGetCount(copy),1l);
    XCTAssertEqualObjects((__bridge NSArray *)copy,(@[@"original"]));
    XCTAssertEqualObjects((__bridge NSArray *)a,(@[@"next",@"changed"]));
    CFRelease(copy);
    CFRelease(a);
}
@end

// Small Objective-C API surface for SDK-free arm64 Simulator builds.
#ifndef BX_FOUNDATION_H
#define BX_FOUNDATION_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef bool BOOL;
typedef unsigned long NSUInteger;
typedef long NSInteger;
typedef unsigned long NSStringEncoding;
typedef uint16_t unichar;
typedef struct _NSRange { NSUInteger location, length; } NSRange;
static inline NSRange NSMakeRange(NSUInteger loc, NSUInteger len) { return (NSRange){loc,len}; }
static inline NSUInteger NSMaxRange(NSRange r) { return r.location+r.length; }
static inline BOOL NSEqualRanges(NSRange a, NSRange b) {
    return a.location==b.location && a.length==b.length;
}
enum : NSInteger { NSNotFound = __LONG_MAX__ };
typedef double NSTimeInterval;
typedef unsigned long NSPropertyListFormat;
typedef struct { unsigned long state; id __unsafe_unretained *itemsPtr; unsigned long *mutationsPtr, extra[5]; } NSFastEnumerationState;
#define YES ((BOOL)1)
#define NO ((BOOL)0)
#define nil ((id)0)
enum { NSUTF8StringEncoding = 4, NSPropertyListXMLFormat_v1_0 = 100, NSPropertyListBinaryFormat_v1_0 = 200 };
@class NSString, NSArray, NSDictionary, NSData, NSError, NSMethodSignature, NSURL;
@protocol NSCopying
- (id)copyWithZone:(void *)zone;
@end
@protocol NSMutableCopying
- (id)mutableCopyWithZone:(void *)zone;
@end
@protocol NSObject
- (BOOL)isEqual:(id)obj;
- (Class)class;
- (BOOL)isKindOfClass:(Class)cls;
- (BOOL)respondsToSelector:(SEL)selector;
- (BOOL)conformsToProtocol:(Protocol *)protocol;
- (NSString *)description;
@end

__attribute__((objc_root_class))
@interface NSObject <NSObject> { Class isa; }
+ (Class)class;
+ (instancetype)alloc;
+ (instancetype)new;
- (instancetype)init;
- (id)copy;
- (id)copyWithZone:(void *)zone;
- (id)mutableCopy;
- (Class)class;
- (BOOL)isEqual:(id)other;
- (BOOL)isKindOfClass:(Class)cls;
- (BOOL)respondsToSelector:(SEL)selector;
- (BOOL)conformsToProtocol:(Protocol *)protocol;
- (BOOL)isMemberOfClass:(Class)cls;
- (NSUInteger)retainCount;
- (instancetype)retain;
- (oneway void)release;
- (instancetype)autorelease;
- (void)dealloc;
- (NSString *)description;
@end

@interface NSObject (NSKeyValueCoding)
- (id)valueForKey:(NSString *)key;
- (id)valueForKeyPath:(NSString *)key;
- (id)valueForUndefinedKey:(NSString *)key;
+ (BOOL)accessInstanceVariablesDirectly;
- (NSMethodSignature *)methodSignatureForSelector:(SEL)sel;
@end
@interface NSString : NSObject <NSCopying, NSMutableCopying>
+ (instancetype)string;
+ (instancetype)stringWithString:(NSString *)text;
- (instancetype)initWithString:(NSString *)text;
- (instancetype)initWithData:(NSData *)data encoding:(NSStringEncoding)e;
- (instancetype)initWithUTF8String:(const char *)bytes;
- (BOOL)containsString:(NSString *)text;
- (BOOL)hasPrefix:(NSString *)text;
- (BOOL)hasSuffix:(NSString *)text;
- (NSString *)stringByAppendingString:(NSString *)text;
- (unichar)characterAtIndex:(NSUInteger)index;
- (NSRange)rangeOfComposedCharacterSequenceAtIndex:(NSUInteger)i;
- (NSRange)rangeOfString:(NSString *)text;
- (NSString *)substringWithRange:(NSRange)range;
- (NSString *)substringFromIndex:(NSUInteger)index;
- (NSString *)substringToIndex:(NSUInteger)index;
- (NSString *)stringByReplacingCharactersInRange:(NSRange)range withString:(NSString *)value;
+ (instancetype)stringWithUTF8String:(const char *)bytes;
+ (instancetype)stringWithFormat:(NSString *)format, ...;
+ (instancetype)stringWithContentsOfFile:(NSString *)path encoding:(NSStringEncoding)e error:(NSError **)err;
- (NSInteger)integerValue;
- (int)intValue;
- (long long)longLongValue;
- (double)doubleValue;
- (float)floatValue;
- (BOOL)boolValue;
- (const char *)UTF8String;
- (const char *)fileSystemRepresentation;
- (NSUInteger)length;
- (BOOL)isEqualToString:(NSString *)other;
- (NSData *)dataUsingEncoding:(NSStringEncoding)e;
- (NSArray *)componentsSeparatedByString:(NSString *)sep;
- (NSString *)stringByAppendingPathComponent:(NSString *)leaf;
@end
@interface NSMutableString : NSString { @public NSString *_content; }
+ (instancetype)string;
+ (instancetype)stringWithString:(NSString *)s;
- (void)appendString:(NSString *)s;
- (void)insertString:(NSString *)s atIndex:(NSUInteger)index;
- (void)deleteCharactersInRange:(NSRange)range;
- (void)replaceCharactersInRange:(NSRange)range withString:(NSString *)value;
- (void)appendFormat:(NSString *)format, ...;
- (void)setString:(NSString *)s;
@end
@interface NSNumber : NSObject
+ (instancetype)numberWithInteger:(NSInteger)v;
+ (instancetype)numberWithUnsignedInteger:(NSUInteger)v;
- (NSInteger)integerValue;
- (NSUInteger)unsignedIntegerValue;
+ (instancetype)numberWithBool:(BOOL)value;
+ (instancetype)numberWithInt:(int)value;
+ (instancetype)numberWithUnsignedInt:(unsigned)value;
+ (instancetype)numberWithLong:(long)value;
+ (instancetype)numberWithUnsignedLong:(unsigned long)value;
+ (instancetype)numberWithLongLong:(long long)value;
+ (instancetype)numberWithUnsignedLongLong:(unsigned long long)value;
+ (instancetype)numberWithDouble:(double)value;
+ (instancetype)numberWithFloat:(float)value;
- (int)intValue;
- (long long)longLongValue;
- (unsigned long long)unsignedLongLongValue;
- (NSString *)stringValue;
- (float)floatValue;
- (double)doubleValue;
- (BOOL)boolValue;
@end
typedef enum : NSInteger { NSOrderedAscending = -1, NSOrderedSame, NSOrderedDescending } NSComparisonResult;
extern const NSTimeInterval NSTimeIntervalSince1970;
@interface NSDate : NSObject
+ (instancetype)date;
+ (instancetype)now;
+ (instancetype)distantFuture;
+ (instancetype)distantPast;
+ (NSTimeInterval)timeIntervalSinceReferenceDate;
+ (instancetype)dateWithTimeIntervalSinceReferenceDate:(NSTimeInterval)seconds;
+ (instancetype)dateWithTimeIntervalSince1970:(NSTimeInterval)seconds;
+ (instancetype)dateWithTimeIntervalSinceNow:(NSTimeInterval)seconds;
+ (instancetype)dateWithTimeInterval:(NSTimeInterval)seconds sinceDate:(NSDate *)date;
- (instancetype)initWithTimeIntervalSinceReferenceDate:(NSTimeInterval)seconds;
- (instancetype)initWithTimeIntervalSince1970:(NSTimeInterval)seconds;
- (instancetype)initWithTimeIntervalSinceNow:(NSTimeInterval)seconds;
- (instancetype)initWithTimeInterval:(NSTimeInterval)seconds sinceDate:(NSDate *)date;
- (instancetype)dateByAddingTimeInterval:(NSTimeInterval)seconds;
- (NSTimeInterval)timeIntervalSinceReferenceDate;
- (NSTimeInterval)timeIntervalSince1970;
- (NSTimeInterval)timeIntervalSinceNow;
- (NSTimeInterval)timeIntervalSinceDate:(NSDate *)date;
- (NSComparisonResult)compare:(NSDate *)date;
- (BOOL)isEqualToDate:(NSDate *)date;
- (NSDate *)earlierDate:(NSDate *)date;
- (NSDate *)laterDate:(NSDate *)date;
@end

@interface NSTimer : NSObject
+ (NSTimer *)timerWithTimeInterval:(NSTimeInterval)seconds repeats:(BOOL)repeats block:(void (^)(NSTimer *))block;
+ (NSTimer *)scheduledTimerWithTimeInterval:(NSTimeInterval)seconds repeats:(BOOL)repeats block:(void (^)(NSTimer *))block;
+ (NSTimer *)timerWithTimeInterval:(NSTimeInterval)seconds target:(id)target selector:(SEL)selector
                          userInfo:(id)info repeats:(BOOL)repeats;
+ (NSTimer *)scheduledTimerWithTimeInterval:(NSTimeInterval)seconds target:(id)target selector:(SEL)selector
                                   userInfo:(id)info repeats:(BOOL)repeats;
- (instancetype)initWithFireDate:(NSDate *)date interval:(NSTimeInterval)seconds repeats:(BOOL)repeats
                           block:(void (^)(NSTimer *))block;
- (instancetype)initWithFireDate:(NSDate *)date interval:(NSTimeInterval)seconds target:(id)target
                        selector:(SEL)selector userInfo:(id)info repeats:(BOOL)repeats;
@property (readonly, getter=isValid) BOOL valid;
@property (readonly) NSTimeInterval timeInterval;
@property (readonly, strong) id userInfo;
@property (copy) NSDate *fireDate;
@property NSTimeInterval tolerance;
- (void)fire;
- (void)invalidate;
@end

typedef NSString *NSRunLoopMode;
extern NSRunLoopMode const NSDefaultRunLoopMode;
extern NSRunLoopMode const NSRunLoopCommonModes;
@interface NSRunLoop : NSObject
+ (NSRunLoop *)mainRunLoop;
+ (NSRunLoop *)currentRunLoop;
@property (readonly, copy) NSRunLoopMode currentMode;
- (void)addTimer:(NSTimer *)timer forMode:(NSRunLoopMode)mode;
- (void)performBlock:(void (^)(void))block;
- (NSDate *)limitDateForMode:(NSRunLoopMode)mode;
- (BOOL)runMode:(NSRunLoopMode)mode beforeDate:(NSDate *)limit;
- (void)runUntilDate:(NSDate *)date;
- (void)run;
@end
typedef NSUInteger NSDataWritingOptions;
enum { NSDataWritingAtomic = 1, NSDataWritingWithoutOverwriting = 2,
       NSDataWritingFileProtectionNone = 1u << 28,
       NSDataWritingFileProtectionComplete = 2u << 28,
       NSDataWritingFileProtectionCompleteUnlessOpen = 3u << 28,
       NSDataWritingFileProtectionCompleteUntilFirstUserAuthentication = 4u << 28 };
@interface NSData : NSObject
- (BOOL)writeToFile:(NSString *)path atomically:(BOOL)atomic;
- (BOOL)writeToURL:(NSURL *)url options:(NSUInteger)options error:(NSError **)err;
+ (instancetype)dataWithContentsOfURL:(NSURL *)url;
- (NSString *)base64EncodedStringWithOptions:(NSUInteger)options;
+ (instancetype)dataWithBytes:(const void *)bytes length:(NSUInteger)length;
+ (instancetype)dataWithContentsOfFile:(NSString *)path;
- (const void *)bytes;
- (NSUInteger)length;
- (BOOL)writeToFile:(NSString *)path options:(NSUInteger)options error:(NSError **)error;
@end
@interface NSArray : NSObject <NSCopying, NSMutableCopying>
+ (instancetype)array;
+ (instancetype)arrayWithObject:(id)obj;
+ (instancetype)arrayWithArray:(NSArray *)array;
+ (instancetype)arrayWithObjects:(id)first, ...;
- (instancetype)initWithArray:(NSArray *)array;
- (id)firstObject;
- (id)lastObject;
- (BOOL)containsObject:(id)obj;
- (NSUInteger)indexOfObject:(id)obj;
- (NSUInteger)indexOfObjectIdenticalTo:(id)obj;
- (NSArray *)arrayByAddingObject:(id)obj;
- (NSArray *)arrayByAddingObjectsFromArray:(NSArray *)other;
- (NSArray *)subarrayWithRange:(NSRange)range;
- (BOOL)isEqualToArray:(NSArray *)other;
- (NSString *)componentsJoinedByString:(NSString *)separator;
- (void)enumerateObjectsUsingBlock:(void (^)(id, NSUInteger, BOOL *))block;
+ (instancetype)arrayWithObjects:(const id *)items count:(NSUInteger)n;
- (NSUInteger)count;
- (id)objectAtIndex:(NSUInteger)i;
- (id)objectAtIndexedSubscript:(NSUInteger)i;
- (NSUInteger)countByEnumeratingWithState:(NSFastEnumerationState *)state objects:(id *)items count:(NSUInteger)count;
@end
@interface NSMutableArray : NSArray
+ (instancetype)arrayWithCapacity:(NSUInteger)n;
- (instancetype)initWithCapacity:(NSUInteger)n;
- (void)insertObject:(id)obj atIndex:(NSUInteger)i;
- (void)replaceObjectAtIndex:(NSUInteger)i withObject:(id)obj;
- (void)setObject:(id)obj atIndexedSubscript:(NSUInteger)i;
- (void)exchangeObjectAtIndex:(NSUInteger)i withObjectAtIndex:(NSUInteger)j;
- (void)addObjectsFromArray:(NSArray *)array;
- (void)setArray:(NSArray *)array;
- (void)removeLastObject;
- (void)removeObject:(id)obj;
- (void)removeObjectsInRange:(NSRange)range;
- (void)addObject:(id)obj;
- (void)removeObjectAtIndex:(NSUInteger)i;
- (void)removeObjectIdenticalTo:(id)obj;
- (void)removeAllObjects;
@end
@interface NSDictionary : NSObject <NSCopying, NSMutableCopying>
+ (instancetype)dictionaryWithDictionary:(NSDictionary *)dict;
- (instancetype)initWithDictionary:(NSDictionary *)dict;
- (NSArray *)allValues;
- (BOOL)isEqualToDictionary:(NSDictionary *)other;
- (void)enumerateKeysAndObjectsUsingBlock:(void (^)(id, id, BOOL *))block;
+ (instancetype)dictionaryWithObject:(id)value forKey:(id)key;
- (NSArray *)allKeys;
- (NSUInteger)countByEnumeratingWithState:(NSFastEnumerationState *)state objects:(id *)items count:(NSUInteger)n;
+ (instancetype)dictionary;
+ (instancetype)dictionaryWithObjects:(const id *)objects forKeys:(const id *)keys count:(NSUInteger)n;
- (NSUInteger)count;
- (id)objectForKey:(id)key;
- (id)objectForKeyedSubscript:(id)key;
@end
@interface NSMutableDictionary : NSDictionary
+ (instancetype)dictionaryWithCapacity:(NSUInteger)n;
- (instancetype)initWithCapacity:(NSUInteger)n;
- (void)addEntriesFromDictionary:(NSDictionary *)other;
- (void)setDictionary:(NSDictionary *)other;
- (void)removeObjectForKey:(id)key;
- (void)removeAllObjects;
- (void)removeObjectsForKeys:(NSArray *)keys;
- (void)setObject:(id)obj forKey:(id)key;
- (void)setObject:(id)obj forKeyedSubscript:(id)key;
@end
@interface NSNull : NSObject
+ (instancetype)null;
@end
@interface NSSet : NSObject { @protected NSArray *_items; }
+ (instancetype)set;
+ (instancetype)setWithArray:(NSArray *)array;
+ (instancetype)setWithObject:(id)obj;
- (NSUInteger)count;
- (BOOL)containsObject:(id)object;
- (NSArray *)allObjects;
- (NSUInteger)countByEnumeratingWithState:(NSFastEnumerationState *)state objects:(id *)items count:(NSUInteger)n;
@end
@interface NSOrderedSet : NSSet
+ (instancetype)orderedSetWithArray:(NSArray *)array;
- (id)objectAtIndex:(NSUInteger)i;
- (NSArray *)array;
@end
@interface NSURL : NSObject { NSString *_absolute, *_path; }
+ (instancetype)URLWithString:(NSString *)s;
+ (instancetype)fileURLWithPath:(NSString *)s;
- (BOOL)isFileURL;
- (NSString *)path;
- (NSString *)absoluteString;
@end
@interface NSUUID : NSObject { unsigned char _bytes[16]; }
+ (instancetype)UUID;
- (instancetype)initWithUUIDString:(NSString *)text;
- (instancetype)initWithUUIDBytes:(const unsigned char *)bytes;
- (void)getUUIDBytes:(unsigned char *)bytes;
- (NSString *)UUIDString;
@end
@interface NSMethodSignature : NSObject { char *_types, **_args; NSUInteger _count, _length; }
+ (instancetype)signatureWithObjCTypes:(const char *)types;
- (const char *)methodReturnType;
- (const char *)getArgumentTypeAtIndex:(NSUInteger)index;
- (NSUInteger)numberOfArguments;
- (NSUInteger)frameLength;
@end
@interface NSProxy : NSObject
+ (BOOL)instancesRespondToSelector:(SEL)sel;
@end
extern NSString *const NSCocoaErrorDomain;
extern NSString *const NSPOSIXErrorDomain;
extern NSString *const NSLocalizedDescriptionKey;
@interface NSError : NSObject { NSString *_domain; NSInteger _code; NSDictionary *_info; }
+ (instancetype)errorWithDomain:(NSString *)domain code:(NSInteger)code userInfo:(NSDictionary *)info;
- (NSString *)domain;
- (NSInteger)code;
- (NSDictionary *)userInfo;
- (NSString *)localizedDescription;
@end
typedef NSUInteger NSJSONReadingOptions;
typedef NSUInteger NSJSONWritingOptions;
enum { NSJSONReadingMutableContainers = 1, NSJSONReadingMutableLeaves = 2, NSJSONReadingFragmentsAllowed = 4,
       NSJSONWritingPrettyPrinted = 1, NSJSONWritingSortedKeys = 2, NSJSONWritingFragmentsAllowed = 4,
       NSJSONWritingWithoutEscapingSlashes = 8 };
@interface NSJSONSerialization : NSObject
+ (BOOL)isValidJSONObject:(id)obj;
+ (NSData *)dataWithJSONObject:(id)obj options:(NSJSONWritingOptions)options error:(NSError **)err;
+ (id)JSONObjectWithData:(NSData *)data options:(NSJSONReadingOptions)options error:(NSError **)err;
@end
@interface NSKeyedArchiver : NSObject
+ (NSData *)archivedDataWithRootObject:(id)obj;
+ (NSData *)archivedDataWithRootObject:(id)obj requiringSecureCoding:(BOOL)secure error:(NSError **)err;
@end
@interface NSKeyedUnarchiver : NSObject
+ (id)unarchiveObjectWithData:(NSData *)data;
+ (id)unarchivedObjectOfClass:(Class)cls fromData:(NSData *)data error:(NSError **)err;
+ (id)unarchivedObjectOfClasses:(NSSet *)classes fromData:(NSData *)data error:(NSError **)err;
@end
@interface NSPropertyListSerialization : NSObject
+ (NSData *)dataWithPropertyList:(id)plist format:(NSPropertyListFormat)format options:(NSUInteger)o error:(NSError **)err;
+ (id)propertyListWithData:(NSData *)data options:(NSUInteger)o format:(NSPropertyListFormat *)format error:(NSError **)err;
@end

@interface NSThread : NSObject { void (^_action)(void); _Atomic(unsigned) _state; }
+ (BOOL)isMainThread;
+ (void)sleepForTimeInterval:(NSTimeInterval)seconds;
+ (void)sleepUntilDate:(NSDate *)date;
+ (void)detachNewThreadWithBlock:(void (^)(void))block;
- (instancetype)initWithBlock:(void (^)(void))block;
- (void)start;
- (void)main;
- (BOOL)isExecuting;
- (BOOL)isFinished;
+ (void)exit __attribute__((noreturn));
@end
__attribute__((objc_exception))
@interface NSException : NSObject { NSString *_name, *_reason; NSDictionary *_userInfo; }
+ (void)raise:(NSString *)name format:(NSString *)format, ...;
+ (instancetype)exceptionWithName:(NSString *)name reason:(NSString *)reason userInfo:(NSDictionary *)info;
- (NSString *)name;
- (NSString *)reason;
- (NSDictionary *)userInfo;
- (void)raise;
@end
@interface NSBundle : NSObject { NSString *_path; NSDictionary *_info; }
+ (instancetype)mainBundle;
+ (instancetype)bundleForClass:(Class)cls;
- (NSString *)bundlePath;
- (NSURL *)bundleURL;
- (NSDictionary *)infoDictionary;
- (id)objectForInfoDictionaryKey:(NSString *)key;
- (NSString *)bundleIdentifier;
- (NSString *)executablePath;
- (NSURL *)executableURL;
- (NSString *)resourcePath;
- (NSURL *)resourceURL;
- (NSString *)pathForResource:(NSString *)name ofType:(NSString *)ext;
- (NSString *)pathForResource:(NSString *)name ofType:(NSString *)ext inDirectory:(NSString *)subdir;
- (NSURL *)URLForResource:(NSString *)name withExtension:(NSString *)ext;
- (NSURL *)URLForResource:(NSString *)name withExtension:(NSString *)ext subdirectory:(NSString *)subdir;
- (NSString *)localizedStringForKey:(NSString *)key value:(NSString *)value table:(NSString *)table;
@end
#define NSLocalizedString(key, comment) [[NSBundle mainBundle] localizedStringForKey:(key) value:@"" table:nil]
@interface NSUserDefaults : NSObject { NSMutableDictionary *_values, *_fallback; }
+ (instancetype)standardUserDefaults;
- (instancetype)initWithSuiteName:(NSString *)name;
- (void)registerDefaults:(NSDictionary *)defaults;
- (BOOL)synchronize;
- (void)removeObjectForKey:(NSString *)key;
- (void)setInteger:(NSInteger)value forKey:(NSString *)key;
- (void)setBool:(BOOL)value forKey:(NSString *)key;
- (void)setFloat:(float)value forKey:(NSString *)key;
- (void)setDouble:(double)value forKey:(NSString *)key;
- (NSInteger)integerForKey:(NSString *)key;
- (BOOL)boolForKey:(NSString *)key;
- (float)floatForKey:(NSString *)key;
- (double)doubleForKey:(NSString *)key;
- (NSString *)stringForKey:(NSString *)key;
- (NSArray *)arrayForKey:(NSString *)key;
- (NSArray *)stringArrayForKey:(NSString *)key;
- (NSData *)dataForKey:(NSString *)key;
- (NSDictionary *)dictionaryForKey:(NSString *)key;
- (NSDictionary *)dictionaryRepresentation;
- (void)setObject:(id)value forKey:(NSString *)key;
- (id)objectForKey:(NSString *)key;
@end
@interface NSFileManager : NSObject
+ (instancetype)defaultManager;
- (BOOL)fileExistsAtPath:(NSString *)path;
- (BOOL)fileExistsAtPath:(NSString *)path isDirectory:(BOOL *)directory;
- (NSDictionary *)attributesOfItemAtPath:(NSString *)path error:(NSError **)error;
- (BOOL)createDirectoryAtPath:(NSString *)path withIntermediateDirectories:(BOOL)parents
                   attributes:(NSDictionary *)attrs error:(NSError **)error;
- (NSArray *)contentsOfDirectoryAtPath:(NSString *)path error:(NSError **)error;
- (BOOL)createFileAtPath:(NSString *)path contents:(NSData *)data attributes:(NSDictionary *)attrs;
- (BOOL)removeItemAtPath:(NSString *)path error:(NSError **)error;
@end
extern NSString *const NSFileProtectionKey;
extern NSString *const NSFileProtectionNone;
extern NSString *const NSFileProtectionComplete;
extern NSString *const NSFileProtectionCompleteUnlessOpen;
extern NSString *const NSFileProtectionCompleteUntilFirstUserAuthentication;
extern NSString *const NSFileSize;
extern NSString *const NSFileType;
extern NSString *const NSFileTypeDirectory;
extern NSString *const NSFileTypeRegular;
extern NSString *const NSFilePosixPermissions;
extern NSString *NSHomeDirectory(void);
extern NSString *NSTemporaryDirectory(void);
extern NSString *NSStringFromClass(Class);
extern NSString *NSStringFromSelector(SEL);
extern Class NSClassFromString(NSString *);
extern SEL NSSelectorFromString(NSString *);
extern void NSLog(NSString *, ...);
#endif

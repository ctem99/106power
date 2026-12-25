/* The Extensions list of System Profiler for Mac OS X 10.5.8 on the 64-bit kernel: it takes the place of the program in
 * SPExtensionsReporter.spreporter, whose columns and titles it keeps. Apple's goes through the extensions on the disk and lists
 * those the kernel has loaded in the version the disk has. This kernel comes with extensions of its own, which the disk has in
 * another version or not at all, so the list is made of what the kernel says is loaded, and the disk adds where an extension
 * lies, its date and what a check of it finds when it has that extension in the loaded version. */
#import <Foundation/Foundation.h>
#include <IOKit/kext/OSKext.h>
#include <System/libkern/OSKextLibPrivate.h>

@interface SPReporter : NSObject        /* SPSupport.framework's */
{
    NSBundle *_bundle;
}
- (id)updateDictionary:(NSDictionary *)request;
@end

@interface SPExtensionsReporter : SPReporter
@end

static NSString *pathOf(OSKextRef kext) { return [[(NSURL *)OSKextGetURL(kext) absoluteURL] path]; }

static NSString *nameAt(NSString *path)
{
    return [[[NSFileManager defaultManager] displayNameAtPath:path] stringByDeletingPathExtension];
}

/* The extension on the disk that is the loaded one: at the place the kernel names, else by its identifier and version. */
static OSKextRef onDisk(NSDictionary *loaded)
{
    CFStringRef identifier = (CFStringRef)[loaded objectForKey:(id)kCFBundleIdentifierKey];
    OSKextVersion version = OSKextParseVersionCFString((CFStringRef)[loaded objectForKey:(id)kCFBundleVersionKey]);
    NSString *path = [loaded objectForKey:@kOSBundlePathKey];
    OSKextRef kext = path ? OSKextCreate(NULL, (CFURLRef)[NSURL fileURLWithPath:path isDirectory:YES]) : NULL;

    if (kext) {
        [(id)kext autorelease];
        if (OSKextGetIdentifier(kext) && CFEqual(OSKextGetIdentifier(kext), identifier) && OSKextGetVersion(kext) == version)
            return kext;
    }
    return OSKextGetKextWithIdentifierAndVersion(identifier, version);
}

static void addCheck(NSMutableDictionary *item, NSString *key, OSKextRef kext, Boolean good, OSKextDiagnosticsFlags what)
{
    NSDictionary *errors;

    [item setObject:good ? @"spext_yes" : @"spext_no" forKey:key];
    if (good) return;
    errors = [(id)OSKextCopyDiagnostics(kext, what) autorelease];
    if ([errors count]) [item setObject:errors forKey:[key stringByAppendingString:@"_errors"]];
}

static NSDictionary *describe(NSDictionary *loaded)
{
    NSString *identifier = [loaded objectForKey:(id)kCFBundleIdentifierKey], *version = [loaded objectForKey:(id)kCFBundleVersionKey];
    unsigned long long address = [[loaded objectForKey:@kOSBundleLoadAddressKey] unsignedLongLongValue];
    NSMutableDictionary *item = [NSMutableDictionary dictionary];
    OSKextRef kext, namesake;
    NSString *path, *info, *shown;
    id date;

    if (!identifier || !version) return nil;
    namesake = OSKextGetKextWithIdentifier((CFStringRef)identifier);     /* of any version: it has the name the user knows */
    [item setObject:namesake ? nameAt(pathOf(namesake)) : [[identifier componentsSeparatedByString:@"."] lastObject] forKey:@"_name"];
    [item setObject:version forKey:@"version"];
    [item setObject:version forKey:@"spext_version"];
    [item setObject:[NSString stringWithFormat:@"0x%llx", address] forKey:@"spext_loaded"];
    /* the kernel loads none whose dependencies it has not found */
    [item setObject:@"spext_satisfied" forKey:@"spext_hasAllDependencies"];
    if (!(kext = onDisk(loaded))) return item;

    path = pathOf(kext);
    date = [[[NSFileManager defaultManager] fileAttributesAtPath:path traverseLink:YES] objectForKey:NSFileModificationDate];
    info = (NSString *)OSKextGetValueForInfoDictionaryKey(kext, CFSTR("CFBundleGetInfoString"));
    shown = (NSString *)OSKextGetValueForInfoDictionaryKey(kext, CFSTR("CFBundleShortVersionString"));
    [item setObject:nameAt(path) forKey:@"_name"];
    [item setObject:path forKey:@"spext_path"];
    if (date) [item setObject:date forKey:@"spext_lastModified"];
    if (info) [item setObject:info forKey:@"spext_info"];
    if (shown) [item setObject:shown forKey:@"version"];
    addCheck(item, @"spext_valid", kext, OSKextValidate(kext), kOSKextDiagnosticsFlagValidation);
    addCheck(item, @"spext_authentic", kext, OSKextAuthenticate(kext), kOSKextDiagnosticsFlagAuthentication);
    [item setObject:@"spext_integrity_unknown" forKey:@"spext_hasIntegrity"];
    return item;
}

@implementation SPExtensionsReporter

- (id)updateDictionary:(NSDictionary *)request
{
    NSMutableDictionary *report = [super updateDictionary:request];
    NSArray *folders = [NSArray arrayWithObjects:[NSURL fileURLWithPath:@"/System/Library/Extensions" isDirectory:YES],
        [NSURL fileURLWithPath:@"/System/Library/Filesystems/AppleShare" isDirectory:YES], nil];
    NSSortDescriptor *byName = [[[NSSortDescriptor alloc] initWithKey:@"_name" ascending:YES selector:@selector(caseInsensitiveCompare:)] autorelease];
    NSMutableArray *items = [NSMutableArray array];
    NSArray *disk;
    NSEnumerator *all;
    NSDictionary *loaded, *item;

    OSKextSetLogFilter(kOSKextLogSilentFilter, false);
    disk = (NSArray *)OSKextCreateKextsFromURLs(NULL, (CFArrayRef)folders);
    all = [[(id)OSKextCreateLoadedKextInfo(NULL) autorelease] objectEnumerator];
    while ((loaded = [all nextObject]))
        if ((item = describe(loaded))) [items addObject:item];
    [items sortUsingDescriptors:[NSArray arrayWithObject:byName]];
    [[report objectForKey:@"_items"] addObjectsFromArray:items];
    [disk release];
    return report;
}

@end

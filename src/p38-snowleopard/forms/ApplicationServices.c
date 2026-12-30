/* What programs of Mac OS X 10.4 and 10.5 ask of ApplicationServices, or of Carbon, which hands it on, and 10.6 no longer has. The library with these names takes the place of
   Apple's and hands on everything Apple's has (build.sh).

   Login items: in 10.5 HIServices kept them as an array of dictionaries on top of the shared file lists of LaunchServices, which 10.6
   still has. The keys and the notification, its spelling included, are those programs of 10.5 use.
   Drags: the flavors of a drag stand on its pasteboard, which 10.6 gives out.
   Docklings: small tiles of 10.0, which no part of 10.6 serves. */
#include <dlfcn.h>
#include <string.h>
#include <Carbon/Carbon.h>

#define HIDE CFSTR("com.apple.loginitem.HideOnLaunch")
#define CHANGED CFSTR("com.apple.loginItemsListDidChnage")

static LSSharedFileListRef items(void) {
  static LSSharedFileListRef list;
  if (!list) list = LSSharedFileListCreate(NULL, kLSSharedFileListSessionLoginItems, NULL);
  return list;
}

static CFDictionaryRef entry(LSSharedFileListItemRef item) {
  CFMutableDictionaryRef d = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  CFURLRef url = NULL;
  CFTypeRef hide;
  FSRef file;
  UInt8 path[PATH_MAX];
  AliasHandle alias;
  if (!d) return NULL;
  if (LSSharedFileListItemResolve(item, kLSSharedFileListNoUserInteraction | kLSSharedFileListDoNotMountVolumes, &url, &file) == noErr) {
    if (url) {
      CFDictionaryAddValue(d, CFSTR("URL"), url);
      CFRelease(url);
    }
    if (FSRefMakePath(&file, path, sizeof path) == noErr) {
      CFStringRef s = CFStringCreateWithCString(NULL, (const char *)path, kCFStringEncodingUTF8);
      if (s) {
        CFDictionaryAddValue(d, CFSTR("Path"), s);
        CFRelease(s);
      }
    }
    if (FSNewAlias(NULL, &file, &alias) == noErr && alias) {
      CFDataRef data = CFDataCreate(NULL, (const UInt8 *)*alias, GetAliasSize(alias));
      if (data) {
        CFDictionaryAddValue(d, CFSTR("AliasData"), data);
        CFRelease(data);
      }
      DisposeHandle((Handle)alias);
    }
  }
  hide = LSSharedFileListItemCopyProperty(item, HIDE);
  if (hide) {
    CFDictionaryAddValue(d, CFSTR("Hide"), hide);
    CFRelease(hide);
  }
  CFDictionaryAddValue(d, CFSTR("Managed"), kCFBooleanFalse);
  return d;
}

/* the file an entry stands for, by its alias or its path */
static OSStatus file_of(CFDictionaryRef d, FSRef *file) {
  CFTypeRef data = CFDictionaryGetValue(d, CFSTR("AliasData")), path = CFDictionaryGetValue(d, CFSTR("Path"));
  char name[PATH_MAX];
  if (data && CFGetTypeID(data) == CFDataGetTypeID()) {
    AliasHandle alias = NULL;
    Boolean changed;
    OSStatus e = PtrToHand(CFDataGetBytePtr(data), (Handle *)&alias, CFDataGetLength(data));
    if (e == noErr) {
      e = FSResolveAliasWithMountFlags(NULL, alias, file, &changed, kResolveAliasFileNoUI);
      DisposeHandle((Handle)alias);
      if (e == noErr) return noErr;
    }
  }
  if (path && CFGetTypeID(path) == CFStringGetTypeID() && CFStringGetFileSystemRepresentation(path, name, sizeof name))
    return FSPathMakeRef((const UInt8 *)name, file, NULL);
  return paramErr;
}

static void changed(void) {
  CFNotificationCenterPostNotification(CFNotificationCenterGetDistributedCenter(), CHANGED, NULL, NULL, true);
}

CFArrayRef _LICopyLoginItemsList(void) {
  CFMutableArrayRef all = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
  UInt32 seed;
  CFArrayRef now = items() ? LSSharedFileListCopySnapshot(items(), &seed) : NULL;
  CFIndex i;
  for (i = 0; all && now && i < CFArrayGetCount(now); i++) {
    CFDictionaryRef d = entry((LSSharedFileListItemRef)CFArrayGetValueAtIndex(now, i));
    if (d) {
      CFArrayAppendValue(all, d);
      CFRelease(d);
    }
  }
  if (now) CFRelease(now);
  return all;
}

OSStatus _LIAddLoginItem(CFDictionaryRef d) {
  FSRef file;
  OSStatus e = file_of(d, &file);
  if (e == noErr) {
    LSSharedFileListItemRef item = LSSharedFileListInsertItemFSRef(items(), kLSSharedFileListItemLast, NULL, NULL, &file, NULL, NULL);
    if (item) CFRelease(item);
    changed();
  }
  return e;
}

OSStatus _LIRemoveLoginItem(CFDictionaryRef d) {
  FSRef file, one;
  UInt32 seed;
  CFArrayRef now;
  CFIndex i;
  OSStatus e = file_of(d, &file);
  if (e != noErr || !(now = LSSharedFileListCopySnapshot(items(), &seed))) return e;
  for (i = 0; i < CFArrayGetCount(now); i++) {
    LSSharedFileListItemRef item = (LSSharedFileListItemRef)CFArrayGetValueAtIndex(now, i);
    CFURLRef url = NULL;
    if (LSSharedFileListItemResolve(item, kLSSharedFileListNoUserInteraction | kLSSharedFileListDoNotMountVolumes, &url, &one) == noErr) {
      if (url) CFRelease(url);
      if (FSCompareFSRefs(&file, &one) == noErr) LSSharedFileListItemRemove(items(), item);
    }
  }
  CFRelease(now);
  changed();
  return noErr;
}

Boolean _LICanModifyLoginItemsList(void) {
  Boolean known, may = CFPreferencesGetAppBooleanValue(CFSTR("LoginUserMayAddItems"), CFSTR("loginwindow"), &known);
  return !known || may;
}

/* a drag's pasteboard: HIServices, not in a header */
typedef struct OpaqueCoreDrag *CoreDragRef;
extern OSStatus CoreDragGetPasteboardRef(CoreDragRef drag, PasteboardRef *board);

OSStatus CoreDragCountItems(CoreDragRef drag, UInt16 *count) {
  PasteboardRef board;
  ItemCount n;
  OSStatus e = CoreDragGetPasteboardRef(drag, &board);
  if (e == noErr) e = count ? PasteboardGetItemCount(board, &n) : paramErr;
  if (e == noErr) *count = n;
  return e;
}

OSStatus CoreDragAddItemFlavor(CoreDragRef drag, PasteboardItemID item, CFStringRef type, CFDataRef data, PasteboardFlavorFlags flags) {
  PasteboardRef board;
  OSStatus e = CoreDragGetPasteboardRef(drag, &board);
  return e == noErr ? PasteboardPutItemFlavor(board, item, type, data, flags) : e;
}

OSStatus CoreDragGetItemFlavorFlags(CoreDragRef drag, PasteboardItemID item, CFStringRef type, PasteboardFlavorFlags *flags) {
  PasteboardRef board;
  OSStatus e = CoreDragGetPasteboardRef(drag, &board);
  return e == noErr ? PasteboardGetItemFlavorFlags(board, item, type, flags) : e;
}

/* The Toolbox: the width of a text in a theme font, in whole points. HIToolbox stands above this library and is found when it is asked. */
OSStatus GetThemeTextLength(CFStringRef text, UInt16 font, UInt32 state, SInt16 *length) {
  static OSStatus (*dimensions)(CFTypeRef, CGFloat, HIThemeTextInfo *, CGFloat *, CGFloat *, CGFloat *);
  HIThemeTextInfo info;
  CGFloat width;
  OSStatus e;
  if (!text || !length) return paramErr;
  if (!dimensions) dimensions = dlsym(RTLD_DEFAULT, "HIThemeGetTextDimensions");
  if (!dimensions) return unimpErr;
  memset(&info, 0, sizeof info);
  info.version = kHIThemeTextInfoVersionZero;
  info.state = state;
  info.fontID = font;
  e = dimensions(text, 0, &info, &width, NULL, NULL);
  if (e == noErr) *length = width;
  return e;
}

OSStatus SetWindowHasRoundedCorners(void *window, Boolean rounded) { return noErr; }

OSStatus CoreDockRegisterDocklingServer(void *server, void *context) { return unimpErr; }
OSStatus CoreDockRegisterDocklingUIServer(void *server, void *context) { return unimpErr; }
OSStatus CoreDockRegisterDocklingServerClient(void *client, void *context) { return unimpErr; }
OSStatus CoreDockUnregisterDocklingServerClient(void *client) { return unimpErr; }
OSStatus CoreDocklingLoadDockling(void *dockling) { return unimpErr; }
OSStatus CoreDocklingUnloadDockling(void *dockling) { return unimpErr; }
OSStatus CoreDocklingToggle(void *dockling) { return unimpErr; }
OSStatus CoreDocklingGetMenu(void *dockling, void *menu) { return unimpErr; }
OSStatus CoreDocklingDoMenuCommand(void *dockling, UInt32 command) { return unimpErr; }
OSStatus CoreDocklingSetLabel(void *dockling, CFStringRef label) { return unimpErr; }

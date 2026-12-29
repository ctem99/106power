// software_render: QuartzCore's software renderer driven as SkyLight's software compositor drives it, in this process alone and
// with a layer tree of its own (two colours and a backdrop layer with a filter over them). The calls and their order are those
// of ca_prepare_begin_window_update, layer_tile_traverse and _CGLayerKitFetch. Each case runs in a process of its own, so an
// assertion of QuartzCore's shows as its signal. Nothing of the system is changed.
// clang -fobjc-arc -framework Foundation -framework QuartzCore -framework CoreVideo -framework CoreGraphics [-arch x86_64]
#import <Foundation/Foundation.h>
#import <QuartzCore/QuartzCore.h>
#import <CoreVideo/CoreVideo.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

@interface CAContext : NSObject
+ (instancetype)localContext;
@property uint32_t contextId;
@property(retain) CALayer *layer;
@end
@interface CAFilter : NSObject
+ (instancetype)filterWithType:(NSString *)t;
+ (NSArray *)filterTypes;
@end

extern char **environ;
extern const void *kCARenderSoftwareCallbacksRef;
void *CARenderContextById(uint32_t);
void *CARenderUpdateBegin(void *, size_t, double, const CVTimeStamp *, uint32_t, const CGRect *);
void CARenderUpdateSetWillClipBackdrops(void *, bool);
void CARenderUpdateAddContext2(void *, void *);
void CARenderUpdateAddedAllContexts(void *);
void CARenderUpdateClipBackdropInvalidations(void *, void *);
uint32_t CARenderUpdateGetWindowServerAwareBackdropCount(void *);
void CARenderUpdateFinish(void *);
void *CARenderOGLNew(const void *, void *, uint32_t);
void CARenderOGLSetUpdateRect(void *, const CGRect *);
void CARenderOGLSetFeatureFlags(void *, uint32_t);
void CARenderSoftwareSetDestination(void *, void *, long, unsigned long, void *, long, int, int, int, int);
void CARenderOGLRender(void *, void *);

enum { N = 128, AWARE = 1, WILL_CLIP = 2, ADDED = 4, CLIP = 8 };

static void one(NSString *filter, int k) {
    CAContext *c = [CAContext localContext];
    CALayer *root = [CALayer layer], *half = [CALayer layer], *back = [NSClassFromString(@"CABackdropLayer") layer];
    root.frame = CGRectMake(0, 0, N, N);
    root.backgroundColor = CGColorCreateGenericRGB(1, .5, 0, 1);
    half.frame = CGRectMake(0, 0, N / 2, N);
    half.backgroundColor = CGColorCreateGenericRGB(0, 0, 1, 1);
    back.frame = CGRectMake(16, 16, N - 32, N - 32);
    CAFilter *f = [CAFilter filterWithType:filter];
    if ([filter isEqual:@"gaussianBlur"]) [f setValue:@6 forKey:@"inputRadius"];
    back.filters = @[f];
    [back setValue:@((k & AWARE) != 0) forKey:@"windowServerAware"];
    [root addSublayer:half];
    [root addSublayer:back];
    c.layer = root;
    [CATransaction flush];
    CVTimeStamp ts = {0};
    CGRect r = CGRectMake(0, 0, N, N);
    void *mem = malloc(1 << 20);
    uint32_t *pixels = calloc(N * N, 4);
    void *u = CARenderUpdateBegin(mem, 1 << 20, CACurrentMediaTime(), &ts, 0, &r);
    if (k & WILL_CLIP) CARenderUpdateSetWillClipBackdrops(u, true);
    CARenderUpdateAddContext2(u, CARenderContextById(c.contextId));
    if (k & ADDED) CARenderUpdateAddedAllContexts(u);
    if (k & CLIP) CARenderUpdateClipBackdropInvalidations(u, NULL);
    printf("counted %u; ", CARenderUpdateGetWindowServerAwareBackdropCount(u));
    fflush(stdout);
    void *g = CARenderOGLNew(kCARenderSoftwareCallbacksRef, NULL, 0);
    CARenderOGLSetUpdateRect(g, &r);
    CARenderOGLSetFeatureFlags(g, 0x80);
    CARenderSoftwareSetDestination(g, pixels, N * 4, 32, NULL, 0, 0, 0, N, N);
    CARenderOGLRender(g, u);
    CARenderUpdateFinish(u);
    printf("half %08x, root %08x, under the backdrop %08x %08x", pixels[2 * N + 20], pixels[2 * N + 100], pixels[64 * N + 40],
           pixels[64 * N + 66]);
}

// An ended child says by which signal, and leaves no crash report.
static void ended(int s) {
    _exit(100 + s);
}

static int run(const char *me, const char *filter, int k, bool quiet) {
    char a[8];
    snprintf(a, sizeof a, "%d", k);
    char *argv[] = {(char *)me, (char *)filter, a, NULL};
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    if (quiet) for (int i = 1; i < 3; i++) posix_spawn_file_actions_addopen(&fa, i, "/dev/null", 1, 0);
    pid_t p;
    int s = -1;
    fflush(stdout);
    if (!posix_spawn(&p, me, &fa, NULL, argv, environ)) waitpid(p, &s, 0);
    return WIFSIGNALED(s) ? WTERMSIG(s) : WEXITSTATUS(s) > 100 ? WEXITSTATUS(s) - 100 : 0;
}

int main(int argc, char **argv) {
    if (argc > 2) {
        for (int i = 1; i < 16; i++) signal(i, ended);
        one(@(argv[1]), atoi(argv[2]));
        fflush(stdout);
        _exit(0);
    }
    for (int k = 0; k < 16; k++) {
        printf("aware %d, WillClip %d, AddedAllContexts %d, Clip %d: ", !!(k & AWARE), !!(k & WILL_CLIP), !!(k & ADDED), !!(k & CLIP));
        int s = run(argv[0], "gaussianBlur", k, false);
        printf(s ? "signal %d\n" : "\n", s);
    }
    int n = 0, bad = 0;
    for (NSString *f in [CAFilter filterTypes]) {
        n++;
        int s = run(argv[0], f.UTF8String, AWARE | ADDED, true);
        if (s) bad++, printf("%s: signal %d\n", f.UTF8String, s);
    }
    printf("%d filter types drawn in software without WillClip, %d ended by a signal\n", n, bad);
}

// metal_draw <scene.json>...: draws each scene of scenes.py with this Mac's Metal; the image goes beside it as <name>.metal.raw.
// clang -fobjc-arc -O2 -framework Foundation -framework Metal metal_draw.m -o metal_draw
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

static NSData *bytes(NSString *hex) {
    NSMutableData *d = [NSMutableData dataWithLength:hex.length / 2];
    uint8_t *p = d.mutableBytes;
    for (NSUInteger i = 0; i < d.length; i++)
        p[i] = (uint8_t)strtoul([hex substringWithRange:NSMakeRange(2 * i, 2)].UTF8String, NULL, 16);
    return d;
}

static MTLPixelFormat format(NSString *s) {
    if ([s isEqual:@"RGBA16Float"]) return MTLPixelFormatRGBA16Float;
    return MTLPixelFormatBGRA8Unorm;
}

static id<MTLFunction> function(id<MTLLibrary> lib, NSString *name, NSArray *constants) {
    MTLFunctionConstantValues *v = [MTLFunctionConstantValues new];
    for (NSArray *c in constants)
        [v setConstantValue:bytes(c[2]).bytes type:MTLDataTypeBool atIndex:[c[0] unsignedIntegerValue]];
    NSError *e = nil;
    id<MTLFunction> f = [lib newFunctionWithName:name constantValues:v error:&e];
    if (!f) { NSLog(@"%@: %@", name, e); exit(1); }
    return f;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> queue = [dev newCommandQueue];
        printf("device: %s\n", dev.name.UTF8String);
        for (int a = 1; a < argc; a++) @autoreleasepool {
            NSString *path = @(argv[a]);
            NSError *e = nil;
            NSDictionary *s = [NSJSONSerialization JSONObjectWithData:[NSData dataWithContentsOfFile:path] options:0 error:&e];
            NSUInteger size = [s[@"size"] unsignedIntegerValue];
            id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:s[@"library"]] error:&e];
            if (!lib) { NSLog(@"%@", e); return 1; }
            MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
            pd.vertexFunction = function(lib, s[@"vertex"], s[@"vertex_constants"]);
            pd.fragmentFunction = function(lib, s[@"fragment"], s[@"constants"]);
            MTLVertexDescriptor *vd = [MTLVertexDescriptor new];
            for (NSArray *t in s[@"layout"][@"attributes"]) {
                MTLVertexAttributeDescriptor *at = vd.attributes[[t[0] unsignedIntegerValue]];
                at.format = [t[1] isEqual:@"Float4"] ? MTLVertexFormatFloat4 : [t[1] isEqual:@"Float2"] ? MTLVertexFormatFloat2 : MTLVertexFormatFloat;
                at.offset = [t[2] unsignedIntegerValue];
                at.bufferIndex = 0;
            }
            vd.layouts[0].stride = [s[@"layout"][@"stride"] unsignedIntegerValue];
            pd.vertexDescriptor = vd;
            MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor new];
            MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:size height:size mipmapped:NO];
            td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
            td.storageMode = MTLStorageModeShared;
            id<MTLTexture> target = nil;
            for (NSUInteger i = 0; i < [s[@"targets"] unsignedIntegerValue]; i++) {
                id<MTLTexture> t = [dev newTextureWithDescriptor:td];
                if (!i) target = t;
                pd.colorAttachments[i].pixelFormat = MTLPixelFormatBGRA8Unorm;
                rp.colorAttachments[i].texture = t;
                rp.colorAttachments[i].loadAction = MTLLoadActionClear;
                rp.colorAttachments[i].storeAction = MTLStoreActionStore;
                rp.colorAttachments[i].clearColor = MTLClearColorMake(0, 0, 0, 0);
            }
            id<MTLRenderPipelineState> ps = [dev newRenderPipelineStateWithDescriptor:pd error:&e];
            if (!ps) { NSLog(@"%@: %@", s[@"name"], e); return 1; }
            id<MTLCommandBuffer> cb = [queue commandBuffer];
            id<MTLRenderCommandEncoder> en = [cb renderCommandEncoderWithDescriptor:rp];
            [en setRenderPipelineState:ps];
            NSData *v = bytes(s[@"vertices"]);
            [en setVertexBytes:v.bytes length:v.length atIndex:0];
            NSDictionary *b = s[@"vertex_buffers"];
            for (NSString *k in b) { v = bytes(b[k]); [en setVertexBytes:v.bytes length:v.length atIndex:k.integerValue]; }
            b = s[@"fragment_buffers"];
            for (NSString *k in b) { v = bytes(b[k]); [en setFragmentBytes:v.bytes length:v.length atIndex:k.integerValue]; }
            for (NSString *k in s[@"textures"]) {
                NSDictionary *t = s[@"textures"][k];
                NSUInteger w = [t[@"width"] unsignedIntegerValue], h = [t[@"height"] unsignedIntegerValue];
                MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format(t[@"format"]) width:w height:h mipmapped:NO];
                d.usage = MTLTextureUsageShaderRead;
                id<MTLTexture> x = [dev newTextureWithDescriptor:d];
                [x replaceRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0 withBytes:[NSData dataWithContentsOfFile:t[@"file"]].bytes bytesPerRow:[t[@"row"] unsignedIntegerValue]];
                [en setFragmentTexture:x atIndex:k.integerValue];
            }
            for (NSString *k in s[@"samplers"]) {
                MTLSamplerDescriptor *d = [MTLSamplerDescriptor new];
                d.minFilter = d.magFilter = MTLSamplerMinMagFilterLinear;
                [en setFragmentSamplerState:[dev newSamplerStateWithDescriptor:d] atIndex:k.integerValue];
            }
            [en drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
            [en endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            if (cb.error) { NSLog(@"%@: %@", s[@"name"], cb.error); return 1; }
            NSMutableData *out = [NSMutableData dataWithLength:size * size * 4];
            [target getBytes:out.mutableBytes bytesPerRow:size * 4 fromRegion:MTLRegionMake2D(0, 0, size, size) mipmapLevel:0];
            [out writeToFile:[path.stringByDeletingPathExtension stringByAppendingString:@".metal.raw"] atomically:YES];
        }
    }
    return 0;
}

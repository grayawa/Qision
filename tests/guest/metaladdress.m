// SPDX-License-Identifier: GPL-3.0-or-later

// Buffers reached through their gpuAddress: a kernel reads each buffer's words through the pointer
// an argument buffer holds, and a blit of the buffer itself reads them by name. Both must be what
// was written, for every way an app makes a buffer: of the device, small and large, Shared and
// Private; over the app's own pages; and in Shared and Private heaps, Placement and Automatic, at
// their start and past it. The CPU writes a Shared buffer again and the kernel reads it again, and
// a kernel writes one through its pointer and the CPU reads it.
//   metaladdress
// Prints a line for each buffer, and "done" where every word is right.
// Its shaders are metaltri's file's, carried in the binary.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <mach-o/getsect.h>
#include <mach-o/ldsyms.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static id<MTLDevice> device;
static id<MTLCommandQueue> queue;
static id<MTLComputePipelineState> reader, writer;

static id<MTLComputePipelineState> pipeline(id<MTLLibrary> library, NSString* name) {
  NSError* error = nil;
  id<MTLComputePipelineState> made =
      [device newComputePipelineStateWithFunction:[library newFunctionWithName:name] error:&error];
  if (!made) printf("no pipeline %s: %s\n", name.UTF8String, error.localizedDescription.UTF8String);
  return made;
}

static uint32_t word(uint32_t i, uint32_t seed) { return i * 2654435761u + seed; }

// The first wrong word of `count` at `words`, or -1.
static long wrong(const uint32_t* words, NSUInteger count, uint32_t (*want)(uint32_t, uint32_t), uint32_t seed) {
  for (NSUInteger i = 0; i < count; i++)
    if (words[i] != want((uint32_t)i, seed)) return (long)i;
  return -1;
}

static uint32_t written(uint32_t i, uint32_t seed) { return i * 5 + seed; }

static void copy(id<MTLBuffer> from, id<MTLBuffer> to, NSUInteger bytes) {
  id<MTLCommandBuffer> cb = [queue commandBuffer];
  id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
  [blit copyFromBuffer:from sourceOffset:0 toBuffer:to destinationOffset:0 size:bytes];
  [blit endEncoding];
  [cb commit];
  [cb waitUntilCompleted];
}

// `state` over `count` words of `buffer`, reached through an argument buffer that holds its
// address, written by the argument encoder where `encoder`, else from gpuAddress.
static BOOL reach(id<MTLComputePipelineState> state, id<MTLFunction> function, id<MTLBuffer> buffer,
                  id<MTLBuffer> out, uint32_t seed, NSUInteger count, BOOL encoder) {
  id<MTLBuffer> arguments = [device newBufferWithLength:256 options:MTLResourceStorageModeShared];
  if (encoder) {
    id<MTLArgumentEncoder> e = [function newArgumentEncoderWithBufferIndex:0];
    [e setArgumentBuffer:arguments offset:0];
    [e setBuffer:buffer offset:0 atIndex:0];
  } else {
    *(uint64_t*)arguments.contents = buffer.gpuAddress;
  }
  id<MTLCommandBuffer> cb = [queue commandBuffer];
  id<MTLComputeCommandEncoder> e = [cb computeCommandEncoder];
  [e setComputePipelineState:state];
  [e setBuffer:arguments offset:0 atIndex:0];
  if (out) [e setBuffer:out offset:0 atIndex:1];
  else [e setBytes:&seed length:sizeof seed atIndex:1];
  [e useResource:buffer usage:out ? MTLResourceUsageRead : MTLResourceUsageRead | MTLResourceUsageWrite];
  [e dispatchThreads:MTLSizeMake(count, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
  [e endEncoding];
  [cb commit];
  [cb waitUntilCompleted];
  if (cb.error) printf("  the command buffer failed: %s\n", cb.error.localizedDescription.UTF8String);
  return cb.error == nil;
}

static id<MTLFunction> read_function, write_function;

static BOOL check(const char* name, id<MTLBuffer> buffer) {
  if (!buffer) {
    printf("%s: not made\n", name);
    return NO;
  }
  const NSUInteger bytes = buffer.length, count = bytes / 4;
  id<MTLBuffer> staging = [device newBufferWithLength:bytes options:MTLResourceStorageModeShared];
  id<MTLBuffer> out = [device newBufferWithLength:bytes options:MTLResourceStorageModeShared];
  const BOOL shared = buffer.storageMode == MTLStorageModeShared;
  long through = -1, named = -1, back = -1;
  BOOL ran = YES;
  for (uint32_t round = 1; round <= 3 && through < 0 && named < 0; round++) {
    uint32_t* words = shared ? buffer.contents : staging.contents;
    for (NSUInteger i = 0; i < count; i++) words[i] = word((uint32_t)i, round);
    if (!shared) copy(staging, buffer, bytes);
    memset(out.contents, 0xee, bytes);
    ran &= reach(reader, read_function, buffer, out, 0, count, round == 3);
    through = wrong(out.contents, count, word, round);
    if (through >= 0) printf("  round %u: word %ld through the pointer is %#x\n", round, through,
                             ((uint32_t*)out.contents)[through]);
    copy(buffer, out, bytes);
    named = wrong(out.contents, count, word, round);
  }
  ran &= reach(writer, write_function, buffer, nil, 77, count, NO);
  if (!shared) copy(buffer, staging, bytes);
  back = wrong(shared ? buffer.contents : staging.contents, count, written, 77);
  const BOOL right = ran && through < 0 && named < 0 && back < 0;
  printf("%s: %s, address %#llx, %lu bytes%s%s%s\n", name, right ? "right" : "WRONG",
         (unsigned long long)buffer.gpuAddress, (unsigned long)bytes,
         through >= 0 ? ", wrong through its address" : "", named >= 0 ? ", wrong by name" : "",
         back >= 0 ? ", a write through its address is lost" : "");
  return right;
}

int main(void) {
  @autoreleasepool {
    setvbuf(stdout, NULL, _IOLBF, 0);
    device = MTLCreateSystemDefaultDevice();
    if (!device) {
      printf("no device\n");
      return 1;
    }
    printf("device: %s\n", device.name.UTF8String);
    unsigned long size = 0;
    const uint8_t* bytes = getsectiondata(&_mh_execute_header, "__DATA", "__metallib", &size);
    NSError* error = nil;
    id<MTLLibrary> library =
        [device newLibraryWithData:dispatch_data_create(bytes, size, nil, DISPATCH_DATA_DESTRUCTOR_DEFAULT)
                             error:&error];
    if (!library) {
      printf("no library: %s\n", error.localizedDescription.UTF8String);
      return 1;
    }
    queue = [device newCommandQueue];
    read_function = [library newFunctionWithName:@"address_read"];
    write_function = [library newFunctionWithName:@"address_write"];
    reader = pipeline(library, @"address_read");
    writer = pipeline(library, @"address_write");
    if (!reader || !writer) return 1;

    BOOL right = YES;
    const MTLResourceOptions shared = MTLResourceStorageModeShared, own = MTLResourceStorageModePrivate;
    right &= check("Shared, 256 bytes", [device newBufferWithLength:256 options:shared]);
    right &= check("Shared, 64 KiB", [device newBufferWithLength:0x10000 options:shared]);
    right &= check("Shared, 2 MiB", [device newBufferWithLength:0x200000 options:shared]);
    right &= check("Private, 4 KiB", [device newBufferWithLength:0x1000 options:own]);
    right &= check("Private, 2 MiB", [device newBufferWithLength:0x200000 options:own]);
    const size_t page = (size_t)getpagesize();
    void* pages = NULL;
    if (posix_memalign(&pages, page, 4 * page) == 0)
      right &= check("over the app's pages", [device newBufferWithBytesNoCopy:pages
                                                                       length:4 * page
                                                                      options:shared
                                                                  deallocator:nil]);
    for (int private_heap = 0; private_heap < 2; private_heap++) {
      const MTLResourceOptions options = private_heap ? own : shared;
      const char* mode = private_heap ? "Private" : "Shared";
      for (int automatic = 0; automatic < 2; automatic++) {
        MTLHeapDescriptor* d = [MTLHeapDescriptor new];
        d.size = 0x40000;
        d.storageMode = private_heap ? MTLStorageModePrivate : MTLStorageModeShared;
        d.type = automatic ? MTLHeapTypeAutomatic : MTLHeapTypePlacement;
        id<MTLHeap> heap = [device newHeapWithDescriptor:d];
        id<MTLBuffer> first, second;
        if (automatic) {
          first = [heap newBufferWithLength:0x1c00 options:options];
          second = [heap newBufferWithLength:0x11000 options:options];
        } else {
          first = [heap newBufferWithLength:0x1c00 options:options offset:0];
          second = [heap newBufferWithLength:0x11000 options:options offset:0x8000];
        }
        char name[96];
        const char* type = automatic ? "Automatic" : "Placement";
        snprintf(name, sizeof name, "%s %s heap, its start", mode, type);
        right &= check(name, first);
        snprintf(name, sizeof name, "%s %s heap, past its start", mode, type);
        right &= check(name, second);
      }
    }
    printf("%s\n", right ? "done" : "FAILED");
    return right ? 0 : 1;
  }
}

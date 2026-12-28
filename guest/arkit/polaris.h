// SPDX-License-Identifier: GPL-3.0-or-later
// What our algorithms in arkitd use of ARKitDaemon and Polaris, which no SDK has. The names are from the Objective-C
// metadata and the exported symbols of visionOS 27.3 (24N311); they are looked up when arkitd loads the bundle.
#pragma once
#import <Foundation/Foundation.h>

@interface ARAlgorithm : NSObject
+ (NSSet *)outputDescriptors;
+ (long long)supportedStatus;
+ (BOOL)isDeviceSupported;
+ (void)prepopulatePolarisContext:(id)context executionContext:(id)execution;
- (instancetype)initWithParameters:(id)parameters;
- (NSSet *)createGraphs:(id)context forResourceKeys:(NSSet *)keys;
- (BOOL)addResultResourceObserver:(id)observer forKey:(NSString *)key;
- (BOOL)addRTObserverForService:(id)service key:(NSString *)key;
- (void)didSubmitGraphsToPolaris;
- (void)willRemoveGraphsFromPolaris;
@end

// What -getObserverTaskData of such an observer returns, ARObserverTaskData. The graph that hands a result on calls the first
// function of every observer and then the second of every one. They are called without pointer authentication.
typedef struct { void *first, *second, *data; } ARObserverFunctions;

@interface PSTaskOutput : NSObject
+ (instancetype)outputWithKey:(NSString *)key;
@end
// {1, 1}: a stream that stays in this process; {2, 1}: one that other processes can have.
typedef struct { unsigned long long storage, creation; } PSOptions;
@interface PSDataStream : NSObject
+ (instancetype)dataStreamWithResourceKey:(NSString *)key options:(PSOptions *)options length:(unsigned long long)length;
@end
@interface PSContext : NSObject
- (void)addResourceStream:(id)stream;
- (id)resourceStreamForKey:(NSString *)key;
@end
@interface PSGraphFrequencyVariable : NSObject
+ (instancetype)variableFrequency;
@end
@interface PSWriter : NSObject
- (instancetype)initWithName:(NSString *)name withOutput:(PSTaskOutput *)output;
- (void *)getContext;
@end
@interface PSGraph : NSObject
- (instancetype)initWithName:(NSString *)name;
- (void)setGraphFrequency:(id)frequency;
- (void)addWriter:(PSWriter *)writer;
@end

typedef struct ps_resource ps_resource;
typedef struct ps_resource_array ps_resource_array;
extern ps_resource *ps_resource_array_get_resource(ps_resource_array *all, unsigned long long i);
extern uint64_t ps_resource_get_timestamp(ps_resource *r, unsigned long long i);
extern void *ps_resource_get_data_item(ps_resource *r, unsigned long long i);
extern void *ps_resource_data_get_bytes(void *item);
extern void ps_resource_set_timestamp(ps_resource *r, unsigned long long i, uint64_t mach_time);
extern unsigned long ps_writer_acquire(void *writer, ps_resource **out);
extern unsigned long ps_writer_relinquish(void *writer);
extern unsigned long ps_writer_publish(void *writer, uint64_t frame);

// SPDX-License-Identifier: GPL-3.0-or-later
// The wearer takes the permission for the hands back, in Settings or by a reset, while an app has them.
//
// arkitd's arbiter then ends the access of each client of that app. It hears of it from the authorization service, and
// that one listens only for the app that opened it, as every ordinary ARKit session does. A client that asks for the hands
// and not for the authorization keeps them (docs/vision/tracking.md, "Privacy"). So one listener here hears it
// for all apps and tells the arbiter the same. It only ever says that there is no permission any more: an app gets one
// by asking, in Apple's own way.
//
// Interface names are from the Objective-C metadata and the exported symbols of visionOS 27.3 (24N311).
#import "algorithm.h"

extern NSString *const ARAuthorizationTypeHandTracking;

@interface ARAuthorizationArbiter : NSObject
+ (instancetype)sharedInstance;
- (void)notifyAuthorizationChange:(NSString *)type clientIdentifier:(NSString *)bundle authorizationStatus:(NSInteger)status;
@end

extern void tcc_events_subscribe(const char *name, id filter, dispatch_queue_t queue, void (^event)(uint64_t kind, id record));
extern uint64_t tcc_authorization_record_get_authorization_right(id record);
extern id tcc_authorization_record_get_service(id record);
extern id tcc_authorization_record_get_subject_identity(id record);
extern const char *tcc_service_get_name(id service);
extern uint64_t tcc_identity_get_type(id identity);
extern const char *tcc_identity_get_identifier(id identity);

void pision_watch_withdrawals(void) {
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    tcc_events_subscribe("dev.pision.arkit.withdrawn", nil, dispatch_queue_create("dev.pision.arkit.withdrawn", DISPATCH_QUEUE_SERIAL),
                         ^(uint64_t kind, id record) {
      const char *service = tcc_service_get_name(tcc_authorization_record_get_service(record));
      id app = tcc_authorization_record_get_subject_identity(record);
      const char *bundle = tcc_identity_get_identifier(app);
      const uint64_t right = tcc_authorization_record_get_authorization_right(record);  // 0 no, 1 not asked, 2 yes
      if (right == 2 || !service || strcmp(service, "kTCCServiceHandTracking") || tcc_identity_get_type(app) != 0 || !bundle) return;
      [[ARAuthorizationArbiter sharedInstance] notifyAuthorizationChange:ARAuthorizationTypeHandTracking
                                                        clientIdentifier:@(bundle)
                                                     authorizationStatus:right == 0 ? 2 : 0];  // denied, not determined
    });
  });
}

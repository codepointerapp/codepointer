#import <UIKit/UIKit.h>

/// One Blood window per controller. Link the app's generated BloodApp.h and
/// archive, this adapter, and mac/metal_mac.m. Main thread only.
@interface BloodViewController : UIViewController
- (instancetype)initWithSnapshotURL:(NSURL *)url;
@end

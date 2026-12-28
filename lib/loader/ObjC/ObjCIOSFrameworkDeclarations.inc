// clang-format off
// Public UIKit API facts for arm64 iOS. Most entries were observed in both
// Xcode 26.5 iPhoneOS and arm64 iPhoneSimulator ASTs with agreeing desugared
// types, then independently encoded by Apple Clang. The image and layout
// additions below use Apple's published Objective-C declarations with their
// exact arm64 encodings independently checked by Apple Clang. Selectors whose
// owners disagree remain absent or are resolved by receiver evidence.
// The source AST SHA-256 values are:
//   iPhoneOS:       79259f6825fd8d118d351d98a4530e426f55faaaa569b172ab14256a6a840ba7
//   iPhoneSimulator:707c4d1d4bf7f49570de9ad5f880a9398cd16b594468177307ba53332ba418b7
// No x86_64 iPhoneSimulator declaration artifact was available, so that
// architecture remains unsupported instead of borrowing Mac Catalyst facts.
OBJC_FRAMEWORK("CoreImage", "/System/Library/Frameworks/CoreImage.framework/CoreImage")
OBJC_DECLARATION("contextWithOptions:", "@24@0:8@16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("createCGImage:fromRect:", "^{CGImage=}56@0:8@16{CGRect={CGPoint=dd}{CGSize=dd}}24", OBJC_NO_DECLARATION)
OBJC_DECLARATION("detectorOfType:context:options:", "@40@0:8@16@24@32", OBJC_NO_DECLARATION)
OBJC_DECLARATION("extent", "{CGRect={CGPoint=dd}{CGSize=dd}}16@0:8", OBJC_NO_DECLARATION)
// CIDetector.h in MacOSX SDK 15.5 declares this exact instance method;
// arm64 macOS and Mac Catalyst Clang ASTs agree. The public iOS API has the
// same object result and two object parameters, and Apple Clang emits this
// encoding for an arm64 iOS simulator declaration. No x86_64 iOS fact is used.
OBJC_DECLARATION("featuresInImage:options:", "@32@0:8@16@24", OBJC_NO_DECLARATION)
OBJC_DECLARATION("filterWithName:", "@24@0:8@16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("imageByCroppingToRect:", "@48@0:8{CGRect={CGPoint=dd}{CGSize=dd}}16", OBJC_NO_DECLARATION)
// Apple Clang arm64 SDK client IR and canonical iOS declarations agree on
// the six-double record, passed through a private copy in X2.
OBJC_DECLARATION("imageByApplyingTransform:", "@64@0:8{CGAffineTransform=dddddd}16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("imageWithCGImage:", "@24@0:8^{CGImage=}16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("outputImage", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_FRAMEWORK("UIKit", "/System/Library/Frameworks/UIKit.framework/UIKit")
OBJC_DECLARATION("CGColor", "^{CGColor=}16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("CGImage", "^{CGImage=}16@0:8", OBJC_NO_DECLARATION)
// NSValue's Core Graphics rectangle property has a 32-byte struct result.
// Apple Clang emits this encoding for arm64 iOS.
OBJC_DECLARATION("CGRectValue", "{CGRect={CGPoint=dd}{CGSize=dd}}16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("CGSizeValue", "{CGSize=dd}16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("CIImage", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("activateConstraints:", "v24@0:8@16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("addSubview:", "v24@0:8@16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("addArrangedSubview:", "v24@0:8@16", OBJC_NO_DECLARATION)
// Public UIControl target/action declaration; UIControlEvents is NSUInteger.
// Apple Clang independently agrees on arm64 iOS device/simulator encodings.
// https://developer.apple.com/documentation/uikit/uicontrol/addtarget(_:action:for:)?language=objc
OBJC_DECLARATION("addTarget:action:forControlEvents:", "v40@0:8@16:24Q32", OBJC_NO_DECLARATION)
OBJC_DECLARATION("alpha", "d16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("blackColor", "@16@0:8", OBJC_NO_DECLARATION)
// UIDevice publicly declares these paired void orientation-notification
// methods without parameters; Apple Clang emits v16@0:8 for arm64 iOS.
OBJC_DECLARATION("beginGeneratingDeviceOrientationNotifications", "v16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("clearColor", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("centerXAnchor", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("colorWithAlphaComponent:", "@24@0:8d16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("colorWithRed:green:blue:alpha:", "@48@0:8d16d24d32d40", OBJC_NO_DECLARATION)
// Xcode 26.5's complete device/simulator Messages ASTs have one owner,
// UIColor, declaring a non-variadic class factory returning UIColor* with
// two CGFloat (double) inputs. Apple Clang independently agrees on this
// encoding for arm64 iOS and arm64 iOS Simulator. Source AST SHA-256:
// iPhoneOS:        f17e93958dc48979a422993dd92139ff1d897a026e123e6b1644447f28ee48e4
// iPhoneSimulator: 078316806bd538d05dcdd08899843095d1dccd3f70c0a3655fcd86bb26467335
OBJC_DECLARATION("colorWithWhite:alpha:", "@32@0:8d16d24", OBJC_NO_DECLARATION)
OBJC_DECLARATION("currentDevice", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("currentEDRHeadroom", "d16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("contentLayoutGuide", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("dismissViewControllerAnimated:completion:", "v28@0:8B16@?20", OBJC_NO_DECLARATION)
OBJC_DECLARATION("endGeneratingDeviceOrientationNotifications", "v16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("displayScale", "d16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("frameLayoutGuide", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("getRed:green:blue:alpha:", "B48@0:8^d16^d24^d32^d40", OBJC_NO_DECLARATION)
OBJC_DECLARATION("getWhite:alpha:", "B32@0:8^d16^d24", OBJC_NO_DECLARATION)
OBJC_DECLARATION("heightAnchor", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("imageByPreparingForDisplay", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("imageFlippedForRightToLeftLayoutDirection", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("imageForState:", "@24@0:8Q16", OBJC_NO_DECLARATION)
// Apple's public UIImage declaration has three object inputs and an image
// result. Apple Clang independently emits this exact arm64 encoding.
OBJC_DECLARATION("imageNamed:inBundle:withConfiguration:", "@40@0:8@16@24@32", OBJC_NO_DECLARATION)
OBJC_DECLARATION("imageOrientation", "q16@0:8", OBJC_NO_DECLARATION)
// UIImage's readonly imageRendererFormat property returns an object pointer.
OBJC_DECLARATION("imageRendererFormat", "@16@0:8", OBJC_NO_DECLARATION)
// All owners in the complete Xcode 26.5 Messages device/simulator ASTs
// agree on these non-variadic NSArray* getters; Apple Clang independently
// encodes their arm64 calls as @16@0:8. AST hashes match colorWithWhite:alpha:.
OBJC_DECLARATION("images", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("viewControllers", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("imageWithCGImage:", "@24@0:8^{CGImage=}16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("imageWithCIImage:scale:orientation:", "@40@0:8@16d24q32", OBJC_NO_DECLARATION)
OBJC_DECLARATION("initWithCGImage:", "@24@0:8^{CGImage=}16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("initWithProgressViewStyle:", "@24@0:8q16", OBJC_NO_DECLARATION)
// Public UIGestureRecognizer initializer: object result, target object and SEL.
// This is an independently encoded public declaration, not a device SDK AST.
// https://developer.apple.com/documentation/uikit/uigesturerecognizer/init(target:action:)?language=objc
OBJC_DECLARATION("initWithTarget:action:", "@32@0:8@16:24", OBJC_NO_DECLARATION)
OBJC_DECLARATION("initWithRed:green:blue:alpha:", "@48@0:8d16d24d32d40", OBJC_NO_DECLARATION)
OBJC_DECLARATION("insertSubview:belowSubview:", "v32@0:8@16@24", OBJC_NO_DECLARATION)
// UICollectionViewLayoutInvalidationContext declares both readonly BOOL
// properties; Apple Clang encodes their arm64 getters as B16@0:8.
OBJC_DECLARATION("invalidateDataSourceCounts", "B16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("invalidateEverything", "B16@0:8", OBJC_NO_DECLARATION)
// NSLayoutAnchor's public fixed factory takes another anchor and returns an
// NSLayoutConstraint. UIView and UILayoutGuide expose these object anchors;
// Apple Clang independently emits their exact arm64 encodings.
OBJC_DECLARATION("constraintEqualToAnchor:", "@24@0:8@16", OBJC_NO_DECLARATION)
// NSLayoutAnchor and NSLayoutDimension accept a CGFloat constant in the first
// floating-point argument register on arm64 iOS.
OBJC_DECLARATION("constraintEqualToAnchor:constant:", "@32@0:8@16d24", OBJC_NO_DECLARATION)
OBJC_DECLARATION("constraintEqualToConstant:", "@24@0:8d16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("leadingAnchor", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("trailingAnchor", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("topAnchor", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("bottomAnchor", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("instantiateWithOwner:options:", "@32@0:8@16@24", OBJC_NO_DECLARATION)
// The complete device/simulator ASTs cited for UIProgressView below also agree
// on UIView(UIConstraintBasedLayoutLayering)'s void invalidation method and
// UIButton's UIColor* plus UIControlState (underlying unsigned long) setter.
// These are the only owners of either selector in both complete artifacts.
// Apple Clang independently reproduces both encodings from those canonical
// declaration types for arm64 iOS and arm64 iOS Simulator.
OBJC_DECLARATION("invalidateIntrinsicContentSize", "v16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("mainScreen", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("nibWithNibName:bundle:", "@32@0:8@16@24", OBJC_NO_DECLARATION)
// Public UIViewController object getters, also present in the MacOSX 15.5
// UIKit header inventory. Every SDK owner agrees on the object result and
// absence of explicit parameters; Apple Clang independently encodes these
// declarations for arm64 iOS and arm64 iOS Simulator as @16@0:8.
// https://developer.apple.com/documentation/uikit/uiviewcontroller/viewifloaded?language=objc
// https://developer.apple.com/documentation/uikit/uiviewcontroller/view?language=objc
// https://developer.apple.com/documentation/uikit/uiviewcontroller/navigationitem?language=objc
// https://developer.apple.com/documentation/uikit/uiviewcontroller/navigationcontroller?language=objc
// https://developer.apple.com/documentation/uikit/uiviewcontroller/presentedviewcontroller?language=objc
OBJC_DECLARATION("viewIfLoaded", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("view", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("navigationItem", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("navigationController", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("presentedViewController", "@16@0:8", OBJC_NO_DECLARATION)
// UIProgressView additions: both complete Xcode 26.5 Messages ASTs from
// GitHub Actions artifact 10653622473 agree on every owner of these selectors.
// iPhoneOS SHA-256: dc99c06a9e4aab8015f8675b08ac55e042201401c21d39a4df4535aa63e0303f
// Simulator SHA-256: c443f389aae208205f42b4a592859ffb45766cc6e2f663b6ef919528e2676b61
// Apple Clang independently encodes the observed NSProgress*, float and bool
// declaration types for both arm64 iOS targets; neither is variadic.
OBJC_DECLARATION("observedProgress", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("potentialEDRHeadroom", "d16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("resignFirstResponder", "B16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("safeAreaLayoutGuide", "@16@0:8", OBJC_NO_DECLARATION)
// UIView's public iOS properties and the local UIKit header inventory agree
// on signed NSInteger layout direction and the four-Double inset result.
// Apple Clang independently emits these encodings on both arm64 iOS targets.
// https://developer.apple.com/documentation/uikit/uiview/effectiveuserinterfacelayoutdirection?language=objc
// https://developer.apple.com/documentation/uikit/uiview/safeareainsets?language=objc
OBJC_DECLARATION("effectiveUserInterfaceLayoutDirection", "q16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("safeAreaInsets", "{UIEdgeInsets=dddd}16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("scale", "d16@0:8", OBJC_NO_DECLARATION)
// UIColor's public no-argument instance method has this exact arm64 ABI;
// unqualified selector use is admitted only when local declarations agree.
OBJC_DECLARATION("setStroke", "v16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("sendActionsForControlEvents:", "v24@0:8Q16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setAccessibilityIgnoresInvertColors:", "v20@0:8B16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setAttributedText:", "v24@0:8@16", OBJC_NO_DECLARATION)
// NSLayoutConstraint.active is BOOL. The arm64 iOS Objective-C method has a
// one-byte Boolean input in the third integer argument register.
OBJC_DECLARATION("setActive:", "v20@0:8B16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setActivityIndicatorViewStyle:", "v24@0:8q16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setAdjustsFontForContentSizeCategory:", "v20@0:8B16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setCenter:", "v32@0:8{CGPoint=dd}16", OBJC_NO_DECLARATION)
// UIView and UIAccessibility Boolean setters share this exact fixed ABI.
OBJC_DECLARATION("setClipsToBounds:", "v20@0:8B16", OBJC_NO_DECLARATION)
// UIScrollView's public iOS properties declare BOOL and UIEdgeInsets. The
// MacOSX SDK's UIKit inventory agrees on both selectors and their sole owner;
// Apple Clang independently encodes the published types on arm64 iOS and
// arm64 iOS Simulator. UIEdgeInsets keeps top, left, bottom and right doubles.
// https://developer.apple.com/documentation/uikit/uiscrollview/bounces?language=objc
// https://developer.apple.com/documentation/uikit/uiscrollview/contentinset?language=objc
OBJC_DECLARATION("setBounces:", "v20@0:8B16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setContentInset:", "v48@0:8{UIEdgeInsets=dddd}16", OBJC_NO_DECLARATION)
// Layout controls: all declaration owners agree in both complete Xcode 26.5
// Messages ASTs from GitHub Actions artifact 11077989891. Their bool, long
// enum, double and object types independently produce these encodings with
// Apple Clang for arm64 iOS and arm64 iOS Simulator. setAlignment: also has
// paragraph/content-configuration owners; setSpacing: has a glass-effect
// owner. All agree on the complete fixed ABI, not merely the selector name.
// iPhoneOS SHA-256: 8836f6b50c979975b1d3e2a365bf23ec1b7304ff42b26393bc713d2c1be1a163
// Simulator SHA-256: a028c7a405bc849dc7f899de99fe1e4d26984b24872088a28ac01746efd868fc
OBJC_DECLARATION("subviews", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("insertSubview:atIndex:", "v32@0:8@16q24", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setShowsHorizontalScrollIndicator:", "v20@0:8B16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setShowsVerticalScrollIndicator:", "v20@0:8B16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setAxis:", "v24@0:8q16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setDistribution:", "v24@0:8q16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setAlignment:", "v24@0:8q16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setSpacing:", "v24@0:8d16", OBJC_NO_DECLARATION)
// UIView's public layout-priority setters take float UILayoutPriority and a
// signed NSInteger-backed axis. Apple Clang emits this packed arm64 encoding
// for both methods; the ABI keeps s0 and x2 in separate register banks.
// https://developer.apple.com/documentation/uikit/uiview/setcontenthuggingpriority(_:for:)
// https://developer.apple.com/documentation/uikit/uiview/setcontentcompressionresistancepriority(_:for:)
OBJC_DECLARATION("setContentCompressionResistancePriority:forAxis:", "v28@0:8f16q20", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setContentHuggingPriority:forAxis:", "v28@0:8f16q20", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setIsAccessibilityElement:", "v20@0:8B16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setLayoutMargins:", "v48@0:8{UIEdgeInsets=dddd}16", OBJC_NO_DECLARATION)
// Both ASTs cited above also declare setProgress: with incompatible owners:
// UIProgressView takes float, while UIPageControl takes an object pointer.
// Keep both alternatives; only receiver evidence may select either one.
OBJC_DECLARATION("setProgress:", "v20@0:8f16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setProgress:", "v24@0:8@16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setProgress:animated:", "v24@0:8f16B20", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setProgressViewStyle:", "v24@0:8q16", OBJC_NO_DECLARATION)
// The complete device/simulator ASTs cited above each have exactly one
// setShowsCancelButton:animated: owner (UISearchBar), with two BOOL parameters.
// Apple Clang independently encodes this signature as v24@0:8B16B20.
OBJC_DECLARATION("setShowsCancelButton:animated:", "v24@0:8B16B20", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setText:", "v24@0:8@16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setTitleColor:forState:", "v32@0:8@16Q24", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setTranslatesAutoresizingMaskIntoConstraints:", "v20@0:8B16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setUserInteractionEnabled:", "v20@0:8B16", OBJC_NO_DECLARATION)
// The device/simulator ASTs agree that both NSTextAttachmentViewProvider and
// UIViewController declare setView: with one nullable UIView* argument.
OBJC_DECLARATION("setView:", "v24@0:8@16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("sizeToFit", "v16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("superview", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("systemVersion", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("topViewController", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("traitCollection", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("userInterfaceIdiom", "q16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("window", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("whiteColor", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("widthAnchor", "@16@0:8", OBJC_NO_DECLARATION)
    // Additional fixed declarations from complete Xcode 26.5 device/simulator ASTs.
// SHA-256: dc99c06a9e4aab8015f8675b08ac55e042201401c21d39a4df4535aa63e0303f
//          c443f389aae208205f42b4a592859ffb45766cc6e2f663b6ef919528e2676b61
// UIImage BOOL is bool; UIActivityIndicatorViewStyle is a signed long enum.
// Both selectors have one agreeing declaration owner in each complete AST.
// Apple Clang encodes these canonical declarations on both arm64 iOS targets.
OBJC_DECLARATION("isHighDynamicRange", "B16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("initWithActivityIndicatorStyle:", "@24@0:8q16", OBJC_NO_DECLARATION)
// The same complete ASTs declare these five fixed selectors without conflicts.
// UIBackgroundTaskIdentifier is unsigned long on both arm64 iOS targets.
OBJC_DECLARATION("interactivePopGestureRecognizer", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("parentViewController", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("transitionCoordinator", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("flashScrollIndicators", "v16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("endBackgroundTask:", "v24@0:8Q16", OBJC_NO_DECLARATION)
// Fixed UIKit/CoreImage APIs observed in both complete Xcode 26.5 Messages
// ASTs from artifact 11077989891. Every owner of each selector agrees on
// the full fixed signature. Enum signedness/width and every aggregate field
// also agree, and independent Apple Clang encoding for both arm64 iOS
// targets produces these rows. No block lifetime or dynamic receiver class
// is inferred from these selector-wide ABI facts.
// iPhoneOS SHA-256: 8836f6b50c979975b1d3e2a365bf23ec1b7304ff42b26393bc713d2c1be1a163
// Simulator SHA-256: a028c7a405bc849dc7f899de99fe1e4d26984b24872088a28ac01746efd868fc
OBJC_DECLARATION("CGContext", "^{CGContext=}16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("CGPath", "r^{CGPath=}16@0:8", OBJC_NO_DECLARATION)
OBJC_NEXT_TEXT
OBJC_DECLARATION("addGestureRecognizer:", "v24@0:8@16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("addLineToPoint:", "v32@0:8{CGPoint=dd}16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("animatedImageWithImages:duration:", "@32@0:8@16d24", OBJC_NO_DECLARATION)
OBJC_DECLARATION("attributedText", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("becomeFirstResponder", "B16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("bezierPathWithRect:", "@48@0:8{CGRect={CGPoint=dd}{CGSize=dd}}16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("cellForItemAtIndexPath:", "@24@0:8@16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("centerYAnchor", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("collectionView", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("contentOffset", "{CGPoint=dd}16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("contentView", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("convertPoint:toCoordinateSpace:", "{CGPoint=dd}40@0:8{CGPoint=dd}16@32", OBJC_NO_DECLARATION)
OBJC_DECLARATION("convertRect:toCoordinateSpace:", "{CGRect={CGPoint=dd}{CGSize=dd}}56@0:8{CGRect={CGPoint=dd}{CGSize=dd}}16@48", OBJC_NO_DECLARATION)
OBJC_DECLARATION("currentTraitCollection", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("firstBaselineAnchor", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_FRAMEWORK("CoreImage", "/System/Library/Frameworks/CoreImage.framework/CoreImage")
OBJC_DECLARATION("imageByApplyingFilter:withInputParameters:", "@32@0:8@16@24", OBJC_NO_DECLARATION)
OBJC_DECLARATION("imageWithColor:", "@24@0:8@16", OBJC_NO_DECLARATION)
OBJC_FRAMEWORK("UIKit", "/System/Library/Frameworks/UIKit.framework/UIKit")
OBJC_DECLARATION("impactOccurred", "v16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("initForTextStyle:", "@24@0:8@16", OBJC_NO_DECLARATION)
OBJC_FRAMEWORK("CoreImage", "/System/Library/Frameworks/CoreImage.framework/CoreImage")
OBJC_DECLARATION("initWithColor:", "@24@0:8@16", OBJC_NO_DECLARATION)
OBJC_FRAMEWORK("UIKit", "/System/Library/Frameworks/UIKit.framework/UIKit")
OBJC_DECLARATION("initWithStyle:", "@24@0:8q16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("layoutDirection", "q16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("layoutFrame", "{CGRect={CGPoint=dd}{CGSize=dd}}16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("layoutMargins", "{UIEdgeInsets=dddd}16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("leftBarButtonItem", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("moveToPoint:", "v32@0:8{CGPoint=dd}16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("presentationController", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("readableContentGuide", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("scaledValueForValue:", "d24@0:8d16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("scrollRangeToVisible:", "v32@0:8{_NSRange=QQ}16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("selectedBackgroundView", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("selectedRange", "{_NSRange=QQ}16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("semanticContentAttribute", "q16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setBarTintColor:", "v24@0:8@16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setBaseWritingDirection:", "v24@0:8q16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setEditable:", "v20@0:8B16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setExclusionPaths:", "v24@0:8@16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setImage:forState:", "v32@0:8@16Q24", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setItems:animated:", "v28@0:8@16B24", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setLeftBarButtonItem:", "v24@0:8@16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setLineBreakMode:", "v24@0:8q16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setLineFragmentPadding:", "v24@0:8d16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setLineHeightMultiple:", "v24@0:8d16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setLineSpacing:", "v24@0:8d16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setLinkTextAttributes:", "v24@0:8@16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setMaximumLineHeight:", "v24@0:8d16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setNumberOfLines:", "v24@0:8q16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setRightBarButtonItem:", "v24@0:8@16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setRightView:", "v24@0:8@16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setRightViewMode:", "v24@0:8q16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setScrollEnabled:", "v20@0:8B16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setScrollIndicatorInsets:", "v48@0:8{UIEdgeInsets=dddd}16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setSelectedRange:", "v32@0:8{_NSRange=QQ}16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setSemanticContentAttribute:", "v24@0:8q16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setTextAlignment:", "v24@0:8q16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setTextColor:", "v24@0:8@16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setTextContainerInset:", "v48@0:8{UIEdgeInsets=dddd}16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("startAnimation", "v16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("systemImageNamed:", "@24@0:8@16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("textContainer", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("textContainerInset", "{UIEdgeInsets=dddd}16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("textContentManager", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("textLayoutManager", "@16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("translationInView:", "{CGPoint=dd}24@0:8@16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("velocityInView:", "{CGPoint=dd}24@0:8@16", OBJC_NO_DECLARATION)
// UIButton's three inset properties belong to its anonymous category in
// both complete Xcode 26.5 Messages ASTs from artifact 11077989891. Each
// UIEdgeInsets record contains top/left/bottom/right doubles; Apple Clang
// independently agrees on the six arm64 device/simulator encodings.
// iPhoneOS: 8836f6b50c979975b1d3e2a365bf23ec1b7304ff42b26393bc713d2c1be1a163
// Simulator: a028c7a405bc849dc7f899de99fe1e4d26984b24872088a28ac01746efd868fc
OBJC_DECLARATION("contentEdgeInsets", "{UIEdgeInsets=dddd}16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setContentEdgeInsets:", "v48@0:8{UIEdgeInsets=dddd}16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("imageEdgeInsets", "{UIEdgeInsets=dddd}16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setImageEdgeInsets:", "v48@0:8{UIEdgeInsets=dddd}16", OBJC_NO_DECLARATION)
OBJC_DECLARATION("titleEdgeInsets", "{UIEdgeInsets=dddd}16@0:8", OBJC_NO_DECLARATION)
OBJC_DECLARATION("setTitleEdgeInsets:", "v48@0:8{UIEdgeInsets=dddd}16", OBJC_NO_DECLARATION)
// clang-format on

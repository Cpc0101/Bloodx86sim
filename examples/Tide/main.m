// Tide is a small, fully local timer that exercises the application lifecycle,
// hit testing, main-queue callbacks and the CPU frame pipeline.
#import "Coast.h"

enum { Sea=0x0a303b, Mint=0x95efd2, Panel=0x1a414a, Light=0xf2f5e9, Gray=0xafd0cc };
enum { Mode, Reset, Minus, Plus, Preset, Primary };

static void rounded(CGRect r,double radius,UIColor *color) {
    [color setFill];
    [[UIBezierPath bezierPathWithRoundedRect:r cornerRadius:radius] fill];
}

@interface TideButton : UIButton
@property(nonatomic) int style;
@property(nonatomic) BOOL playing;
@end
@implementation TideButton
- (void)layoutSubviews {
    [super layoutSubviews];
    if (_style==Primary) self.titleLabel.frame=CGRectOffset(self.bounds,12,0);
}
- (void)drawRect:(CGRect)r {
    r=self.bounds;
    double mid=CGRectGetMidX(r), y=CGRectGetMidY(r);
    double k=r.size.height/48;
    if (_style==Mode) {
        if (self.selected) rounded(r,y,ink(Light));
        return;
    }
    if (_style==Preset) {
        rounded(r,16*k,ink(self.selected?Mint:Panel));
        return;
    }
    if (_style==Primary) {
        rounded(r,y,ink(Mint));
        [ink(Sea) setFill];
        double x=mid-([self.titleLabel sizeThatFits:r.size].width/2+14*k);
        if (_playing) {
            rounded(CGRectMake(x-6*k,y-6*k,3.5*k,12*k),1,ink(Sea));
            rounded(CGRectMake(x+1*k,y-6*k,3.5*k,12*k),1,ink(Sea));
        } else {
            UIBezierPath *play=[UIBezierPath bezierPath];
            [play moveToPoint:CGPointMake(x-5*k,y-7*k)];
            [play addLineToPoint:CGPointMake(x+6*k,y)];
            [play addLineToPoint:CGPointMake(x-5*k,y+7*k)];
            [play closePath];
            [play fill];
        }
        return;
    }
    rounded(r,y,_style==Reset?[UIColor colorWithWhite:1 alpha:0.49]:ink(Panel));
    UIBezierPath *p=[UIBezierPath bezierPath];
    if (_style==Reset) {
        [ink(Sea) setStroke];
        [p moveToPoint:CGPointMake(mid-8*k,y-5*k)];
        [p addCurveToPoint:CGPointMake(mid+9*k,y) controlPoint1:CGPointMake(mid-3*k,y-13*k)
              controlPoint2:CGPointMake(mid+9*k,y-10*k)];
        [p addCurveToPoint:CGPointMake(mid-9*k,y+3*k) controlPoint1:CGPointMake(mid+9*k,y+11*k)
              controlPoint2:CGPointMake(mid-6*k,y+13*k)];
        [p moveToPoint:CGPointMake(mid-8*k,y-11*k)];
        [p addLineToPoint:CGPointMake(mid-8*k,y-5*k)];
        [p addLineToPoint:CGPointMake(mid-2*k,y-5*k)];
    } else {
        [[ink(Light) colorWithAlphaComponent:self.enabled?1:0.3] setStroke];
        [p moveToPoint:CGPointMake(mid-7*k,y)];
        [p addLineToPoint:CGPointMake(mid+7*k,y)];
        if (_style==Plus) {
            [p moveToPoint:CGPointMake(mid,y-7*k)];
            [p addLineToPoint:CGPointMake(mid,y+7*k)];
        }
    }
    p.lineWidth=2.2*k;
    [p stroke];
}
@end

@interface Crest : UIView @end
@implementation Crest
- (void)drawRect:(CGRect)r {
    r=self.bounds;
    CGContextRef c=UIGraphicsGetCurrentContext();
    CGContextScaleCTM(c,r.size.width/34,r.size.height/34);
    [ink(Sea) setFill];
    [[UIBezierPath bezierPathWithOvalInRect:CGRectMake(0,0,34,34)] fill];
    [ink(0xffc18a) setFill];
    [[UIBezierPath bezierPathWithOvalInRect:CGRectMake(12,6,10,10)] fill];
    for (int y=19;y<=24;y+=5) {
        UIBezierPath *p=[UIBezierPath bezierPath];
        [p moveToPoint:CGPointMake(6,y)];
        [p addCurveToPoint:CGPointMake(28,y) controlPoint1:CGPointMake(16,y-7) controlPoint2:CGPointMake(18,y+7)];
        [ink(Mint) setStroke];
        p.lineWidth=2.2;
        [p stroke];
    }
}
@end
@interface Track : UIView
@property(nonatomic) CGFloat progress;
@end
@implementation Track
- (void)drawRect:(CGRect)r {
    r=self.bounds;
    rounded(r,CGRectGetMidY(r),[ink(Sea) colorWithAlphaComponent:0.14]);
    double width=r.size.width*_progress;
    if (width>0) rounded(CGRectMake(0,0,width,r.size.height),CGRectGetMidY(r),ink(Sea));
}
@end

@interface TideController : UIViewController @end
@implementation TideController {
    Coast *_coast;
    UILabel *_clock,*_length,*_heading;
    TideButton *_toggle,*_minus,*_plus,*_modes[2],*_presets[4];
    Track *_track;
    int _minutes[2],_mode;
    uint64_t _remaining,_deadline;
    unsigned _generation;
}
static const int durations[2][4]={{15,25,45,60},{5,10,15,20}};
- (UILabel *)label:(NSString *)text rect:(CGRect)r size:(double)size color:(int)color bold:(BOOL)bold {
    UILabel *v=[[UILabel alloc] initWithFrame:r];
    v.text=text;
    v.font=bold?[UIFont boldSystemFontOfSize:size]:[UIFont systemFontOfSize:size];
    v.textColor=ink(color);
    v.textAlignment=NSTextAlignmentCenter;
    [self.view addSubview:v];
    return v;
}
- (TideButton *)button:(int)style name:(NSString *)name rect:(CGRect)r action:(SEL)action {
    TideButton *v=[[TideButton alloc] initWithFrame:r];
    v.accessibilityIdentifier=name;
    v.style=style;
    [v addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
    [self.view addSubview:v];
    return v;
}
- (void)viewDidLoad {
    [super viewDidLoad];
    _minutes[0]=25; _minutes[1]=5;
    CGSize size=self.view.bounds.size;
    double w=size.width, h=size.height;
    double k=w/390<h/844?w/390:h/844;
    double left=(w-338*k)/2, bottom=h-306*k;
    self.view.backgroundColor=ink(Sea);
    _coast=[[Coast alloc] initWithFrame:CGRectMake(0,0,w,bottom+18*k)];
    [self.view addSubview:_coast];
    [self.view addSubview:[[Crest alloc] initWithFrame:CGRectMake(left,31*k,34*k,34*k)]];
    [self label:@"Tide" rect:CGRectMake(left+42*k,24*k,92*k,46*k) size:25*k color:Sea bold:YES].textAlignment=NSTextAlignmentLeft;
    TideButton *reset=[self button:Reset name:@"reset" rect:CGRectMake(w-left-44*k,26*k,44*k,44*k) action:@selector(reset)];
    reset.accessibilityLabel=@"Reset timer";
    for (int i=0;i<2;++i) {
        double x=w/2+(i?3:-111)*k;
        TideButton *mode=[self button:Mode name:i?@"break":@"focus" rect:CGRectMake(x,103*k,108*k,43*k) action:@selector(changeMode:)];
        _modes[i]=mode;
        mode.tag=i;
        [mode setTitle:i?@"Break":@"Focus" forState:0];
        [mode setTitleColor:ink(Sea) forState:0];
        mode.titleLabel.font=[UIFont boldSystemFontOfSize:15*k];
    }
    _clock=[self label:nil rect:CGRectMake(0,158*k,w,104*k) size:82*k color:Sea bold:NO];
    _clock.accessibilityIdentifier=@"time";
    _track=[[Track alloc] initWithFrame:CGRectMake(w/2-67*k,269*k,134*k,4*k)];
    [self.view addSubview:_track];
    _heading=[self label:nil rect:CGRectMake(left,bottom+21*k,160*k,46*k) size:18*k color:Light bold:YES];
    _heading.textAlignment=NSTextAlignmentLeft;
    _minus=[self button:Minus name:@"decrease" rect:CGRectMake(w-left-166*k,bottom+22*k,44*k,44*k) action:@selector(step:)];
    _plus=[self button:Plus name:@"increase" rect:CGRectMake(w-left-44*k,bottom+22*k,44*k,44*k) action:@selector(step:)];
    _plus.accessibilityLabel=@"Add a minute";
    _minus.accessibilityLabel=@"Remove a minute";
    _length=[self label:nil rect:CGRectMake(w-left-122*k,bottom+22*k,78*k,44*k) size:16*k color:Light bold:YES];
    _length.accessibilityIdentifier=@"duration";
    for (int i=0;i<4;++i) {
        TideButton *p=[self button:Preset name:[NSString stringWithFormat:@"preset%d",i+1]
                              rect:CGRectMake(left+87*k*i,bottom+93*k,77*k,48*k) action:@selector(preset:)];
        p.tag=i;
        p.titleLabel.font=[UIFont boldSystemFontOfSize:15*k];
        [p setTitleColor:ink(0xcbe1dc) forState:0];
        [p setTitleColor:ink(Sea) forState:UIControlStateSelected];
        _presets[i]=p;
    }
    _toggle=[self button:Primary name:@"toggle" rect:CGRectMake(left,bottom+184*k,338*k,66*k) action:@selector(toggle)];
    [_toggle setTitleColor:ink(Sea) forState:0];
    _toggle.titleLabel.font=[UIFont boldSystemFontOfSize:18*k];
    [self reset];
}
- (void)showTime {
    unsigned seconds=(_remaining+NSEC_PER_SEC-1)/NSEC_PER_SEC;
    _clock.text=[NSString stringWithFormat:@"%02u:%02u",seconds/60,seconds%60];
    _track.progress=1.0-_remaining/(double)(_minutes[_mode]*60*NSEC_PER_SEC);
    _track.hidden=_remaining==_minutes[_mode]*60*NSEC_PER_SEC;
    [_track setNeedsDisplay];
}
- (void)updateAction {
    _toggle.playing=_deadline!=0;
    BOOL full=_remaining==_minutes[_mode]*60*NSEC_PER_SEC;
    NSString *text=_deadline?@"Pause":!_remaining?@"Start again":!full?@"Resume":_mode?@"Start break":@"Start focus";
    [_toggle setTitle:text forState:0];
}
- (void)reset {
    ++_generation;
    _deadline=0;
    int value=_minutes[_mode];
    _remaining=value*60*NSEC_PER_SEC;
    _coast.resting=_mode;
    _modes[0].selected=!_mode; _modes[1].selected=_mode;
    _heading.text=_mode?@"Break length":@"Focus length";
    _length.text=[NSString stringWithFormat:@"%d min",value];
    _minus.enabled=value>1;
    _plus.enabled=value<99;
    for (int i=0;i<4;++i) {
        int minutes=durations[_mode][i];
        _presets[i].selected=value==minutes;
        [_presets[i] setTitle:[NSString stringWithFormat:@"%dm",minutes] forState:0];
    }
    [self showTime];
    [self updateAction];
}
- (void)changeMode:(UIButton *)b {
    if (_mode!=b.tag) { _mode=(int)b.tag; [self reset]; }
}
- (void)step:(UIButton *)b {
    _minutes[_mode]+=b==_plus?1:-1;
    [self reset];
}
- (void)preset:(UIButton *)b {
    _minutes[_mode]=durations[_mode][b.tag];
    [self reset];
}
- (void)tick:(unsigned)generation {
    if (!_deadline || generation!=_generation) return;
    uint64_t now=dispatch_time(DISPATCH_TIME_NOW,0);
    _remaining=_deadline>now?_deadline-now:0;
    [self showTime];
    if (!_remaining) { _deadline=0; [self updateAction]; return; }
    uint64_t delay=(_remaining-1)%NSEC_PER_SEC+1;
    dispatch_after(dispatch_time(now,delay),dispatch_get_main_queue(),^{ [self tick:generation]; });
}
- (void)toggle {
    ++_generation;
    uint64_t now=dispatch_time(DISPATCH_TIME_NOW,0);
    if (_deadline) {
        _remaining=_deadline>now?_deadline-now:0;
        _deadline=0;
        [self showTime];
    } else {
        if (!_remaining) _remaining=_minutes[_mode]*60*NSEC_PER_SEC;
        _deadline=now+_remaining;
        [self tick:_generation];
    }
    [self updateAction];
}
@end

@interface Delegate : UIResponder <UIApplicationDelegate>
@property(nonatomic,strong) UIWindow *window;
@end
@implementation Delegate
- (BOOL)application:(UIApplication *)app didFinishLaunchingWithOptions:(NSDictionary *)options {
    (void)app; (void)options;
    self.window=[[UIWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
    self.window.rootViewController=[TideController new];
    [self.window makeKeyAndVisible];
    return YES;
}
@end
int main(int argc,char **argv) {
    @autoreleasepool { return UIApplicationMain(argc,argv,nil,NSStringFromClass(Delegate.class)); }
}
